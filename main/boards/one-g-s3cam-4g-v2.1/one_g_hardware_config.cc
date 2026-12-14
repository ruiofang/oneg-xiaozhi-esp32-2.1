#include "one_g_hardware_config.h"

#include "assets.h"
#include "one_g_firmware_portal.h"
#include "sdkconfig.h"

#include <cJSON.h>
#include <nvs.h>

#include <cstdio>
#include <memory>

namespace one_g_hardware {
namespace {

constexpr char kNamespace[] = "network";
constexpr char kKey[] = "one_g_hardware";
constexpr char kRotationKey[] = "one_g_lcd_rot";
constexpr auto kMaxRotation = static_cast<uint8_t>(LcdRotation::Degrees270);
bool (*is_provisioning_active)() = nullptr;

Config LoadConfig() {
    const auto defaults = BuildDefaults();
    nvs_handle_t nvs;
    if (nvs_open(kNamespace, NVS_READONLY, &nvs) != ESP_OK) {
        return defaults;
    }
    uint8_t value = 0xff;
    nvs_get_u8(nvs, kKey, &value);
    uint8_t rotation = 0;
    const auto rotation_result = nvs_get_u8(nvs, kRotationKey, &rotation);
    nvs_close(nvs);
    auto config = Decode(value, defaults);
    if (rotation_result == ESP_OK && rotation <= kMaxRotation) {
        config.rotation = static_cast<LcdRotation>(rotation);
    }
    return config;
}

esp_err_t SaveConfig(Config config) {
    nvs_handle_t nvs;
    auto result = nvs_open(kNamespace, NVS_READWRITE, &nvs);
    if (result != ESP_OK) {
        return result;
    }
    // Let users retry the modem after a previous fallback to Wi-Fi.
    if (config.use_modem) {
        result = nvs_set_i32(nvs, "type", 1);
    }
    if (result == ESP_OK) {
        result = nvs_set_u8(nvs, kKey, Encode(config));
    }
    if (result == ESP_OK) {
        result = nvs_set_u8(nvs, kRotationKey, static_cast<uint8_t>(config.rotation));
    }
    if (result == ESP_OK) {
        result = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return result;
}

#ifdef CONFIG_ONE_G_EYE_CAT_GIF
bool DefaultAssetLayout() {
    void* data = nullptr;
    size_t size = 0;
    if (Assets::GetInstance().GetAssetData("cat_eye_layout.txt", data, size) && size == 1) {
        const char marker = *static_cast<const char*>(data);
        if (marker == '0' || marker == '1') {
            return marker == '1';
        }
    }
    return BuildDefaults().dual_screen;
}

bool LayoutAvailable(bool dual_screen) {
    void* data = nullptr;
    size_t size = 0;
    const char* neutral = dual_screen == DefaultAssetLayout() ? "cat_eye_neutral.gif" : "alt_cat_eye_neutral.gif";
    return Assets::GetInstance().GetAssetData(neutral, data, size) && size > 0;
}
#endif

esp_err_t GetConfig(httpd_req_t* request) {
    auto config = LoadConfig();
    bool can_change_layout = true;
#ifdef CONFIG_ONE_G_EYE_CAT_GIF
    can_change_layout = LayoutAvailable(false) && LayoutAvailable(true);
    if (!LayoutAvailable(config.dual_screen) && LayoutAvailable(!config.dual_screen)) {
        config.dual_screen = !config.dual_screen;
    }
#endif
    char json[192];
    std::snprintf(json, sizeof(json),
        R"({"panel":%u,"rotation":%u,"dual_screen":%s,"modem":%s,"layout_available":%s,"doll_available":%s})",
        static_cast<unsigned>(config.panel), static_cast<unsigned>(config.rotation),
        config.dual_screen ? "true" : "false",
        config.use_modem ? "true" : "false", can_change_layout ? "true" : "false",
        ActiveConfig().use_modem ? "false" : "true");
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, json);
}

esp_err_t SetConfig(httpd_req_t* request) {
    if ((is_provisioning_active && is_provisioning_active()) || IsOneGFirmwareUploadActive()) {
        httpd_resp_set_status(request, "409 Conflict");
        return httpd_resp_sendstr(request, "设备正在配网或升级，请稍后再试");
    }
    char body[160]{};
    const size_t length = request->content_len;
    if (length == 0 || length >= sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid hardware configuration size");
    }
    size_t received = 0;
    while (received < length) {
        const int count = httpd_req_recv(request, body + received, length - received);
        if (count <= 0) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Incomplete hardware configuration");
        }
        received += count;
    }
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(
        cJSON_ParseWithLengthOpts(body, length + 1, nullptr, true), cJSON_Delete);
    if (!cJSON_IsObject(json.get())) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid hardware configuration");
    }
    const auto* panel = cJSON_GetObjectItemCaseSensitive(json.get(), "panel");
    const auto* rotation = cJSON_GetObjectItemCaseSensitive(json.get(), "rotation");
    const auto* dual = cJSON_GetObjectItemCaseSensitive(json.get(), "dual_screen");
    const auto* modem = cJSON_GetObjectItemCaseSensitive(json.get(), "modem");
    if (!cJSON_IsNumber(panel) || panel->valueint < 0 || panel->valueint > 3 ||
        panel->valuedouble != panel->valueint || !cJSON_IsBool(dual) || !cJSON_IsBool(modem)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid panel or UART option");
    }
    if (rotation && (!cJSON_IsNumber(rotation) || rotation->valueint < 0 ||
        rotation->valueint > kMaxRotation || rotation->valuedouble != rotation->valueint)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid LCD rotation");
    }
    const auto previous = LoadConfig();
    const Config config{static_cast<Panel>(panel->valueint), cJSON_IsTrue(dual) != 0, cJSON_IsTrue(modem) != 0,
        rotation ? static_cast<LcdRotation>(rotation->valueint) : previous.rotation};
#ifdef CONFIG_ONE_G_EYE_CAT_GIF
    if (config.dual_screen != previous.dual_screen && !LayoutAvailable(config.dual_screen)) {
        httpd_resp_set_status(request, "409 Conflict");
        return httpd_resp_sendstr(request, "当前资源包缺少所选屏幕布局");
    }
#endif
    if (SaveConfig(config) != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Unable to save hardware configuration");
    }
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, R"({"success":true})");
}

}  // namespace

Config BuildDefaults() {
#if defined(CONFIG_DISPLAY_USE_GC9D01)
    constexpr auto panel = Panel::Gc9d01;
#elif defined(CONFIG_DISPLAY_USE_GC9A01)
    constexpr auto panel = Panel::Gc9a01;
#elif defined(CONFIG_DISPLAY_USE_ST7789_240X320)
    constexpr auto panel = Panel::St7789Rectangular;
#else
    constexpr auto panel = Panel::St7789Square;
#endif
    return {panel,
#ifdef CONFIG_ONE_G_SINGLE_EYE
        true,
#else
        false,
#endif
#ifdef CONFIG_ONE_G_UART1_4G
        true
#else
        false
#endif
    };
}

const Config& ActiveConfig() {
    static const Config config = LoadConfig();
    return config;
}

esp_err_t ResetConfig() {
    nvs_handle_t nvs;
    auto result = nvs_open(kNamespace, NVS_READWRITE, &nvs);
    if (result != ESP_OK) {
        return result;
    }
    const char* const keys[] = {kKey, kRotationKey, "type"};
    for (const auto* key : keys) {
        result = nvs_erase_key(nvs, key);
        if (result != ESP_OK && result != ESP_ERR_NVS_NOT_FOUND) {
            nvs_close(nvs);
            return result;
        }
    }
    result = nvs_commit(nvs);
    nvs_close(nvs);
    return result;
}

const char* CatEyeAssetPrefix(bool dual_screen) {
#ifdef CONFIG_ONE_G_EYE_CAT_GIF
    if (dual_screen != DefaultAssetLayout() && LayoutAvailable(dual_screen)) {
        return "alt_cat_eye_";
    }
#endif
    return "cat_eye_";
}

void RegisterHandlers(httpd_handle_t server, bool (*is_provisioning)()) {
    is_provisioning_active = is_provisioning;
    const httpd_uri_t get = {.uri = "/hardware/config", .method = HTTP_GET, .handler = GetConfig};
    const httpd_uri_t set = {.uri = "/hardware/config", .method = HTTP_POST, .handler = SetConfig};
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &get));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &set));
}

}  // namespace one_g_hardware
