#include "ota.h"
#include "ota_image_writer.h"
#include "system_info.h"
#include "settings.h"
#include "assets/lang_config.h"

#include <cJSON.h>
#include <esp_log.h>
#include <esp_partition.h>
#include <esp_ota_ops.h>
#include <esp_app_format.h>
#include <esp_image_format.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#ifdef SOC_HMAC_SUPPORTED
#include <esp_hmac.h>
#endif

#include <cstring>
#include <vector>
#include <sstream>
#include <algorithm>
#include <array>
#include <charconv>
#include <string_view>

#ifdef CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1
#include <esp_http_client.h>
#include <esp_crt_bundle.h>
#endif

#define TAG "Ota"

namespace {

#ifdef CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1
// Use the IDF transport on Wi-Fi so OTA timeouts apply to opening the socket too.
class WifiOtaHttp : public Http {
public:
    ~WifiOtaHttp() override { Close(); }
    void SetTimeout(int timeout_ms) override { timeout_ms_ = timeout_ms; }
    void SetHeader(const std::string& key, const std::string& value) override { headers_[key] = value; }
    void SetContent(std::string&& content) override { content_ = std::move(content); }

    bool Open(const std::string& method, const std::string& url) override {
        Close();
        esp_http_client_config_t config{};
        config.url = url.c_str();
        config.method = method == "POST" ? HTTP_METHOD_POST : HTTP_METHOD_GET;
        config.timeout_ms = timeout_ms_;
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        config.crt_bundle_attach = esp_crt_bundle_attach;
#endif
        client_ = esp_http_client_init(&config);
        if (!client_) {
            return false;
        }
        for (const auto& [key, value] : headers_) {
            esp_http_client_set_header(client_, key.c_str(), value.c_str());
        }
        if (esp_http_client_open(client_, content_.size()) != ESP_OK) {
            Close();
            return false;
        }
        for (size_t sent = 0; sent < content_.size();) {
            const int count = Write(content_.data() + sent, content_.size() - sent);
            if (count <= 0) {
                Close();
                return false;
            }
            sent += count;
        }
        if (esp_http_client_fetch_headers(client_) < 0) {
            Close();
            return false;
        }
        return true;
    }

    void Close() override {
        if (client_) {
            esp_http_client_cleanup(client_);
            client_ = nullptr;
        }
    }

    int Read(char* buffer, size_t size) override {
        const int count = esp_http_client_read(client_, buffer, size);
        if (count == 0 && (GetBodyLength() || esp_http_client_is_chunked_response(client_)) &&
            !esp_http_client_is_complete_data_received(client_)) {
            return -1;
        }
        return count;
    }
    int Write(const char* buffer, size_t size) override { return esp_http_client_write(client_, buffer, size); }
    int GetStatusCode() override { return esp_http_client_get_status_code(client_); }
    std::string GetResponseHeader(const std::string&) const override { return {}; }
    size_t GetBodyLength() override {
        const auto length = esp_http_client_get_content_length(client_);
        return length > 0 ? static_cast<size_t>(length) : 0;
    }
    std::string ReadAll() override {
        std::string data;
        char buffer[512];
        for (;;) {
            const int count = Read(buffer, sizeof(buffer));
            if (count == 0) {
                return data;
            }
            if (count < 0 || data.size() + count > 64 * 1024) {
                return {};
            }
            data.append(buffer, count);
        }
    }

private:
    esp_http_client_handle_t client_ = nullptr;
    int timeout_ms_ = 10000;
    std::map<std::string, std::string> headers_;
    std::string content_;
};
#endif

std::unique_ptr<Http> CreateOtaHttp() {
    auto& board = Board::GetInstance();
#ifdef CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1
    if (board.GetBoardType() == "wifi") {
        return std::make_unique<WifiOtaHttp>();
    }
#endif
    return board.GetNetwork()->CreateHttp(0);
}

#if defined(CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1) && defined(CONFIG_ONE_G_OTA_URL)
struct StaticManifestRequest {
    std::string url;
    bool required = false;
};

StaticManifestRequest ResolveStaticManifest(std::string_view url, std::string_view server_url) {
    if (!url.starts_with("http://") && !url.starts_with("https://")) {
        return {};
    }

    const auto end = url.find_first_of("?#");
    const auto base = url.substr(0, end);
    const auto host_start = url.find("://") + 3;
    if (base.size() <= host_start || base[host_start] == '/') {
        return {};
    }
    const auto path_start = base.find('/', host_start);
    if (path_start != std::string_view::npos && base.substr(path_start).ends_with("/latest.json")) {
        return {std::string(url), true};
    }
    // The official configuration endpoint uses the dynamic OTA protocol.
    const bool built_in = url == CONFIG_ONE_G_OTA_URL;
    if (!built_in && url == server_url) {
        return {};
    }

    std::string manifest(base);
    if (!manifest.ends_with('/')) {
        manifest += '/';
    }
    manifest += "latest.json";
    if (end != std::string_view::npos) {
        manifest += url.substr(end);
    }
    return {std::move(manifest), built_in};
}
#endif

}  // namespace

Ota::Ota() : current_version_(esp_app_get_description()->version) {
#ifdef ESP_EFUSE_BLOCK_USR_DATA
    // Read Serial Number from efuse user_data
    uint8_t serial_number[33] = {0};
    if (esp_efuse_read_field_blob(ESP_EFUSE_USER_DATA, serial_number, 32 * 8) == ESP_OK) {
        if (serial_number[0] == 0) {
            has_serial_number_ = false;
        } else {
            serial_number_ = std::string(reinterpret_cast<char*>(serial_number), 32);
            has_serial_number_ = true;
        }
    }
#endif
}

Ota::~Ota() {
}

std::string Ota::GetCheckVersionUrl() {
    Settings settings("wifi", false);
    std::string url = settings.GetString("ota_url");
    if (url.empty()) {
#if defined(CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1) && defined(CONFIG_ONE_G_OTA_URL)
        url = CONFIG_ONE_G_OTA_URL;
#else
        url = CONFIG_OTA_URL;
#endif
    }
    return url;
}

std::string Ota::GetServerConfigUrl() {
#ifdef CONFIG_OTA_URL
    return CONFIG_OTA_URL;
#else
    return {};
#endif
}

bool Ota::UsesStaticManifest() {
#if defined(CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1) && defined(CONFIG_ONE_G_OTA_URL)
    // Defer the startup check only for known static sources.
    return ResolveStaticManifest(GetCheckVersionUrl(), GetServerConfigUrl()).required;
#else
    return false;
#endif
}

std::unique_ptr<Http> Ota::SetupHttp() {
    auto& board = Board::GetInstance();
    auto http = CreateOtaHttp();
    auto user_agent = SystemInfo::GetUserAgent();
    http->SetHeader("Activation-Version", has_serial_number_ ? "2" : "1");
    http->SetHeader("Device-Id", SystemInfo::GetMacAddress().c_str());
    http->SetHeader("Client-Id", board.GetUuid());
    if (has_serial_number_) {
        http->SetHeader("Serial-Number", serial_number_.c_str());
        ESP_LOGI(TAG, "Setup HTTP, User-Agent: %s, Serial-Number: %s", user_agent.c_str(), serial_number_.c_str());
    }
    http->SetHeader("User-Agent", user_agent);
    http->SetHeader("Accept-Language", Lang::CODE);
    http->SetHeader("Content-Type", "application/json");

    return http;
}

/* 
 * Specification: https://ccnphfhqs21z.feishu.cn/wiki/FjW6wZmisimNBBkov6OcmfvknVd
 */
bool Ota::CheckVersion() {
    is_static_manifest_ = false;
    has_new_version_ = false;
    firmware_version_.clear();
    firmware_url_.clear();
    auto& board = Board::GetInstance();

    ESP_LOGI(TAG, "Current version: %s", current_version_.c_str());

    std::string url = GetCheckVersionUrl();
    if (url.length() < 10) {
        ESP_LOGE(TAG, "Check version URL is not properly set");
        return false;
    }

    using JsonPtr = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
    auto request_json = [this](const char* method, const std::string& request_url,
                               std::string request_body) -> JsonPtr {
        auto http = SetupHttp();
#ifdef CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1
        http->SetTimeout(4000);
#endif
        http->SetContent(std::move(request_body));
        if (!http->Open(method, request_url)) {
            ESP_LOGW(TAG, "Failed to open %s OTA connection", method);
            return {nullptr, cJSON_Delete};
        }
        if (const int status = http->GetStatusCode(); status != 200) {
            ESP_LOGW(TAG, "%s OTA request returned HTTP %d", method, status);
            return {nullptr, cJSON_Delete};
        }
        auto data = http->ReadAll();
        http->Close();
        JsonPtr root(cJSON_Parse(data.c_str()), cJSON_Delete);
        if (!cJSON_IsObject(root.get())) {
            ESP_LOGW(TAG, "Invalid JSON in %s OTA response", method);
            return {nullptr, cJSON_Delete};
        }
        return root;
    };

    auto read_firmware_release = [this](const cJSON* root) {
        const cJSON* firmware = cJSON_GetObjectItem(root, "firmware");
#ifdef CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1
        // ONE-G accepts either a firmware object or a flat manifest.
        if (!cJSON_IsObject(firmware)) {
            firmware = root;
        }
#endif
        const char* version = cJSON_GetStringValue(cJSON_GetObjectItem(firmware, "version"));
        const char* image_url = cJSON_GetStringValue(cJSON_GetObjectItem(firmware, "url"));
        if (!version || ParseVersion(version).empty() || !image_url ||
            (!std::string_view(image_url).starts_with("http://") &&
             !std::string_view(image_url).starts_with("https://"))) {
            return false;
        }
        firmware_version_ = version;
        firmware_url_ = image_url;
        const auto* force = cJSON_GetObjectItem(firmware, "force");
        has_new_version_ = IsNewVersionAvailable(current_version_, firmware_version_) ||
                           (cJSON_IsNumber(force) && force->valueint == 1);
        ESP_LOGI(TAG, "Firmware release: %s, update available: %d", version, has_new_version_);
        return true;
    };

#if defined(CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1) && defined(CONFIG_ONE_G_OTA_URL)
    const auto manifest = ResolveStaticManifest(url, GetServerConfigUrl());
    if (!manifest.url.empty()) {
        const auto path = std::string_view(manifest.url).substr(0, manifest.url.find_first_of("?#"));
        ESP_LOGI(TAG, "Checking static OTA manifest: %.*s", static_cast<int>(path.size()), path.data());
        const auto response = request_json("GET", manifest.url, {});
        if (response && read_firmware_release(response.get())) {
            is_static_manifest_ = true;
            return true;
        }
        if (manifest.required) {
            ESP_LOGW(TAG, "OTA manifest has no valid firmware version and URL");
            return false;
        }
        ESP_LOGI(TAG, "Static OTA manifest unavailable, checking dynamic OTA endpoint");
    }
#endif

    auto request_body = board.GetSystemInfoJson();
    const char* method = request_body.empty() ? "GET" : "POST";
    const auto response = request_json(method, url, std::move(request_body));
    if (!response) {
        return false;
    }
    auto* root = response.get();
    read_firmware_release(root);

    activation_base_url_ = url;
    has_activation_code_ = false;
    has_activation_challenge_ = false;
    cJSON *activation = cJSON_GetObjectItem(root, "activation");
    if (cJSON_IsObject(activation)) {
        cJSON* message = cJSON_GetObjectItem(activation, "message");
        if (cJSON_IsString(message)) {
            activation_message_ = message->valuestring;
        }
        cJSON* code = cJSON_GetObjectItem(activation, "code");
        if (cJSON_IsString(code)) {
            activation_code_ = code->valuestring;
            has_activation_code_ = true;
        }
        cJSON* challenge = cJSON_GetObjectItem(activation, "challenge");
        if (cJSON_IsString(challenge)) {
            activation_challenge_ = challenge->valuestring;
            has_activation_challenge_ = true;
        }
        cJSON* timeout_ms = cJSON_GetObjectItem(activation, "timeout_ms");
        if (cJSON_IsNumber(timeout_ms)) {
            activation_timeout_ms_ = timeout_ms->valueint;
        }
    }

    has_mqtt_config_ = false;
    cJSON *mqtt = cJSON_GetObjectItem(root, "mqtt");
    if (cJSON_IsObject(mqtt)) {
        Settings settings("mqtt", true);
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, mqtt) {
            if (cJSON_IsString(item)) {
                if (settings.GetString(item->string) != item->valuestring) {
                    settings.SetString(item->string, item->valuestring);
                }
            } else if (cJSON_IsNumber(item)) {
                if (settings.GetInt(item->string) != item->valueint) {
                    settings.SetInt(item->string, item->valueint);
                }
            }
        }
        has_mqtt_config_ = true;
    } else {
        ESP_LOGI(TAG, "No mqtt section found !");
    }

    has_websocket_config_ = false;
    cJSON *websocket = cJSON_GetObjectItem(root, "websocket");
    if (cJSON_IsObject(websocket)) {
        Settings settings("websocket", true);
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, websocket) {
            if (cJSON_IsString(item)) {
                if (settings.GetString(item->string) != item->valuestring) {
                    settings.SetString(item->string, item->valuestring);
                }
            } else if (cJSON_IsNumber(item)) {
                if (settings.GetInt(item->string) != item->valueint) {
                    settings.SetInt(item->string, item->valueint);
                }
            }
        }
        has_websocket_config_ = true;
    } else {
        ESP_LOGI(TAG, "No websocket section found!");
    }

    has_server_time_ = false;
    cJSON *server_time = cJSON_GetObjectItem(root, "server_time");
    if (cJSON_IsObject(server_time)) {
        cJSON *timestamp = cJSON_GetObjectItem(server_time, "timestamp");
        cJSON *timezone_offset = cJSON_GetObjectItem(server_time, "timezone_offset");
        
        if (cJSON_IsNumber(timestamp)) {
            // 设置系统时间
            struct timeval tv;
            double ts = timestamp->valuedouble;
            
            // 如果有时区偏移，计算本地时间
            if (cJSON_IsNumber(timezone_offset)) {
                ts += (timezone_offset->valueint * 60 * 1000); // 转换分钟为毫秒
            }
            
            tv.tv_sec = (time_t)(ts / 1000);  // 转换毫秒为秒
            tv.tv_usec = (suseconds_t)((long long)ts % 1000) * 1000;  // 剩余的毫秒转换为微秒
            settimeofday(&tv, NULL);
            has_server_time_ = true;
        }
    } else {
        if (is_static_manifest_) {
            ESP_LOGI(TAG, "Static OTA manifest has no server_time; clock not updated");
        } else {
            ESP_LOGW(TAG, "No server_time section found!");
        }
    }

    has_new_version_ = false;
    return true;
}

bool Ota::FetchOfficialServerConfig() {
    auto& board = Board::GetInstance();
    const std::string url = GetServerConfigUrl();
    if (url.length() < 10) {
        ESP_LOGE(TAG, "Official Xiaozhi OTA URL is not properly set");
        return false;
    }

    ESP_LOGI(TAG, "Fetching official Xiaozhi server config: %s", url.c_str());
    auto http = SetupHttp();
#ifdef CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1
    http->SetTimeout(4000);
#endif
    auto data = board.GetSystemInfoJson();
    http->SetContent(std::move(data));
    if (!http->Open("POST", url)) {
        ESP_LOGE(TAG, "Failed to open official Xiaozhi OTA connection");
        return false;
    }

    auto status_code = http->GetStatusCode();
    if (status_code != 200) {
        ESP_LOGE(TAG, "Official Xiaozhi OTA returned status code: %d", status_code);
        http->Close();
        return false;
    }

    data = http->ReadAll();
    http->Close();

    cJSON* root = cJSON_Parse(data.c_str());
    if (root == nullptr) {
        ESP_LOGE(TAG, "Failed to parse official Xiaozhi OTA response");
        return false;
    }

    activation_base_url_ = url;
    has_activation_code_ = false;
    has_activation_challenge_ = false;
    cJSON* activation = cJSON_GetObjectItem(root, "activation");
    if (cJSON_IsObject(activation)) {
        cJSON* message = cJSON_GetObjectItem(activation, "message");
        if (cJSON_IsString(message)) {
            activation_message_ = message->valuestring;
        }
        cJSON* code = cJSON_GetObjectItem(activation, "code");
        if (cJSON_IsString(code)) {
            activation_code_ = code->valuestring;
            has_activation_code_ = true;
        }
        cJSON* challenge = cJSON_GetObjectItem(activation, "challenge");
        if (cJSON_IsString(challenge)) {
            activation_challenge_ = challenge->valuestring;
            has_activation_challenge_ = true;
        }
        cJSON* timeout_ms = cJSON_GetObjectItem(activation, "timeout_ms");
        if (cJSON_IsNumber(timeout_ms)) {
            activation_timeout_ms_ = timeout_ms->valueint;
        }
    }

    has_mqtt_config_ = false;
    cJSON* mqtt = cJSON_GetObjectItem(root, "mqtt");
    if (cJSON_IsObject(mqtt)) {
        Settings settings("mqtt", true);
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, mqtt) {
            if (cJSON_IsString(item)) {
                settings.SetString(item->string, item->valuestring);
            } else if (cJSON_IsNumber(item)) {
                settings.SetInt(item->string, item->valueint);
            }
        }
        has_mqtt_config_ = true;
        ESP_LOGI(TAG, "Official Xiaozhi MQTT configuration saved");
    }

    has_websocket_config_ = false;
    cJSON* websocket = cJSON_GetObjectItem(root, "websocket");
    if (cJSON_IsObject(websocket)) {
        Settings settings("websocket", true);
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, websocket) {
            if (cJSON_IsString(item)) {
                settings.SetString(item->string, item->valuestring);
            } else if (cJSON_IsNumber(item)) {
                settings.SetInt(item->string, item->valueint);
            }
        }
        has_websocket_config_ = true;
        ESP_LOGI(TAG, "Official Xiaozhi WebSocket configuration saved");
    }

    has_server_time_ = false;
    cJSON* server_time = cJSON_GetObjectItem(root, "server_time");
    if (cJSON_IsObject(server_time)) {
        cJSON* timestamp = cJSON_GetObjectItem(server_time, "timestamp");
        cJSON* timezone_offset = cJSON_GetObjectItem(server_time, "timezone_offset");
        if (cJSON_IsNumber(timestamp)) {
            double ts = timestamp->valuedouble;
            if (cJSON_IsNumber(timezone_offset)) {
                ts += timezone_offset->valueint * 60 * 1000;
            }
            struct timeval tv;
            tv.tv_sec = (time_t)(ts / 1000);
            tv.tv_usec = (suseconds_t)((long long)ts % 1000) * 1000;
            settimeofday(&tv, nullptr);
            has_server_time_ = true;
        }
    }

    cJSON_Delete(root);
    if (!has_mqtt_config_ && !has_websocket_config_) {
        ESP_LOGE(TAG, "Official Xiaozhi OTA response has no MQTT or WebSocket configuration");
        return false;
    }
    return true;
}

void Ota::MarkCurrentVersionValid() {
    auto partition = esp_ota_get_running_partition();
    if (strcmp(partition->label, "factory") == 0) {
        ESP_LOGI(TAG, "Running from factory partition, skipping");
        return;
    }

    ESP_LOGI(TAG, "Running partition: %s", partition->label);
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(partition, &state) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get state of partition");
        return;
    }

    if (state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "Marking firmware as valid");
        esp_ota_mark_app_valid_cancel_rollback();
    }
}

namespace {
constexpr size_t kDescriptorOffset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
constexpr size_t kImageHeaderSize = kDescriptorOffset + sizeof(esp_app_desc_t);
}

OtaImageWriter::OtaImageWriter(const esp_partition_t* partition, size_t size)
    : partition_(partition), size_(size) {
}

OtaImageWriter::~OtaImageWriter() {
    if (handle_) {
        esp_ota_abort(*handle_);
    }
}

bool OtaImageWriter::Begin(const char* data, size_t length, std::string_view expected_version,
                           bool require_same_project) {
    if (!partition_ || length < kImageHeaderSize ||
        (size_ != 0 && (size_ < kImageHeaderSize || size_ > partition_->size))) {
        ESP_LOGE(TAG, "OTA image size is invalid for the update partition");
        return false;
    }
    esp_app_desc_t descriptor;
    std::memcpy(&descriptor, data + kDescriptorOffset, sizeof(descriptor));
    const auto* current = esp_app_get_description();
    if (static_cast<uint8_t>(data[0]) != ESP_IMAGE_HEADER_MAGIC ||
        descriptor.magic_word != ESP_APP_DESC_MAGIC_WORD ||
        (require_same_project && std::strncmp(descriptor.project_name, current->project_name,
                                              sizeof(descriptor.project_name)) != 0) ||
        (!expected_version.empty() &&
         expected_version != std::string_view(descriptor.version, strnlen(descriptor.version, sizeof(descriptor.version))))) {
        ESP_LOGE(TAG, "OTA image header, project or manifest version does not match");
        return false;
    }
    esp_ota_handle_t handle;
    const auto result = esp_ota_begin(partition_, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "Cannot begin firmware OTA: %s", esp_err_to_name(result));
        return false;
    }
    handle_ = handle;
    return true;
}

bool OtaImageWriter::Write(const char* data, size_t length) {
    if (!handle_ || length > partition_->size - written_ || (size_ != 0 && length > size_ - written_)) {
        ESP_LOGE(TAG, "OTA write exceeds the expected image or partition size");
        return false;
    }
    const auto result = esp_ota_write(*handle_, data, length);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "Cannot write firmware OTA image: %s", esp_err_to_name(result));
        return false;
    }
    written_ += length;
    return true;
}

bool OtaImageWriter::Finish() {
    if (!handle_ || (size_ != 0 && written_ != size_)) {
        ESP_LOGE(TAG, "Incomplete OTA image: %u/%u bytes",
                 static_cast<unsigned>(written_), static_cast<unsigned>(size_));
        return false;
    }
    auto result = esp_ota_end(*handle_);
    handle_.reset();
    if (result == ESP_OK) {
        result = esp_ota_set_boot_partition(partition_);
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "Cannot validate or select OTA image: %s", esp_err_to_name(result));
    }
    return result == ESP_OK;
}

bool Ota::InstallImage(size_t size, const std::function<int(char*, size_t)>& read,
                       const std::function<void(size_t)>& progress,
                       const std::string& expected_version, bool require_same_project) {
    const auto* partition = esp_ota_get_next_update_partition(nullptr);
    if (!partition || (size != 0 && (size < kImageHeaderSize || size > partition->size))) {
        ESP_LOGE(TAG, "OTA image size is invalid for the update partition");
        return false;
    }

    std::array<char, 1024> buffer{};
    size_t header_received = 0;
    while (header_received < kImageHeaderSize) {
        const auto remaining = kImageHeaderSize - header_received;
        const int received = read(buffer.data() + header_received, remaining);
        if (received <= 0 || static_cast<size_t>(received) > remaining) {
            ESP_LOGE(TAG, "Incomplete OTA image header");
            return false;
        }
        header_received += received;
    }

    OtaImageWriter writer(partition, size);
    if (!writer.Begin(buffer.data(), header_received, expected_version, require_same_project)) {
        return false;
    }
    size_t written = 0;
    int chunk = header_received;
    while (chunk > 0) {
        if (static_cast<size_t>(chunk) > buffer.size() || !writer.Write(buffer.data(), chunk)) {
            return false;
        }
        written += chunk;
        if (progress) {
            progress(written);
        }
        chunk = read(buffer.data(), buffer.size());
    }
    if (chunk < 0) {
        ESP_LOGE(TAG, "Incomplete OTA image: %u/%u bytes",
                 static_cast<unsigned>(written), static_cast<unsigned>(size));
        return false;
    }
    return writer.Finish();
}

bool Ota::Upgrade(const std::string& firmware_url) {
    ESP_LOGI(TAG, "Upgrading firmware from %s", firmware_url.c_str());
    auto http = CreateOtaHttp();
    if (!http || !http->Open("GET", firmware_url)) {
        ESP_LOGE(TAG, "Failed to open firmware download");
        return false;
    }
    if (http->GetStatusCode() != 200) {
        ESP_LOGE(TAG, "Firmware download returned HTTP %d", http->GetStatusCode());
        http->Close();
        return false;
    }

    const size_t size = http->GetBodyLength();
    size_t last_written = 0;
    int64_t last_update = esp_timer_get_time();
    const bool success = InstallImage(size, [&](char* buffer, size_t capacity) {
        return http->Read(buffer, capacity);
    }, [&](size_t written) {
        const auto now = esp_timer_get_time();
        if (upgrade_callback_ && (now - last_update >= 1000000 || written == size)) {
            upgrade_callback_(size ? written * 100 / size : 0, written - last_written);
            last_written = written;
            last_update = now;
        }
    }, firmware_url == firmware_url_ ? firmware_version_ : std::string());
    http->Close();
    return success;
}

bool Ota::StartUpgrade(std::function<void(int progress, size_t speed)> callback) {
    upgrade_callback_ = callback;
    return Upgrade(firmware_url_);
}

bool Ota::StartUpgradeFromUrl(const std::string& url, std::function<void(int progress, size_t speed)> callback) {
    upgrade_callback_ = callback;
    return Upgrade(url);
}

std::vector<int> Ota::ParseVersion(const std::string& version) {
    std::vector<int> versionNumbers;
    std::stringstream ss(version);
    std::string segment;
    
    while (std::getline(ss, segment, '.')) {
        int value = 0;
        const auto parsed = std::from_chars(segment.data(), segment.data() + segment.size(), value);
        if (parsed.ec != std::errc() || value < 0) {
            return {};
        }
        versionNumbers.push_back(value);
    }
    
    return versionNumbers;
}

bool Ota::IsNewVersionAvailable(const std::string& currentVersion, const std::string& newVersion) {
    std::vector<int> current = ParseVersion(currentVersion);
    std::vector<int> newer = ParseVersion(newVersion);
    if (current.empty() || newer.empty()) {
        return false;
    }

    for (size_t i = 0; i < std::min(current.size(), newer.size()); ++i) {
        if (newer[i] > current[i]) {
            return true;
        } else if (newer[i] < current[i]) {
            return false;
        }
    }
    
    return newer.size() > current.size();
}

std::string Ota::GetActivationPayload() {
    if (!has_serial_number_) {
        return "{}";
    }

    std::string hmac_hex;
#ifdef SOC_HMAC_SUPPORTED
    uint8_t hmac_result[32]; // SHA-256 输出为32字节
    
    // 使用Key0计算HMAC
    esp_err_t ret = esp_hmac_calculate(HMAC_KEY0, (uint8_t*)activation_challenge_.data(), activation_challenge_.size(), hmac_result);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "HMAC calculation failed: %s", esp_err_to_name(ret));
        return "{}";
    }

    for (size_t i = 0; i < sizeof(hmac_result); i++) {
        char buffer[3];
        sprintf(buffer, "%02x", hmac_result[i]);
        hmac_hex += buffer;
    }
#endif

    cJSON *payload = cJSON_CreateObject();
    cJSON_AddStringToObject(payload, "algorithm", "hmac-sha256");
    cJSON_AddStringToObject(payload, "serial_number", serial_number_.c_str());
    cJSON_AddStringToObject(payload, "challenge", activation_challenge_.c_str());
    cJSON_AddStringToObject(payload, "hmac", hmac_hex.c_str());
    auto json_str = cJSON_PrintUnformatted(payload);
    std::string json(json_str);
    cJSON_free(json_str);
    cJSON_Delete(payload);

    ESP_LOGI(TAG, "Activation payload: %s", json.c_str());
    return json;
}

esp_err_t Ota::Activate() {
    if (!has_activation_challenge_) {
        ESP_LOGW(TAG, "No activation challenge found");
        return ESP_FAIL;
    }

    std::string url = activation_base_url_;
    if (url.empty()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (url.back() != '/') {
        url += "/activate";
    } else {
        url += "activate";
    }

    auto http = SetupHttp();

    std::string data = GetActivationPayload();
    http->SetContent(std::move(data));

    if (!http->Open("POST", url)) {
        ESP_LOGE(TAG, "Failed to open HTTP connection");
        return ESP_FAIL;
    }
    
    auto status_code = http->GetStatusCode();
    if (status_code == 202) {
        return ESP_ERR_TIMEOUT;
    }
    if (status_code != 200) {
        ESP_LOGE(TAG, "Failed to activate, code: %d, body: %s", status_code, http->ReadAll().c_str());
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Activation successful");
    return ESP_OK;
}
