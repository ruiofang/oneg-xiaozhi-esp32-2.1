#include "one_g_firmware_portal.h"

#include "application.h"
#include "board.h"
#include "display.h"
#include "ota_image_writer.h"
#include "system_info.h"
#include "wifi_configuration_ap.h"

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_log.h>
#include <esp_rom_crc.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <lwip/sockets.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>

namespace {

constexpr char kTag[] = "FirmwarePortal";
// Match the flash sector size and keep each body below the TCP receive window.
constexpr size_t kBlockSize = 4096;
constexpr int64_t kBlockReceiveUs = 6 * 1000000;
constexpr int64_t kUploadIdleUs = 90 * 1000000;
constexpr size_t kUploadIdLength = 24;

enum class Phase { Idle, Uploading, Ready, Failed };

struct FirmwareStatus {
    Phase phase = Phase::Idle;
    const char* error = "";
    unsigned operation = 0;
    size_t received = 0;
    size_t total = 0;
};

std::mutex firmware_mutex;
FirmwareStatus status;
std::string upload_id;
std::unique_ptr<OtaImageWriter> writer;
uint32_t last_block_crc = 0;
int64_t started_us = 0;
int64_t last_activity_us = 0;
bool (*wifi_is_connecting)() = nullptr;

void ExpireUploadLocked() {
    if (status.phase == Phase::Uploading && esp_timer_get_time() - last_activity_us >= kUploadIdleUs) {
        writer.reset();
        status.phase = Phase::Failed;
        status.error = "upload_expired";
        ESP_LOGW(kTag, "Upload expired at %u/%u bytes", static_cast<unsigned>(status.received),
                 static_cast<unsigned>(status.total));
    }
}

const char* PhaseName(Phase phase) {
    switch (phase) {
    case Phase::Uploading: return "uploading";
    case Phase::Ready: return "ready";
    case Phase::Failed: return "failed";
    default: return "idle";
    }
}

void AddIdentity(cJSON* json, const char* key, const esp_partition_t* partition, const esp_app_desc_t& app) {
    auto* identity = cJSON_AddObjectToObject(json, key);
    char hash[sizeof(app.app_elf_sha256) * 2 + 1];
    for (size_t index = 0; index < sizeof(app.app_elf_sha256); ++index) {
        std::snprintf(hash + 2 * index, 3, "%02x", app.app_elf_sha256[index]);
    }
    char version[sizeof(app.version) + 1]{};
    std::memcpy(version, app.version, sizeof(app.version));
    cJSON_AddStringToObject(identity, "version", version);
    cJSON_AddStringToObject(identity, "elf_sha256", hash);
    cJSON_AddNumberToObject(identity, "address", partition->address);
}

esp_err_t SendStatus(httpd_req_t* request) {
    FirmwareStatus snapshot;
    {
        const std::lock_guard<std::mutex> lock(firmware_mutex);
        ExpireUploadLocked();
        snapshot = status;
    }
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(cJSON_CreateObject(), cJSON_Delete);
    if (!json) {
        return httpd_resp_send_500(request);
    }
    cJSON_AddStringToObject(json.get(), "phase", PhaseName(snapshot.phase));
    cJSON_AddStringToObject(json.get(), "device_id", SystemInfo::GetMacAddress().c_str());
    cJSON_AddStringToObject(json.get(), "error", snapshot.error);
    cJSON_AddNumberToObject(json.get(), "operation", snapshot.operation);
    cJSON_AddNumberToObject(json.get(), "received", snapshot.received);
    cJSON_AddNumberToObject(json.get(), "total", snapshot.total);
    cJSON_AddNumberToObject(json.get(), "block_size", kBlockSize);
    if (const auto* partition = esp_ota_get_next_update_partition(nullptr)) {
        cJSON_AddNumberToObject(json.get(), "max_size", partition->size);
    }
    if (const auto* partition = esp_ota_get_running_partition()) {
        AddIdentity(json.get(), "running", partition, *esp_app_get_description());
    }
    if (snapshot.phase == Phase::Ready) {
        const auto* partition = esp_ota_get_boot_partition();
        esp_app_desc_t expected{};
        if (partition && esp_ota_get_partition_description(partition, &expected) == ESP_OK) {
            AddIdentity(json.get(), "target", partition, expected);
        }
    }
    const std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(json.get()), cJSON_free);
    if (!text) {
        return httpd_resp_send_500(request);
    }
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, text.get());
}

bool HasContentType(httpd_req_t* request, std::string_view expected) {
    char content_type[32];
    return httpd_req_get_hdr_value_str(request, "Content-Type", content_type, sizeof(content_type)) == ESP_OK &&
           content_type == expected;
}

esp_err_t SendBusy(httpd_req_t* request) {
    httpd_resp_set_status(request, "409 Conflict");
    return httpd_resp_sendstr(request, "A firmware operation is pending or the upload does not match");
}

bool ReadUploadId(const char* query, char (&id)[kUploadIdLength + 1]) {
    return httpd_query_key_value(query, "id", id, sizeof(id)) == ESP_OK &&
           std::string_view(id).size() == kUploadIdLength &&
           std::string_view(id).find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

bool ReadSize(const char* query, const char* key, size_t& size) {
    char value[16];
    if (httpd_query_key_value(query, key, value, sizeof(value)) != ESP_OK) {
        return false;
    }
    const auto* end = value + std::strlen(value);
    const auto parsed = std::from_chars(static_cast<const char*>(value), end, size);
    return parsed.ec == std::errc() && parsed.ptr == end;
}

int ReadBlock(httpd_req_t* request, char* data, size_t size) {
    const int socket = httpd_req_to_sockfd(request);
    // The browser waits for a small acknowledgement before sending the next block.
    const int no_delay = 1;
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &no_delay, sizeof(no_delay));
    timeval previous{};
    socklen_t option_size = sizeof(previous);
    const timeval timeout{2, 0};
    const bool adjusted = getsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &previous, &option_size) == 0 &&
                          setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0;
    const auto deadline = esp_timer_get_time() + kBlockReceiveUs;
    size_t received = 0;
    int result = HTTPD_SOCK_ERR_TIMEOUT;
    while (received < size && esp_timer_get_time() < deadline) {
        const int count = httpd_req_recv(request, data + received, size - received);
        if (count <= 0) {
            result = count;
            break;
        }
        received += count;
    }
    if (adjusted) {
        setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &previous, option_size);
    }
    return received == size ? static_cast<int>(received) : result;
}

esp_err_t SendBlockAck(httpd_req_t* request, size_t received) {
    char json[48];
    std::snprintf(json, sizeof(json), R"({"received":%u})", static_cast<unsigned>(received));
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, json);
}

esp_err_t UploadFirmware(httpd_req_t* request) {
    const auto* target = esp_ota_get_next_update_partition(nullptr);
    const size_t size = request->content_len;
    char query[96];
    char id[kUploadIdLength + 1];
    size_t offset;
    size_t total;
    if (!HasContentType(request, "application/octet-stream") || !target ||
        httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK || !ReadUploadId(query, id) ||
        !ReadSize(query, "offset", offset) || !ReadSize(query, "total", total) ||
        total > target->size || offset >= total || offset % kBlockSize != 0 ||
        size != std::min(kBlockSize, total - offset)) {
        httpd_resp_set_hdr(request, "Connection", "close");
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid firmware block");
        return ESP_FAIL;
    }
    bool start = false;
    bool duplicate = false;
    bool accepted = false;
    if (!wifi_is_connecting()) {
        const std::lock_guard<std::mutex> lock(firmware_mutex);
        ExpireUploadLocked();
        start = offset == 0 && (status.phase == Phase::Idle ||
                               (status.phase == Phase::Failed && upload_id != id));
        if (start) {
            upload_id = id;
            status = {.phase = Phase::Uploading, .operation = status.operation + 1, .total = total};
            started_us = esp_timer_get_time();
        }
        duplicate = offset + size == status.received;
        accepted = status.phase == Phase::Uploading && upload_id == id && status.total == total &&
                   (offset == status.received || duplicate);
        if (accepted) {
            last_activity_us = esp_timer_get_time();
        }
    }
    if (start) {
        // Starting and stopping a scan is serialized against the Uploading phase.
        esp_wifi_scan_stop();
        ESP_LOGI(kTag, "Receiving %u firmware bytes in %u-byte blocks",
                 static_cast<unsigned>(total), static_cast<unsigned>(kBlockSize));
    }

    const std::unique_ptr<char[]> block(new (std::nothrow) char[size]);
    if (!block) {
        httpd_resp_set_hdr(request, "Connection", "close");
        httpd_resp_send_500(request);
        return ESP_FAIL;
    }
    const int received = ReadBlock(request, block.get(), size);
    if (received <= 0) {
        ESP_LOGW(kTag, "Block receive stopped (%d) at upload offset %u", received, static_cast<unsigned>(offset));
        // No part of this block has reached flash. Discard the unfinished HTTP request.
        httpd_resp_set_hdr(request, "Connection", "close");
        if (received == HTTPD_SOCK_ERR_TIMEOUT) {
            httpd_resp_send_408(request);
        }
        return ESP_FAIL;
    }
    if (!accepted) {
        return SendBusy(request);
    }

    const auto crc = esp_rom_crc32_le(0, reinterpret_cast<const uint8_t*>(block.get()), size);
    if (duplicate) {
        // A lost acknowledgement must never cause the same block to be written twice.
        return crc == last_block_crc ? SendBlockAck(request, offset + size) : SendBusy(request);
    }

    bool written;
    {
        const std::lock_guard<std::mutex> lock(firmware_mutex);
        if (!writer) {
            writer.reset(new (std::nothrow) OtaImageWriter(target, total));
            if (writer && !writer->Begin(block.get(), size, {}, true)) {
                writer.reset();
            }
        }
        written = writer && writer->Write(block.get(), size);
        if (written) {
            status.received = offset + size;
            last_block_crc = crc;
            last_activity_us = esp_timer_get_time();
        } else {
            writer.reset();
            status.phase = Phase::Failed;
            status.error = "upload_failed";
        }
    }
    return written ? SendBlockAck(request, offset + size) : SendStatus(request);
}

esp_err_t FinishFirmware(httpd_req_t* request) {
    char query[48];
    char id[kUploadIdLength + 1];
    if (request->content_len != 0 ||
        httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK || !ReadUploadId(query, id)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid firmware upload ID");
    }

    std::unique_ptr<OtaImageWriter> completed;
    bool accepted;
    {
        const std::lock_guard<std::mutex> lock(firmware_mutex);
        ExpireUploadLocked();
        accepted = upload_id == id && status.received == status.total;
        if (accepted && status.phase == Phase::Uploading && writer) {
            completed = std::move(writer);
            last_activity_us = esp_timer_get_time();
        }
    }
    if (!accepted) {
        return SendBusy(request);
    }
    if (completed) {
        const bool installed = completed->Finish();
        const std::lock_guard<std::mutex> lock(firmware_mutex);
        status.phase = installed ? Phase::Ready : Phase::Failed;
        status.error = installed ? "" : "upload_failed";
        if (installed) {
            ESP_LOGI(kTag, "Firmware verified: %u bytes in %u ms", static_cast<unsigned>(status.total),
                     static_cast<unsigned>((esp_timer_get_time() - started_us) / 1000));
        }
    }
    return SendStatus(request);
}

}  // namespace

bool IsOneGFirmwareUploadActive() {
    const std::lock_guard<std::mutex> lock(firmware_mutex);
    ExpireUploadLocked();
    return status.phase == Phase::Uploading;
}

bool TryStartOneGPortalWifiScan() {
    const std::lock_guard<std::mutex> lock(firmware_mutex);
    ExpireUploadLocked();
    wifi_scan_config_t scan{};
    // Listen for two typical beacon intervals before leaving each channel.
    scan.scan_type = WIFI_SCAN_TYPE_PASSIVE;
    scan.scan_time.passive = 220;
    scan.home_chan_dwell_time = 80;
    return status.phase != Phase::Uploading && esp_wifi_scan_start(&scan, false) == ESP_OK;
}

void NotifyOneGProvisioningResult(bool saved) {
    Application::GetInstance().Schedule([saved] {
        auto& portal = WifiConfigurationAp::GetInstance();
        std::string message = saved ? "Wi-Fi 连接成功，已保存\n" : "Wi-Fi 连接失败，可在网页重试\n";
        message += portal.GetSsid() + "\n" + portal.GetWebServerUrl();
        Board::GetInstance().GetDisplay()->SetChatMessage("wifi_config", message.c_str());
    });
}

void RegisterOneGFirmwareHandlers(httpd_handle_t server, bool (*is_connecting)()) {
    wifi_is_connecting = is_connecting;
    const httpd_uri_t handlers[] = {
        {.uri = "/firmware/status", .method = HTTP_GET, .handler = SendStatus},
        {.uri = "/firmware/upload", .method = HTTP_POST, .handler = UploadFirmware},
        {.uri = "/firmware/finish", .method = HTTP_POST, .handler = FinishFirmware},
    };
    for (const auto& handler : handlers) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &handler));
    }
}
