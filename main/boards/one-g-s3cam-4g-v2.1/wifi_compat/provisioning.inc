// Included by the board-specific wifi_configuration_ap.cc.
#include <esp_random.h>
#include <esp_system.h>
#include <freertos/task.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <new>
#include <string_view>

#include "../one_g_firmware_portal.h"

#include "../one_g_hardware_config.h"
#include "../one_g_servo_config.h"
#ifdef CONFIG_USE_CUSTOM_WAKE_WORD
#include "../one_g_wake_word_config.h"
#endif

namespace {

enum class ProvisioningPhase { Unknown, Connecting, Connected, Failed, Restarting };
enum class ProvisioningFailure { Connection, Authentication, AuthenticationTimeout, NoNetwork, Address, Save };

std::mutex provisioning_mutex;
std::mutex saved_wifi_mutex;
std::string provisioning_id;
ProvisioningPhase provisioning_phase = ProvisioningPhase::Unknown;
ProvisioningFailure provisioning_failure = ProvisioningFailure::Connection;
esp_netif_t* provisioning_sta_netif = nullptr;
std::atomic<bool> provisioning_associated{false};
std::atomic<int> provisioning_disconnect_reason{0};
std::atomic<bool> provisioning_retrying{false};
// Scan state is protected by WifiConfigurationAp::mutex_.
bool provisioning_initial_scan_pending = false;
std::atomic<bool> provisioning_scanning{false};
bool provisioning_scan_failed = false;

// Pick once at SoftAP startup, before the portal begins serving clients.
uint8_t PickProvisioningChannel() {
    constexpr std::array<uint8_t, 3> channels{1, 6, 11};
    return channels[esp_random() % channels.size()];
}

// Called with the portal mutex held. A concurrent request uses the same scan.
bool StartProvisioningScan() {
    if (!provisioning_scanning) {
        provisioning_scanning = TryStartOneGPortalWifiScan();
        provisioning_scan_failed = !provisioning_scanning;
        if (provisioning_scanning) {
            provisioning_initial_scan_pending = false;
        }
    }
    return provisioning_scanning;
}

void RestoreProvisioningDhcp() {
    // A failed DHCP restart may leave the client stopped across associations.
    esp_netif_dhcp_status_t status;
    if (esp_netif_dhcpc_get_status(provisioning_sta_netif, &status) == ESP_OK &&
        status == ESP_NETIF_DHCP_STOPPED) {
        const auto result = esp_netif_dhcpc_start(provisioning_sta_netif);
        if (result != ESP_OK && result != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
            ESP_LOGW("WifiConfigurationAp", "Could not restore provisioning DHCP: %s", esp_err_to_name(result));
        }
    }
}

void RetryProvisioningDhcp() {
    esp_netif_ip_info_t ip{};
    if (esp_netif_get_ip_info(provisioning_sta_netif, &ip) == ESP_OK && ip.ip.addr != 0) {
        // A lease may have arrived just as the first wait expired. Wait for its event.
        return;
    }

    ESP_LOGW("WifiConfigurationAp", "Provisioning DHCP timed out, restarting the STA DHCP client");
    esp_err_t result = esp_netif_dhcpc_stop(provisioning_sta_netif);
    if (result == ESP_OK || result == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        result = esp_netif_dhcpc_start(provisioning_sta_netif);
    }
    if (result != ESP_OK && result != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
        ESP_LOGW("WifiConfigurationAp", "Could not restart provisioning DHCP: %s", esp_err_to_name(result));
    }
}

bool IsProvisioningActive() {
    const std::lock_guard<std::mutex> lock(provisioning_mutex);
    return provisioning_phase == ProvisioningPhase::Connecting || provisioning_phase == ProvisioningPhase::Connected ||
           provisioning_phase == ProvisioningPhase::Restarting;
}

bool RetryableProvisioningFailure(int reason) {
    switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_ASSOC_EXPIRE:
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_BEACON_TIMEOUT:
    case WIFI_REASON_NO_AP_FOUND:
        return true;
    default:
        return false;
    }
}

ProvisioningFailure ProvisioningError() {
    switch (provisioning_disconnect_reason.load()) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return ProvisioningFailure::Authentication;
    case WIFI_REASON_AUTH_EXPIRE:
        return ProvisioningFailure::AuthenticationTimeout;
    case WIFI_REASON_NO_AP_FOUND:
        return ProvisioningFailure::NoNetwork;
    case 0:
        if (provisioning_associated.load()) {
            return ProvisioningFailure::Address;
        }
        break;
    }
    return ProvisioningFailure::Connection;
}

struct ProvisioningRequest {
    WifiConfigurationAp* portal;
    std::string ssid;
    std::string password;
};

bool IsProvisionedNetworkSaved(const ProvisioningRequest& request) {
    const std::lock_guard<std::mutex> lock(saved_wifi_mutex);
    nvs_handle_t nvs;
    if (nvs_open("wifi", NVS_READONLY, &nvs) != ESP_OK) {
        return false;
    }
    char ssid[33];
    char password[65];
    size_t ssid_size = sizeof(ssid);
    size_t password_size = sizeof(password);
    const bool saved = nvs_get_str(nvs, "ssid", ssid, &ssid_size) == ESP_OK &&
                       nvs_get_str(nvs, "password", password, &password_size) == ESP_OK &&
                       request.ssid == ssid && request.password == password;
    nvs_close(nvs);
    return saved;
}

esp_err_t SendProvisioningJson(httpd_req_t* request, const char* json) {
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "Connection", "close");
    return httpd_resp_sendstr(request, json);
}

bool ValidProvisioningId(std::string_view id) {
    return id.size() >= 8 && id.size() <= 32 &&
           id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz-") == std::string_view::npos;
}

bool ReadProvisioningId(httpd_req_t* request, char (&id)[33]) {
    char query[64];
    return httpd_req_get_url_query_str(request, query, sizeof(query)) == ESP_OK &&
           httpd_query_key_value(query, "id", id, sizeof(id)) == ESP_OK && ValidProvisioningId(id);
}

void RunProvisioning(void* arg) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    // Give the AP client a chance to receive the acknowledgment before a channel change.
    vTaskDelay(pdMS_TO_TICKS(200));
    bool saved = false;
    ProvisioningFailure failure = ProvisioningFailure::Connection;
    {
        const std::unique_ptr<ProvisioningRequest> request(static_cast<ProvisioningRequest*>(arg));
        const bool connected = request->portal->ConnectToWifi(request->ssid, request->password);
        if (connected) {
            request->portal->Save(request->ssid, request->password);
            saved = IsProvisionedNetworkSaved(*request);
            if (!saved) {
                ESP_LOGE("WifiConfigurationAp", "Could not verify saved Wi-Fi credentials");
                failure = ProvisioningFailure::Save;
                esp_wifi_disconnect();
            }
        } else {
            failure = ProvisioningError();
        }
    }
    if (saved) {
        ESP_LOGI("WifiConfigurationAp", "Wi-Fi saved, waiting for the portal to display the result");
    }
    NotifyOneGProvisioningResult(saved);
    {
        const std::lock_guard<std::mutex> lock(provisioning_mutex);
        provisioning_failure = failure;
        provisioning_phase = saved ? ProvisioningPhase::Connected : ProvisioningPhase::Failed;
    }
    vTaskDelete(nullptr);
}

esp_err_t SubmitProvisioning(httpd_req_t* request) {
    if (IsOneGFirmwareUploadActive()) {
        return SendProvisioningJson(request, "{\"success\":false,\"error\":\"firmware_upload\"}");
    }
    const size_t length = request->content_len;
    if (length == 0 || length > 1024) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid request size");
    }
    const std::unique_ptr<char[]> body(new (std::nothrow) char[length + 1]);
    if (!body) {
        return httpd_resp_send_500(request);
    }
    size_t received = 0;
    while (received < length) {
        const int count = httpd_req_recv(request, body.get() + received, length - received);
        if (count == HTTPD_SOCK_ERR_TIMEOUT) {
            return httpd_resp_send_408(request);
        }
        if (count <= 0) {
            return ESP_FAIL;
        }
        received += count;
    }
    body[length] = '\0';
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(
        cJSON_ParseWithOpts(body.get(), nullptr, true), cJSON_Delete);
    if (!cJSON_IsObject(json.get())) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid JSON");
    }
    const char* ssid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json.get(), "ssid"));
    const cJSON* password_item = cJSON_GetObjectItemCaseSensitive(json.get(), "password");
    const char* password = password_item ? cJSON_GetStringValue(password_item) : "";
    if (!ssid || !ssid[0] || strlen(ssid) > 32 || !password || strlen(password) > 64) {
        return SendProvisioningJson(request, "{\"success\":false,\"error\":\"Invalid SSID or password\"}");
    }

    auto* portal = static_cast<WifiConfigurationAp*>(request->user_ctx);
    const auto* id_item = cJSON_GetObjectItemCaseSensitive(json.get(), "request_id");
    if (!id_item) {
        // Older pages and clients expect the synchronous /submit result.
        if (IsProvisioningActive()) {
            return SendProvisioningJson(request, "{\"success\":false,\"error\":\"busy\"}");
        }
        if (!portal->ConnectToWifi(ssid, password)) {
            return SendProvisioningJson(request, "{\"success\":false,\"error\":\"Failed to connect to Wi-Fi\"}");
        }
        portal->Save(ssid, password);
        return SendProvisioningJson(request, "{\"success\":true}");
    }

    const char* id = cJSON_GetStringValue(id_item);
    if (!id || !ValidProvisioningId(id)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid request ID");
    }

    TaskHandle_t task = nullptr;
    const char* result = "{\"success\":true}";
    {
        std::lock_guard<std::mutex> lock(provisioning_mutex);
        if (provisioning_id != id) {
            if (provisioning_phase == ProvisioningPhase::Connecting || provisioning_phase == ProvisioningPhase::Connected ||
                provisioning_phase == ProvisioningPhase::Restarting) {
                result = "{\"success\":false,\"error\":\"busy\"}";
            } else {
                auto* job = new (std::nothrow) ProvisioningRequest{portal, ssid, password};
                if (!job || xTaskCreate(RunProvisioning, "wifi_provision", 4096, job, 5, &task) != pdPASS) {
                    delete job;
                    result = "{\"success\":false,\"error\":\"Failed to start Wi-Fi connection\"}";
                } else {
                    provisioning_id = id;
                    provisioning_associated.store(false);
                    provisioning_retrying.store(false);
                    provisioning_phase = ProvisioningPhase::Connecting;
                }
            }
        }
    }
    const esp_err_t sent = SendProvisioningJson(request, result);
    if (task) {
        xTaskNotifyGive(task);
    }
    return sent;
}

esp_err_t ReadProvisioningStatus(httpd_req_t* request) {
    char id[33]{};
    const bool has_id = httpd_req_get_url_query_len(request) != 0;
    if (has_id && !ReadProvisioningId(request, id)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid request ID");
    }
    ProvisioningPhase phase;
    ProvisioningFailure failure;
    {
        std::lock_guard<std::mutex> lock(provisioning_mutex);
        const bool matches = has_id ? provisioning_id == id : provisioning_phase != ProvisioningPhase::Connecting;
        phase = matches ? provisioning_phase : ProvisioningPhase::Unknown;
        failure = provisioning_failure;
        if (!has_id && (phase == ProvisioningPhase::Connected || phase == ProvisioningPhase::Restarting)) {
            provisioning_id.copy(id, sizeof(id) - 1);
        }
    }
    switch (phase) {
    case ProvisioningPhase::Connecting:
        if (provisioning_associated.load()) {
            return SendProvisioningJson(request, "{\"status\":\"connecting\",\"stage\":\"obtaining_ip\"}");
        }
        return SendProvisioningJson(request, provisioning_retrying.load()
            ? "{\"status\":\"connecting\",\"stage\":\"retrying\"}" : "{\"status\":\"connecting\"}");
    case ProvisioningPhase::Connected:
    case ProvisioningPhase::Restarting: {
        char response[128];
        char address[16]{};
        esp_netif_ip_info_t ip{};
        const auto remote = one_g_servo::GetRemoteConfig();
        if (!one_g_hardware::ActiveConfig().use_modem && !remote.bluetooth && remote.pin &&
            provisioning_sta_netif && esp_netif_get_ip_info(provisioning_sta_netif, &ip) == ESP_OK && ip.ip.addr) {
            snprintf(address, sizeof(address), IPSTR, IP2STR(&ip.ip));
        }
        snprintf(response, sizeof(response), R"({"status":"%s","id":"%s","lan_ip":"%s"})",
                 phase == ProvisioningPhase::Connected ? "connected" : "restarting", id, address);
        return SendProvisioningJson(request, response);
    }
    case ProvisioningPhase::Failed:
        switch (failure) {
        case ProvisioningFailure::Authentication:
            return SendProvisioningJson(request, "{\"status\":\"failed\",\"error\":\"authentication\"}");
        case ProvisioningFailure::AuthenticationTimeout:
            return SendProvisioningJson(request, "{\"status\":\"failed\",\"error\":\"auth_timeout\"}");
        case ProvisioningFailure::NoNetwork:
            return SendProvisioningJson(request, "{\"status\":\"failed\",\"error\":\"no_network\"}");
        case ProvisioningFailure::Address:
            return SendProvisioningJson(request, "{\"status\":\"failed\",\"error\":\"ip_timeout\"}");
        case ProvisioningFailure::Save:
            return SendProvisioningJson(request, "{\"status\":\"failed\",\"error\":\"save_failed\"}");
        default:
            break;
        }
        return SendProvisioningJson(request, "{\"status\":\"failed\"}");
    default:
        return SendProvisioningJson(request, "{\"status\":\"unknown\"}");
    }
}

esp_err_t RestartAfterProvisioning(httpd_req_t* request) {
    char id[33]{};
    if (!ReadProvisioningId(request, id)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid request ID");
    }

    bool accepted = false;
    {
        const std::lock_guard<std::mutex> lock(provisioning_mutex);
        if (provisioning_id == id && provisioning_phase == ProvisioningPhase::Restarting) {
            accepted = true;
        } else if (provisioning_id == id && provisioning_phase == ProvisioningPhase::Connected) {
            accepted = xTaskCreate([](void*) {
                vTaskDelay(pdMS_TO_TICKS(4000));
                esp_restart();
            }, "wifi_restart", 2048, nullptr, 5, nullptr) == pdPASS;
            if (accepted) {
                provisioning_phase = ProvisioningPhase::Restarting;
                ESP_LOGI("WifiConfigurationAp", "Portal confirmed Wi-Fi result, restarting in 4 seconds");
            }
        }
    }
    return SendProvisioningJson(request, accepted ? R"({"success":true})" : R"({"success":false})");
}

void RegisterProvisioningHandlers(httpd_handle_t server, WifiConfigurationAp* portal) {
    const httpd_uri_t submit = {
        .uri = "/submit",
        .method = HTTP_POST,
        .handler = SubmitProvisioning,
        .user_ctx = portal
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &submit));
    const httpd_uri_t status = {
        .uri = "/submit/status",
        .method = HTTP_GET,
        .handler = ReadProvisioningStatus,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &status));
    const httpd_uri_t restart = {
        .uri = "/submit/restart",
        .method = HTTP_POST,
        .handler = RestartAfterProvisioning,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &restart));
    RegisterOneGFirmwareHandlers(server, IsProvisioningActive);
    one_g_hardware::RegisterHandlers(server, IsProvisioningActive);
    if (!one_g_hardware::ActiveConfig().use_modem) {
        one_g_servo::RegisterDollConfigHandlers(server);
    }
#ifdef CONFIG_USE_CUSTOM_WAKE_WORD
    one_g_wake::RegisterWakeWordConfigHandlers(server);
#endif
}

}  // namespace

bool OneGProvisioningFailed() {
    const std::lock_guard<std::mutex> lock(provisioning_mutex);
    return provisioning_phase == ProvisioningPhase::Failed;
}

#include "ap_health.inc"
