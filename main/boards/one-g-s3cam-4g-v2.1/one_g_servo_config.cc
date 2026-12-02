#include "sdkconfig.h"

#ifdef CONFIG_ONE_G_UART1_SERVO

#include "one_g_servo_config.h"

#include <cJSON.h>
#include <esp_log.h>
#include <nvs.h>

#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace one_g_servo {
namespace {

constexpr char kTag[] = "OneGDollConfig";
// Keep the NVS namespace used by firmware already installed on devices.
constexpr char kNamespace[] = "ruio_doll";
constexpr char kConfigKey[] = "config";
constexpr size_t kMaxConfigBytes = 3999;  // NVS strings have a 4000-byte limit including the terminator.
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
using JsonText = std::unique_ptr<char, decltype(&cJSON_free)>;

#ifndef CONFIG_ONE_G_SERVO_CH1_RELEASE_AFTER_MOTION
#define CONFIG_ONE_G_SERVO_CH1_RELEASE_AFTER_MOTION 0
#endif
#ifndef CONFIG_ONE_G_SERVO_CH2_RELEASE_AFTER_MOTION
#define CONFIG_ONE_G_SERVO_CH2_RELEASE_AFTER_MOTION 0
#endif
#ifndef CONFIG_ONE_G_SERVO_CH3_RELEASE_AFTER_MOTION
#define CONFIG_ONE_G_SERVO_CH3_RELEASE_AFTER_MOTION 0
#endif
#ifndef CONFIG_ONE_G_SERVO_CH4_RELEASE_AFTER_MOTION
#define CONFIG_ONE_G_SERVO_CH4_RELEASE_AFTER_MOTION 0
#endif

#define ONE_G_SERVO_CHANNEL(n) { \
    static_cast<Role>(CONFIG_ONE_G_SERVO_CH##n##_ROLE_ID), CONFIG_ONE_G_SERVO_CH##n##_DIRECTION, \
    CONFIG_ONE_G_SERVO_CH##n##_MIN_DEG, CONFIG_ONE_G_SERVO_CH##n##_MAX_DEG, \
    CONFIG_ONE_G_SERVO_CH##n##_LOW_US, CONFIG_ONE_G_SERVO_CH##n##_CENTER_US, \
    CONFIG_ONE_G_SERVO_CH##n##_HIGH_US, CONFIG_ONE_G_SERVO_CH##n##_CUSTOM_NAME, \
    {CONFIG_ONE_G_SERVO_CH##n##_ACTION_AMPLITUDE, CONFIG_ONE_G_SERVO_CH##n##_ACTION_HOLD_MS, \
     CONFIG_ONE_G_SERVO_CH##n##_ACTION_COUNT}, CONFIG_ONE_G_SERVO_CH##n##_RELEASE_AFTER_MOTION }

constexpr DollConfig BuildDefaults() {
    return {{ONE_G_SERVO_CHANNEL(1), ONE_G_SERVO_CHANNEL(2), ONE_G_SERVO_CHANNEL(3), ONE_G_SERVO_CHANNEL(4)}};
}
#undef ONE_G_SERVO_CHANNEL

constexpr bool ValidCalibration(const ServoChannel& channel) {
    return channel.low_us < channel.center_us && channel.center_us < channel.high_us;
}

constexpr bool ValidCustomName(const ServoChannel& channel) {
    if (channel.role != Role::Custom) {
        return true;
    }
    const std::string_view name = channel.custom_name;
    if (name.empty() || name == "hands" || name == "feet" || name == "center") {
        return false;
    }
    for (const char* reserved : kRoleNames) {
        if (name == reserved) {
            return false;
        }
    }
    return true;
}

static_assert([] {
    for (const auto& channel : BuildDefaults()) {
        if (!ValidCalibration(channel) || !ValidCustomName(channel)) {
            return false;
        }
    }
    return true;
}(), "Servo PWM must satisfy low < center < high and custom roles require a non-reserved name");

int ReadInt(const cJSON* object, const char* key, int minimum, int maximum) {
    const auto* item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(item) || item->valuedouble != item->valueint ||
        item->valueint < minimum || item->valueint > maximum) {
        throw std::invalid_argument(std::string("Invalid ") + key);
    }
    return item->valueint;
}

bool HasConfigDepth(std::string_view text) {
    int depth = 0;
    bool quoted = false;
    bool escaped = false;
    for (char ch : text) {
        if (quoted) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                quoted = false;
            }
        } else if (ch == '"') {
            quoted = true;
        } else if (ch == '{' || ch == '[') {
            if (++depth > 3) {
                return false;
            }
        } else if (ch == '}' || ch == ']') {
            if (--depth < 0) {
                return false;
            }
        }
    }
    return depth == 0 && !quoted;
}

ServoAction ReadAction(const cJSON* entry) {
    return {ReadInt(entry, "amplitude_deg", 1, kMaxAngle),
            ReadInt(entry, "hold_ms", 150, 1500),
            ReadInt(entry, "count", 1, 10)};
}

DollConfig ParseConfig(const std::string& text, bool allow_legacy = false) {
    // The schema is an object containing an array of objects. Bound the JSON parser's stack use.
    if (text.find('\0') != std::string::npos || !HasConfigDepth(text)) {
        throw std::invalid_argument("Invalid servo configuration JSON");
    }
    const Json root(cJSON_ParseWithLengthOpts(text.c_str(), text.size() + 1, nullptr, true), cJSON_Delete);
    if (!cJSON_IsObject(root.get())) {
        throw std::invalid_argument("Invalid servo configuration JSON");
    }
    const auto* channels = cJSON_GetObjectItemCaseSensitive(root.get(), "channels");
    if (!cJSON_IsArray(channels) || cJSON_GetArraySize(channels) != kChannels) {
        throw std::invalid_argument("Expected four servo channels");
    }

    // Old saved configurations applied the same action to all channels.
    const bool legacy = allow_legacy && cJSON_HasObjectItem(root.get(), "amplitude_deg") &&
                        !cJSON_HasObjectItem(cJSON_GetArrayItem(channels, 0), "amplitude_deg");
    const ServoAction previous_action = legacy ? ReadAction(root.get()) : ServoAction{};
    const auto defaults = BuildDefaults();
    DollConfig config{};
    for (size_t i = 0; i < kChannels; ++i) {
        const auto* entry = cJSON_GetArrayItem(channels, i);
        const auto* reversed = cJSON_GetObjectItemCaseSensitive(entry, "reversed");
        const auto* release = cJSON_GetObjectItemCaseSensitive(entry, "release_after_motion");
        const char* name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "custom_name"));
        if (!cJSON_IsBool(reversed) || !name) {
            throw std::invalid_argument("Invalid servo direction or custom name");
        }
        if (release && !cJSON_IsBool(release)) {
            throw std::invalid_argument("Invalid servo release_after_motion");
        }
        auto& channel = config[i];
        channel = {
            static_cast<Role>(ReadInt(entry, "role", 0, static_cast<int>(Role::Custom))),
            cJSON_IsTrue(reversed) ? -1 : 1,
            ReadInt(entry, "min_deg", -kMaxAngle, 0),
            ReadInt(entry, "max_deg", 0, kMaxAngle),
            ReadInt(entry, "low_us", kMinPulseUs, 1499),
            ReadInt(entry, "center_us", kMinPulseUs + 1, kMaxPulseUs - 1),
            ReadInt(entry, "high_us", 1501, kMaxPulseUs),
            name,
            legacy ? previous_action : ReadAction(entry),
            release ? cJSON_IsTrue(release) != 0 : defaults[i].release_after_motion,
        };
        const std::string label = kServoPins[i];
        if (!ValidCalibration(channel)) {
            throw std::invalid_argument(label + ": expected low PWM < center PWM < high PWM");
        }
        if (!ValidCustomName(channel)) {
            throw std::invalid_argument(label + ": custom name is empty or reserved");
        }
    }
    return config;
}

DollConfig LoadConfig() {
    nvs_handle_t nvs;
    if (nvs_open(kNamespace, NVS_READONLY, &nvs) != ESP_OK) {
        return BuildDefaults();
    }
    std::string text;
    size_t size = 0;
    esp_err_t result = nvs_get_str(nvs, kConfigKey, nullptr, &size);
    if (result == ESP_OK && size > 0 && size <= kMaxConfigBytes + 1) {
        text.resize(size);
        result = nvs_get_str(nvs, kConfigKey, text.data(), &size);
        if (result == ESP_OK) {
            text.resize(size - 1);
        }
    }
    nvs_close(nvs);
    if (result == ESP_OK) {
        try {
            return ParseConfig(text, true);
        } catch (const std::invalid_argument& e) {
            ESP_LOGW(kTag, "Invalid stored doll configuration: %s", e.what());
        }
    }
    return BuildDefaults();
}

struct ConfigState {
    std::mutex mutex;
    DollConfig config = LoadConfig();
    bool reset_pending = false;
};

ConfigState& State() {
    static ConfigState state;
    return state;
}

esp_err_t SaveConfigLocked(ConfigState& state, DollConfig config, const char* text) {
    if (state.reset_pending) {
        return ESP_ERR_INVALID_STATE;
    }
    if (std::strlen(text) > kMaxConfigBytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    nvs_handle_t nvs;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &nvs);
    if (result == ESP_OK) {
        result = nvs_set_str(nvs, kConfigKey, text);
        if (result == ESP_OK) {
            result = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    if (result == ESP_OK) {
        state.config = std::move(config);
    }
    return result;
}

JsonText SerializeConfig(const DollConfig& config, bool include_channel_labels) {
    const Json root(cJSON_CreateObject(), cJSON_Delete);
    auto* channels = cJSON_AddArrayToObject(root.get(), "channels");
    if (!channels) {
        return {nullptr, cJSON_free};
    }
    for (size_t i = 0; i < kChannels; ++i) {
        const auto& channel = config[i];
        auto* entry = cJSON_CreateObject();
        if (!cJSON_AddItemToArray(channels, entry)) {
            cJSON_Delete(entry);
            return {nullptr, cJSON_free};
        }
        if (include_channel_labels && (!cJSON_AddNumberToObject(entry, "channel", i + 1) ||
            !cJSON_AddStringToObject(entry, "pin", kServoPins[i]) ||
            !cJSON_AddStringToObject(entry, "connector", kServoConnectors[i]))) {
            return {nullptr, cJSON_free};
        }
        if (!cJSON_AddNumberToObject(entry, "role", static_cast<int>(channel.role)) ||
            !cJSON_AddBoolToObject(entry, "reversed", channel.direction < 0) ||
            !cJSON_AddNumberToObject(entry, "min_deg", channel.min_deg) ||
            !cJSON_AddNumberToObject(entry, "max_deg", channel.max_deg) ||
            !cJSON_AddNumberToObject(entry, "low_us", channel.low_us) ||
            !cJSON_AddNumberToObject(entry, "center_us", channel.center_us) ||
            !cJSON_AddNumberToObject(entry, "high_us", channel.high_us) ||
            !cJSON_AddNumberToObject(entry, "amplitude_deg", channel.action.amplitude_deg) ||
            !cJSON_AddNumberToObject(entry, "hold_ms", channel.action.hold_ms) ||
            !cJSON_AddNumberToObject(entry, "count", channel.action.count) ||
            !cJSON_AddBoolToObject(entry, "release_after_motion", channel.release_after_motion) ||
            !cJSON_AddStringToObject(entry, "custom_name", channel.custom_name.c_str())) {
            return {nullptr, cJSON_free};
        }
    }
    return {cJSON_PrintUnformatted(root.get()), cJSON_free};
}

esp_err_t SendJson(httpd_req_t* request, const char* text) {
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, text);
}

esp_err_t ReadConfig(httpd_req_t* request) {
    const auto text = SerializeConfig(GetDollConfig(), true);
    return text ? SendJson(request, text.get()) : httpd_resp_send_500(request);
}

esp_err_t WriteConfig(httpd_req_t* request) {
    char content_type[32];
    if (httpd_req_get_hdr_value_str(request, "Content-Type", content_type, sizeof(content_type)) != ESP_OK ||
        std::string_view(content_type) != "application/json" ||
        request->content_len == 0 || request->content_len > kMaxConfigBytes) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected a JSON configuration");
    }
    std::string text(request->content_len, '\0');
    size_t received = 0;
    while (received < text.size()) {
        const int size = httpd_req_recv(request, text.data() + received, text.size() - received);
        if (size <= 0) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Incomplete servo configuration");
        }
        received += size;
    }
    try {
        auto config = ParseConfig(text);
        auto& state = State();
        esp_err_t result;
        {
            const std::lock_guard<std::mutex> lock(state.mutex);
            result = SaveConfigLocked(state, std::move(config), text.c_str());
        }
        if (result != ESP_OK) {
            ESP_LOGE(kTag, "Failed to save doll configuration: %s", esp_err_to_name(result));
            return httpd_resp_send_500(request);
        }
    } catch (const std::invalid_argument& e) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, e.what());
    }
    return SendJson(request, "{\"success\":true}");
}

}  // namespace

DollConfig GetDollConfig() {
    auto& state = State();
    const std::lock_guard<std::mutex> lock(state.mutex);
    return state.config;
}

esp_err_t SetReleaseAfterMotion(int channel, bool release) {
    if (channel < 0 || channel > static_cast<int>(kChannels)) {
        return ESP_ERR_INVALID_ARG;
    }

    auto& state = State();
    const std::lock_guard<std::mutex> lock(state.mutex);
    if (state.reset_pending) {
        return ESP_ERR_INVALID_STATE;
    }
    auto config = state.config;
    bool changed = false;
    for (size_t i = 0; i < kChannels; ++i) {
        if ((channel == 0 || channel == static_cast<int>(i + 1)) && config[i].release_after_motion != release) {
            config[i].release_after_motion = release;
            changed = true;
        }
    }
    if (!changed) {
        return ESP_OK;
    }
    const auto text = SerializeConfig(config, false);
    return text ? SaveConfigLocked(state, std::move(config), text.get()) : ESP_ERR_NO_MEM;
}

esp_err_t ResetDollConfig() {
    auto& state = State();
    const std::lock_guard<std::mutex> lock(state.mutex);
    nvs_handle_t nvs;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &nvs);
    if (result == ESP_OK) {
        result = nvs_erase_key(nvs, kConfigKey);
        if (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND) {
            result = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    if (result == ESP_OK) {
        state.config = BuildDefaults();
        state.reset_pending = true;
    }
    return result;
}

void RegisterDollConfigHandlers(httpd_handle_t server) {
    const httpd_uri_t get = {
        .uri = "/doll/config",
        .method = HTTP_GET,
        .handler = ReadConfig,
    };
    const httpd_uri_t post = {
        .uri = "/doll/config",
        .method = HTTP_POST,
        .handler = WriteConfig,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &get));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &post));
}

}  // namespace one_g_servo

#endif
