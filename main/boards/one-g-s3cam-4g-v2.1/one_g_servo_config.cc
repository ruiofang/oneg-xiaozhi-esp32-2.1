#include "sdkconfig.h"

#include "one_g_servo_config.h"

#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_random.h>
#include <nvs.h>

#include <atomic>
#include <cstdio>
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
    return {{{ONE_G_SERVO_CHANNEL(1), ONE_G_SERVO_CHANNEL(2), ONE_G_SERVO_CHANNEL(3), ONE_G_SERVO_CHANNEL(4)}}};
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
    for (const auto& channel : BuildDefaults().channels) {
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

bool HasConfigDepth(std::string_view text, int limit = 3) {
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
            if (++depth > limit) {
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

RgbConfig ReadLight(const cJSON* entry) {
    RgbConfig light{ReadInt(entry, "r", 0, 255), ReadInt(entry, "g", 0, 255),
            ReadInt(entry, "b", 0, 255), ReadInt(entry, "brightness", 0, 100),
            ReadInt(entry, "led_count", 1, kMaxLeds),
            cJSON_HasObjectItem(entry, "effect") ? ReadInt(entry, "effect", 0, kMaxLightEffect) : 0};
    auto timing = [&](const char* first, const char* second, LightTiming fallback) {
        if (!cJSON_HasObjectItem(entry, first) && !cJSON_HasObjectItem(entry, second)) return fallback;
        LightTiming value{ReadInt(entry, first, kMinLightStageMs, kMaxLightStageMs),
                          ReadInt(entry, second, kMinLightStageMs, kMaxLightStageMs)};
        if (!value.Valid()) throw std::invalid_argument("灯效一轮时间至少 500 ms");
        return value;
    };
    // A saved car3/io1 breath takes exactly 96 frames at 25 fps.
    light.breathe = timing("rise_ms", "fall_ms", light.effect == 2 ? LightTiming{1920,1920} : light.breathe);
    light.blink = timing("on_ms", "off_ms", light.blink);
    return light;
}

InputRule ReadRule(const cJSON* entry) {
    InputRule rule;
    rule.action = static_cast<InputAction>(ReadInt(entry, "io_action", 0, int(InputAction::Wake)));
    if (rule.action == InputAction::Servo) {
        rule.target = ReadInt(entry, "io_target", 1, kChannels);
        rule.active_deg = ReadInt(entry, "active_deg", -kMaxAngle, kMaxAngle);
        rule.rest_deg = ReadInt(entry, "rest_deg", -kMaxAngle, kMaxAngle);
    }
    if (cJSON_HasObjectItem(entry, "vib_target"))
        rule.vib_target = ReadInt(entry, "vib_target", 0, kChannels);
    return rule;
}

// NVS must fit the replacement string in one page while the old value is
// still live. Store the common fields of each channel once as an ordered
// tuple. Keep optional input and vibration fields named. Never reorder v1.
constexpr const char* kChannelFieldsV1[] = {
    "mode", "wheel", "spin_reversed", "stop_us", "span_us",
    "led_count", "r", "g", "b", "brightness", "effect", "rise_ms", "fall_ms", "on_ms", "off_ms",
    "role", "reversed", "min_deg", "max_deg", "low_us", "center_us", "high_us",
    "amplitude_deg", "hold_ms", "count", "release_after_motion", "custom_name",
};

bool PackChannel(cJSON* entry) {
    auto* values = cJSON_AddArrayToObject(entry, "v1");
    if (!values) return false;
    for (const auto* key : kChannelFieldsV1) {
        auto* item = cJSON_DetachItemFromObjectCaseSensitive(entry, key);
        if (!cJSON_AddItemToArray(values, item)) {
            cJSON_Delete(item);
            return false;
        }
    }
    return true;
}

void UnpackChannel(cJSON* entry) {
    auto* values = cJSON_GetObjectItemCaseSensitive(entry, "v1");
    if (!values) return;  // Original named JSON record.
    if (!cJSON_IsArray(values) || cJSON_GetArraySize(values) != std::size(kChannelFieldsV1)) {
        throw std::invalid_argument("Invalid stored channel length");
    }
    for (const auto* key : kChannelFieldsV1) {
        if (cJSON_HasObjectItem(entry, key)) throw std::invalid_argument("Duplicate stored field");
        auto* item = cJSON_DetachItemFromArray(values, 0);
        if (!cJSON_AddItemToObjectCS(entry, key, item)) {
            cJSON_Delete(item);
            throw std::invalid_argument("Invalid stored channel");
        }
    }
}

DollConfig ParseConfig(const std::string& text, bool from_storage = false, RemoteConfig remote = {}) {
    // Only NVS records may contain the extra channel tuple. Keep HTTP depth bounded at three.
    if (text.find('\0') != std::string::npos || !HasConfigDepth(text, from_storage ? 4 : 3)) {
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
    if (from_storage) {
        // A record saved with control disabled must not restore the factory PIN.
        if (cJSON_HasObjectItem(cJSON_GetArrayItem(channels, 0), "v1")) remote.pin = 0;
        for (size_t i = 0; i < kChannels; ++i) UnpackChannel(cJSON_GetArrayItem(channels, i));
    }

    // Old saved configurations applied the same action to all channels.
    const bool legacy = from_storage && cJSON_HasObjectItem(root.get(), "amplitude_deg") &&
                        !cJSON_HasObjectItem(cJSON_GetArrayItem(channels, 0), "amplitude_deg");
    const ServoAction previous_action = legacy ? ReadAction(root.get()) : ServoAction{};
    const auto defaults = BuildDefaults();
    DollConfig config{};
    if (const auto* transport = cJSON_GetObjectItemCaseSensitive(root.get(), "remote_mode")) {
        const char* mode = cJSON_GetStringValue(transport);
        if (!mode || (std::strcmp(mode, "web") && std::strcmp(mode, "ble"))) {
            throw std::invalid_argument("Invalid remote_mode");
        }
        remote.bluetooth = !std::strcmp(mode, "ble");
#ifndef CONFIG_BT_NIMBLE_ENABLED
        if (remote.bluetooth && !from_storage) throw std::invalid_argument("此版本未编译 BLE 支持");
#endif
        if (cJSON_GetObjectItemCaseSensitive(root.get(), "control_pin")) {
            remote.pin = ReadInt(root.get(), "control_pin", 100000, 999999);
        }
        if (remote.bluetooth && !remote.pin) throw std::invalid_argument("请先设置六位控制码");
    }
    config.remote = remote;
    // No foil object in earlier releases: leave GPIO1 on the volume button.
    if (const auto* foil = cJSON_GetObjectItemCaseSensitive(root.get(), "foil")) {
        config.foil.enabled = true;
        config.foil.threshold = ReadInt(foil, "threshold", 2, 200);
        config.foil.input = ReadRule(foil);
    }
    if (const auto* car = cJSON_GetObjectItemCaseSensitive(root.get(), "car_mode")) {
        if (!cJSON_IsBool(car)) throw std::invalid_argument("Invalid car_mode");
        config.car_mode = cJSON_IsTrue(car);
        config.car_speed = ReadInt(root.get(), "car_speed", 1, 100);
    }
    int left = 0;
    int right = 0;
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
        auto& channel = config.channels[i];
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
            release ? cJSON_IsTrue(release) != 0 : defaults.channels[i].release_after_motion,
        };
        const std::string label = kServoPins[i];
        // Previously stored entries have neither mode nor RGB fields.
        if (cJSON_GetObjectItemCaseSensitive(entry, "mode")) {
            channel.mode = static_cast<PortMode>(ReadInt(entry, "mode", 0, int(PortMode::Vibration)));
            if (channel.mode == PortMode::Vibration) {
                channel.vib_ms = ReadInt(entry, "vib_ms", 40, 3000);
                if (channel.vib_ms % 20) throw std::invalid_argument("震动时间须为 20 ms 的整数倍");
            }
            channel.light = ReadLight(entry);
            // Old images serialized the unused 0% solid placeholder on every
            // servo and input. Never migrate an actual strip, even if dark.
            const auto& l = channel.light;
            if (from_storage && channel.mode != PortMode::Rgb &&
                !cJSON_HasObjectItem(entry, "rise_ms") && !cJSON_HasObjectItem(entry, "on_ms") &&
                !l.brightness && !l.effect && l.r == 255 && l.g == 128 && !l.b && l.led_count == kMaxLeds)
                channel.light = RgbConfig{};
        }
        if (channel.mode == PortMode::Spin || cJSON_HasObjectItem(entry, "wheel")) {
            const auto* reverse = cJSON_GetObjectItemCaseSensitive(entry, "spin_reversed");
            if (!cJSON_IsBool(reverse)) throw std::invalid_argument("Invalid spin_reversed");
            channel.spin = {
                static_cast<Wheel>(ReadInt(entry, "wheel", 0, 2)), cJSON_IsTrue(reverse) != 0,
                ReadInt(entry, "stop_us", 1300, 1700), ReadInt(entry, "span_us", 50, 500)
            };
            if (channel.mode == PortMode::Spin) {
                left += channel.spin.wheel == Wheel::Left;
                right += channel.spin.wheel == Wheel::Right;
            }
        }
        if (channel.mode == PortMode::Input && cJSON_HasObjectItem(entry, "io_action")) {
            channel.input = ReadRule(entry);
            channel.input.follow = ReadInt(entry, "io_type", 0, 1);
            channel.input.high = ReadInt(entry, "active_level", 0, 1);
        }
        if (!ValidCalibration(channel)) {
            throw std::invalid_argument(label + ": expected low PWM < center PWM < high PWM");
        }
        if (!ValidCustomName(channel)) {
            throw std::invalid_argument(label + ": custom name is empty or reserved");
        }
    }
    int assigned = 0;
    auto validate = [&](const InputRule& rule) {
        if (rule.vib_target && config.channels[rule.vib_target - 1].mode != PortMode::Vibration)
            throw std::invalid_argument("震动联动请选择已设为震动模块的通道");
        if (rule.action != InputAction::Servo) return;
        const auto& servo = config.channels[rule.target - 1];
        if (servo.mode != PortMode::Servo || (assigned & (1 << rule.target)))
            throw std::invalid_argument("每路联动需选择独立的普通定位舵机");
        assigned |= 1 << rule.target;
        if (rule.active_deg < servo.min_deg || rule.active_deg > servo.max_deg ||
            rule.rest_deg < servo.min_deg || rule.rest_deg > servo.max_deg)
            throw std::invalid_argument("联动角度超出目标舵机的限位");
    };
    for (const auto& channel : config.channels) validate(channel.input);
    validate(config.foil.input);
    if (config.car_mode && (left == 0 || left != right)) {
        throw std::invalid_argument("小车模式需要一左一右或两左两右的 360° 舵机");
    }
    return config;
}

DollConfig LoadConfig() {
    // Missing settings are a first boot. A damaged record must never replace
    // a user's private PIN with the public factory PIN.
    auto unavailable = BuildDefaults();
    unavailable.remote.pin = 0;
    nvs_handle_t nvs;
    auto opened = nvs_open(kNamespace, NVS_READONLY, &nvs);
    if (opened != ESP_OK) {
        return opened == ESP_ERR_NVS_NOT_FOUND ? BuildDefaults() : unavailable;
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
    return result == ESP_ERR_NVS_NOT_FOUND ? BuildDefaults() : unavailable;
}

struct ConfigState {
    std::mutex mutex;
    DollConfig config = LoadConfig();
    std::atomic<int> active_speed{config.car_mode ? config.car_speed : 0};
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
        state.active_speed = state.config.car_mode ? state.config.car_speed : 0;
    }
    return result;
}

bool WriteRule(cJSON* entry, const InputRule& rule) {
    return cJSON_AddNumberToObject(entry, "io_action", int(rule.action)) &&
           cJSON_AddNumberToObject(entry, "io_target", rule.target) &&
           cJSON_AddNumberToObject(entry, "active_deg", rule.active_deg) &&
           cJSON_AddNumberToObject(entry, "rest_deg", rule.rest_deg) &&
           cJSON_AddNumberToObject(entry, "vib_target", rule.vib_target);
}

JsonText SerializeConfig(const DollConfig& config, bool include_channel_labels) {
    const Json root(cJSON_CreateObject(), cJSON_Delete);
    auto* channels = cJSON_AddArrayToObject(root.get(), "channels");
    if (!channels || !cJSON_AddBoolToObject(root.get(), "car_mode", config.car_mode) ||
        !cJSON_AddNumberToObject(root.get(), "car_speed", config.car_speed) ||
        !cJSON_AddStringToObject(root.get(), "remote_mode", config.remote.bluetooth ? "ble" : "web")) {
        return {nullptr, cJSON_free};
    }
    if (config.foil.enabled) {
        auto* foil = cJSON_AddObjectToObject(root.get(), "foil");
        if (!foil || !cJSON_AddNumberToObject(foil, "threshold", config.foil.threshold) ||
            !WriteRule(foil, config.foil.input)) return {nullptr, cJSON_free};
    }
    // Never include the control code in a portal or LAN response.
    if (include_channel_labels) {
        cJSON_AddBoolToObject(root.get(), "pin_set", config.remote.pin != 0);
        cJSON_AddBoolToObject(root.get(), "default_pin", config.remote.pin == kDefaultPin);
#ifdef CONFIG_BT_NIMBLE_ENABLED
        cJSON_AddBoolToObject(root.get(), "ble_available", true);
#else
        cJSON_AddBoolToObject(root.get(), "ble_available", false);
#endif
    } else if (config.remote.pin && !cJSON_AddNumberToObject(root.get(), "control_pin", config.remote.pin)) {
        return {nullptr, cJSON_free};
    }
    for (size_t i = 0; i < kChannels; ++i) {
        const auto& channel = config.channels[i];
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
        const auto& rule = channel.input;
        if (channel.mode == PortMode::Input &&
            (!cJSON_AddNumberToObject(entry, "io_type", rule.follow) ||
             !cJSON_AddNumberToObject(entry, "active_level", rule.high) ||
             !WriteRule(entry, rule))) return {nullptr, cJSON_free};
        if (channel.mode == PortMode::Vibration &&
            !cJSON_AddNumberToObject(entry, "vib_ms", channel.vib_ms)) return {nullptr, cJSON_free};
        if (!cJSON_AddNumberToObject(entry, "mode", static_cast<int>(channel.mode)) ||
            !cJSON_AddNumberToObject(entry, "wheel", static_cast<int>(channel.spin.wheel)) ||
            !cJSON_AddBoolToObject(entry, "spin_reversed", channel.spin.reversed) ||
            !cJSON_AddNumberToObject(entry, "stop_us", channel.spin.stop_us) ||
            !cJSON_AddNumberToObject(entry, "span_us", channel.spin.span_us) ||
            !cJSON_AddNumberToObject(entry, "led_count", channel.light.led_count) ||
            !cJSON_AddNumberToObject(entry, "r", channel.light.r) ||
            !cJSON_AddNumberToObject(entry, "g", channel.light.g) ||
            !cJSON_AddNumberToObject(entry, "b", channel.light.b) ||
            !cJSON_AddNumberToObject(entry, "brightness", channel.light.brightness) ||
            !cJSON_AddNumberToObject(entry, "effect", channel.light.effect) ||
            !cJSON_AddNumberToObject(entry, "rise_ms", channel.light.breathe.on_ms) ||
            !cJSON_AddNumberToObject(entry, "fall_ms", channel.light.breathe.off_ms) ||
            !cJSON_AddNumberToObject(entry, "on_ms", channel.light.blink.on_ms) ||
            !cJSON_AddNumberToObject(entry, "off_ms", channel.light.blink.off_ms) ||
            !cJSON_AddNumberToObject(entry, "role", static_cast<int>(channel.role)) ||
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
            !cJSON_AddStringToObject(entry, "custom_name", channel.custom_name.c_str()) ||
            (!include_channel_labels && !PackChannel(entry))) {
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

// Serialized by the captive portal's HTTP task. A fresh press must arm first.
// A stopped or expired drive cannot be restarted by a delayed repeat packet.
int drive_token = 0;
int64_t drive_until_us = 0;

Json WebDrive(const cJSON* root) {
    const char* name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "action"));
    if (!name) throw std::invalid_argument("缺少行驶指令");
    const std::string_view action(name);
    if (action == "stop") {
        drive_token = 0;
        return {ControlDrive("stop", 0, 0), cJSON_Delete};
    }
    const int64_t now = esp_timer_get_time();
    if (action == "speed") {
        // A settings update cannot arm the car or extend a driving lease.
        if (drive_token && now < drive_until_us) throw std::invalid_argument("请先停车再保存速度");
        const int speed = ReadInt(root, "speed", 1, 100);
        const auto result = SetCarSpeed(speed);
        if (result == ESP_ERR_INVALID_STATE) throw std::invalid_argument("请先启用小车模式");
        if (result != ESP_OK) throw std::runtime_error("保存车速失败");
        Json reply(cJSON_CreateObject(), cJSON_Delete);
        cJSON_AddBoolToObject(reply.get(), "ok", true);
        cJSON_AddNumberToObject(reply.get(), "speed", speed);
        return reply;
    }
    if (action == "arm") {
        drive_token = static_cast<int>(esp_random() % 2147483647u) + 1;
        drive_until_us = now + kWebDriveMs * 1000;
        Json reply(cJSON_CreateObject(), cJSON_Delete);
        cJSON_AddBoolToObject(reply.get(), "ok", true);
        cJSON_AddNumberToObject(reply.get(), "token", drive_token);
        return reply;
    }
    if (!drive_token || now >= drive_until_us || ReadInt(root, "token", 1, 2147483647) != drive_token) {
        throw std::invalid_argument("行驶请求已过期，请松开后重新按住");
    }
    const int channel = action == "spin" ? ReadInt(root, "channel", 1, kChannels) : 0;
    const int speed = ReadInt(root, "speed", channel ? -100 : 1, 100);
    drive_until_us = 0;
    Json reply(ControlDrive(action, speed, kWebDriveMs, channel), cJSON_Delete);
    drive_until_us = now + kWebDriveMs * 1000;
    return reply;
}

enum class PostKind { Config, Port, Drive };

esp_err_t SaveError(httpd_req_t* request, esp_err_t result) {
    const char* reason = "主控写入配置失败";
    if (result == ESP_ERR_NVS_NOT_ENOUGH_SPACE || result == ESP_ERR_NVS_NO_FREE_PAGES) {
        reason = "主控配置区可用空间不足";
    } else if (result == ESP_ERR_INVALID_SIZE || result == ESP_ERR_NVS_VALUE_TOO_LONG) {
        reason = "配置过长，请缩短自定义名称";
    } else if (result == ESP_ERR_NO_MEM) {
        reason = "主控内存不足，请重启后重试";
    } else if (result == ESP_ERR_INVALID_STATE) {
        reason = "主控正在重置设置，请重启后重试";
    }
    char message[160];
    std::snprintf(message, sizeof(message), "%s（0x%x）", reason, unsigned(result));
    ESP_LOGE(kTag, "Failed to save doll configuration: %s (%#x)", esp_err_to_name(result), unsigned(result));
    return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, message);
}

esp_err_t HandlePost(httpd_req_t* request, PostKind kind) {
    const bool live = kind != PostKind::Config;
    char content_type[32];
    if (httpd_req_get_hdr_value_str(request, "Content-Type", content_type, sizeof(content_type)) != ESP_OK ||
        std::string_view(content_type) != "application/json" ||
        request->content_len == 0 || request->content_len > (live ? 192 : kMaxConfigBytes)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected a JSON configuration");
    }
    try {
        std::string text(request->content_len, '\0');
        size_t received = 0;
        while (received < text.size()) {
            const int size = httpd_req_recv(request, text.data() + received, text.size() - received);
            if (size <= 0) {
                return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Incomplete servo configuration");
            }
            received += size;
        }
        if (live) {
            if (text.find('\0') != std::string::npos || !HasConfigDepth(text)) {
                throw std::invalid_argument("Invalid port request");
            }
            const Json root(cJSON_ParseWithOpts(text.c_str(), nullptr, true), cJSON_Delete);
            if (kind == PostKind::Drive) {
                const auto result = WebDrive(root.get());
                const JsonText json(cJSON_PrintUnformatted(result.get()), cJSON_free);
                return json ? SendJson(request, json.get()) : httpd_resp_send_500(request);
            }
            const char* action = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root.get(), "action"));
            if (action && (std::string_view(action) == "probe" || std::string_view(action) == "foil")) {
                const Json result(std::string_view(action) == "foil" ? ReadFoilStatus() : ProbeBoard(), cJSON_Delete);
                const JsonText json(cJSON_PrintUnformatted(result.get()), cJSON_free);
                return json ? SendJson(request, json.get()) : httpd_resp_send_500(request);
            }
            const int channel = ReadInt(root.get(), "channel", 1, kChannels);
            if (action && (std::string_view(action) == "vibrate" || std::string_view(action) == "stop_vibration")) {
                const Json result(ControlVibration(channel, std::string_view(action) == "stop_vibration"), cJSON_Delete);
                const JsonText json(cJSON_PrintUnformatted(result.get()), cJSON_free);
                return json ? SendJson(request, json.get()) : httpd_resp_send_500(request);
            }
            const auto mode = static_cast<PortMode>(ReadInt(root.get(), "mode", 1, 2));
            const bool write = mode == PortMode::Rgb && cJSON_HasObjectItem(root.get(), "brightness");
            const RgbConfig light = write ? ReadLight(root.get()) : RgbConfig{};
            const Json result(ControlPort(channel, mode, write ? &light : nullptr), cJSON_Delete);
            const JsonText json(cJSON_PrintUnformatted(result.get()), cJSON_free);
            return json ? SendJson(request, json.get()) : httpd_resp_send_500(request);
        }
        auto config = ParseConfig(text, false, GetRemoteConfig());
        drive_token = 0;
        StopDriveIfConfigured();
        const auto saved = SerializeConfig(config, false);
        if (!saved) return SaveError(request, ESP_ERR_NO_MEM);
        auto& state = State();
        esp_err_t result;
        {
            const std::lock_guard<std::mutex> lock(state.mutex);
            result = SaveConfigLocked(state, std::move(config), saved.get());
        }
        if (result != ESP_OK) return SaveError(request, result);
    } catch (const std::invalid_argument& e) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, e.what());
    } catch (const BoardError& e) {
        ESP_LOGW(kTag, "STC: %s", e.what());
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, e.what());
    } catch (const std::bad_alloc&) {
        return live ? httpd_resp_send_500(request) : SaveError(request, ESP_ERR_NO_MEM);
    } catch (const std::runtime_error& e) {
        ESP_LOGW(kTag, "Port request failed: %s", e.what());
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "扩展板未确认，请检查接线和 STC 固件版本。");
    }
    return SendJson(request, "{\"success\":true}");
}

}  // namespace

DollConfig GetDollConfig() {
    auto& state = State();
    const std::lock_guard<std::mutex> lock(state.mutex);
    return state.config;
}

RemoteConfig GetRemoteConfig() {
    auto& state = State();
    const std::lock_guard<std::mutex> lock(state.mutex);
    return state.config.remote;
}

int ActiveCarSpeed() {
    return State().active_speed.load();
}

esp_err_t SetCarSpeed(int speed) {
    if (speed < 1 || speed > 100) return ESP_ERR_INVALID_ARG;
    auto& state = State();
    const std::lock_guard<std::mutex> lock(state.mutex);
    if (state.reset_pending || !state.config.car_mode) return ESP_ERR_INVALID_STATE;
    if (state.config.car_speed == speed) return ESP_OK;
    // Use the same record as the portal. Never save a client's stale copy of
    // the PIN, channel mapping, lighting, input rules or calibration.
    auto config = state.config;
    config.car_speed = speed;
    const auto text = SerializeConfig(config, false);
    return text ? SaveConfigLocked(state, std::move(config), text.get()) : ESP_ERR_NO_MEM;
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
        if (config.channels[i].mode != PortMode::Servo) {
            if (channel == static_cast<int>(i + 1)) return ESP_ERR_INVALID_ARG;
            continue;
        }
        if ((channel == 0 || channel == static_cast<int>(i + 1)) && config.channels[i].release_after_motion != release) {
            config.channels[i].release_after_motion = release;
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
        state.active_speed = 0;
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
        .handler = [](httpd_req_t* req) { return HandlePost(req, PostKind::Config); },
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &get));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &post));
    const httpd_uri_t port = {
        .uri = "/doll/port",
        .method = HTTP_POST,
        .handler = [](httpd_req_t* req) { return HandlePost(req, PostKind::Port); },
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &port));
    const httpd_uri_t drive = {
        .uri = "/doll/drive",
        .method = HTTP_POST,
        .handler = [](httpd_req_t* req) { return HandlePost(req, PostKind::Drive); },
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &drive));
}

}  // namespace one_g_servo
