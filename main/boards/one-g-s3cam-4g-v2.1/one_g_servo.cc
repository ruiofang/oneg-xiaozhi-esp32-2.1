#include "sdkconfig.h"

#include "one_g_servo.h"
#include "one_g_foil.h"
#include "one_g_control.h"
#include <charconv>
#include "one_g_servo_config.h"

#include "application.h"
#include "board.h"
#include "display.h"
#include <atomic>
#include "config.h"
#include "mcp_server.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <driver/gpio.h>
#include <driver/uart.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace {

using namespace one_g_servo;

constexpr auto kUart = UART_NUM_1;
constexpr int kMaxMask = 15;
constexpr std::array<const char*, 5> kFields = {
    "ch1_us", "ch2_us", "ch3_us", "ch4_us", "enable_mask",
};
constexpr char kTag[] = "OneGServo";
using ServoValues = std::array<int, kFields.size()>;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

// MCP callbacks and motion steps run on the application thread.
enum class MotionStep { Idle, Center, Excursion, Release };

struct ChannelMotion {
    int excursion_us;
    int center_us;
    int remaining;
    int64_t hold_us;
    int64_t due_us;
    MotionStep step;
    bool release_after_motion;
};

using DollMotion = std::array<ChannelMotion, kChannels>;
esp_timer_handle_t motion_timer = nullptr;
DollMotion motion{};
const char* motion_status = "idle";

ServoValues NoUpdates() {
    ServoValues values{};
    values.fill(-1);
    return values;
}

const char* RoleName(const ServoChannel& channel) {
    return channel.role == Role::Custom ? channel.custom_name.c_str() : kRoleNames[static_cast<size_t>(channel.role)];
}

int AngleToPulse(const ServoChannel& channel, int angle) {
    const int physical_angle = angle * channel.direction;
    const int magnitude = std::abs(physical_angle);
    const int span = physical_angle < 0 ? channel.center_us - channel.low_us : channel.high_us - channel.center_us;
    const int offset = (magnitude * span + kMaxAngle / 2) / kMaxAngle;
    return channel.center_us + (physical_angle < 0 ? -offset : offset);
}

int PulseToAngle(const ServoChannel& channel, int pulse) {
    const int offset = pulse - channel.center_us;
    const int span = offset < 0 ? channel.center_us - channel.low_us : channel.high_us - channel.center_us;
    const int magnitude = (std::abs(offset) * kMaxAngle + span / 2) / span;
    return magnitude * (offset < 0 ? -1 : 1) * channel.direction;
}

// Both the command path and the idle receiver feed one line decoder.
// Keep partial lines across reads and never flush away a switch edge.
std::mutex uart_mutex;
struct DriveExpired {};
InputEvents input_events;
std::atomic<bool> foil_pending{false};
bool monitor_uart = false;
std::atomic<bool> input_pending{false};
std::atomic<bool> input_queued{false};
std::atomic<bool> actions_enabled{false};
std::atomic<bool> sync_when_ready{false};

Json ReceiveByte(char byte) {
    static std::array<char, 129> line{}; // timed RGB echo can be 127 bytes including LF
    static size_t length = 0;
    static bool discard = false;
    if (byte != '\n') {
        if (!byte || length == line.size() - 1) discard = true;
        if (!discard) line[length++] = byte;
        return {nullptr, cJSON_Delete};
    }
    line[length] = '\0';
    Json frame(discard ? nullptr : cJSON_ParseWithOpts(line.data(), nullptr, true), cJSON_Delete);
    length = 0;
    discard = false;
    if (!frame || !cJSON_HasObjectItem(frame.get(), "event")) return frame;
    const char* type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(frame.get(), "event"));
    if (type && std::string_view(type) == "io" && !cJSON_HasObjectItem(frame.get(), "id")) {
        auto field = [&](const char* name) {
            auto* v = cJSON_GetObjectItemCaseSensitive(frame.get(), name);
            return cJSON_IsNumber(v) && v->valueint == v->valuedouble && v->valueint >= 0 &&
                   v->valueint <= kMaxMask ? v->valueint : -1;
        };
        const int mask = field("input_mask");
        const int levels = field("levels");
        const int changed = field("changed");
        if (mask > 0 && levels >= 0 && changed >= 0 && !((levels | changed) & ~mask)) {
            input_events.Receive(mask, levels, changed);
            input_pending = true;
        }
    }
    return {nullptr, cJSON_Delete};
}

void DrainInput() {
    // Bound the work even in the presence of continuous serial noise.
    char bytes[64];
    for (int i = 0; i < 8; ++i) {
        int count = uart_read_bytes(kUart, bytes, sizeof(bytes), 0);
        for (int j = 0; j < count; ++j) ReceiveByte(bytes[j]);
        if (count < int(sizeof(bytes))) break;
    }
}

Json ReadReply(uint16_t request_id) {
    const int64_t deadline = esp_timer_get_time() + 250000;
    bool received = false;
    while (true) {
        const int64_t remaining_us = deadline - esp_timer_get_time();
        if (remaining_us <= 0) {
            throw BoardError(received ? "UART1 收到数据，但没有匹配的 STC 回复。请检查波特率和串口占用。"
                                      : "STC 无回复。请检查扩展板供电、H6 的 RXD、TXD 和共地。");
        }
        const TickType_t ticks = pdMS_TO_TICKS((remaining_us + 999) / 1000);
        char byte;
        const int count = uart_read_bytes(kUart, &byte, 1, ticks > 0 ? ticks : 1);
        if (count < 0) {
            throw BoardError("主控 UART1 读取失败。");
        }
        if (count == 0) {
            continue;
        }
        received = true;
        auto reply = ReceiveByte(byte);
        if (!reply) continue;
        const cJSON* id = cJSON_GetObjectItemCaseSensitive(reply.get(), "id");
        if (!cJSON_IsNumber(id) || id->valuedouble != request_id) {
            continue;
        }
        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply.get(), "ok"))) {
            const char* error = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply.get(), "error"));
            const std::string_view code(error ? error : "");
            if (code == "wrong_mode") throw BoardError("STC 接口模式不符，请检测扩展板并核对通道。");
            if (code == "unknown_command") throw BoardError("STC 已回复，但固件不支持此指令。请升级扩展板固件。");
            if (code == "invalid_request" || code == "invalid_value") {
                throw BoardError("STC 拒绝了指令，请检查参数及扩展板固件版本。");
            }
            throw std::runtime_error(std::string("Servo board error: ") + (error ? error : "invalid reply"));
        }
        return reply;
    }
}

void EnsureServoUart() {
    if (uart_is_driver_installed(kUart)) {
        return;
    }

    uart_config_t config{};
    config.baud_rate = 115200;
    config.data_bits = UART_DATA_8_BITS;
    config.parity = UART_PARITY_DISABLE;
    config.stop_bits = UART_STOP_BITS_1;
    config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    config.source_clk = UART_SCLK_DEFAULT;
    esp_err_t err = gpio_set_pull_mode(ONE_G_UART1_RX_PIN, GPIO_PULLUP_ONLY);
    if (err == ESP_OK) {
        err = uart_driver_install(kUart, 512, 0, 0, nullptr, 0);
    }
    if (err == ESP_OK) {
        err = uart_param_config(kUart, &config);
        if (err == ESP_OK) {
            err = uart_set_pin(kUart, ONE_G_UART1_TX_PIN, ONE_G_UART1_RX_PIN,
                               UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
        }
        if (err != ESP_OK) {
            uart_driver_delete(kUart);
        }
    }
    if (err != ESP_OK) {
        throw BoardError(std::string("主控 UART1 初始化失败，") + esp_err_to_name(err));
    }
}

Json Exchange(const std::string& command, const std::string& fields = {}, int64_t send_before_us = 0) {
    static uint16_t next_id = 0;
    const std::lock_guard<std::mutex> lock(uart_mutex);
    EnsureServoUart();
    const uint16_t id = ++next_id;
    const std::string line = "{\"id\":" + std::to_string(id) + ",\"cmd\":\"" + command + "\"" + fields + "}\n";
    DrainInput();
    // A different peripheral may have held UART1 since the HTTP lease check.
    // Never send a stale movement after acquiring the port.
    if (send_before_us && esp_timer_get_time() >= send_before_us) throw DriveExpired{};
    if (uart_write_bytes(kUart, line.data(), line.size()) != static_cast<int>(line.size())) {
        throw BoardError("主控 UART1 发送失败。");
    }
    return ReadReply(id);
}

std::string Field(const char* name, int value) {
    return std::string(",\"") + name + "\":" + std::to_string(value);
}

int CheckField(const Json& reply, const char* key, int minimum, int maximum, int expected = -1) {
    const auto* value = cJSON_GetObjectItemCaseSensitive(reply.get(), key);
    if (!cJSON_IsNumber(value) || value->valuedouble != value->valueint ||
        value->valueint < minimum || value->valueint > maximum) {
        throw BoardError(std::string("STC 回复字段异常，") + key + "。请检查固件版本。");
    }
    if (expected >= 0 && expected != value->valueint) {
        throw BoardError(std::string("STC 未应用设置，") + key + " 要求 " + std::to_string(expected) +
                         "，实读 " + std::to_string(value->valueint) + "。请检测扩展板版本。");
    }
    return value->valueint;
}

int ModeMask(const DollConfig& config, PortMode mode) {
    int mask = 0;
    for (size_t i = 0; i < kChannels; ++i) {
        if (config.channels[i].mode == mode) mask |= 1 << i;
    }
    return mask;
}

cJSON* SendRequest(const ServoValues* values = nullptr) {
    std::string fields;
    if (values) {
        const int servo_mask = ModeMask(GetDollConfig(), PortMode::Servo);
        for (size_t i = 0; i < values->size(); ++i) {
            if ((*values)[i] < 0) continue;
            const int affected = i == kChannels ? (*values)[i] : (1 << i);
            if (affected & ~servo_mask) {
                throw std::invalid_argument("原始 PWM 仅适用于普通定位舵机");
            }
            fields += Field(kFields[i], (*values)[i]);
        }
    }
    auto reply = Exchange(values ? "set" : "get", fields);
    for (size_t i = 0; i < kFields.size(); ++i) {
        const bool mask = i == kChannels;
        CheckField(reply, kFields[i], mask ? 0 : kMinPulseUs, mask ? kMaxMask : kMaxPulseUs,
                   values ? (*values)[i] : -1);
    }
    return reply.release();
}

int VibrationMask(const Json& reply) {
    return cJSON_HasObjectItem(reply.get(), "vib_mask") ? CheckField(reply, "vib_mask", 0, kMaxMask) : 0;
}

void ApplyModes(const DollConfig& config) {
    const int rgb = ModeMask(config, PortMode::Rgb);
    const int inputs = ModeMask(config, PortMode::Input);
    const int spin = ModeMask(config, PortMode::Spin);
    const int vib = ModeMask(config, PortMode::Vibration);
    auto fields = Field("rgb_mask", rgb) + Field("input_mask", inputs);
    if (vib) fields += Field("vib_mask", vib);  // older STC firmware rejects unknown keys
    if (spin) {
        fields += Field("spin_mask", spin);
        for (size_t i = 0; i < kChannels; ++i) {
            if (spin & (1 << i)) fields += Field(kFields[i], config.channels[i].spin.stop_us);
        }
    }
    auto reply = Exchange("ports_set", fields);
    CheckField(reply, "rgb_mask", 0, kMaxMask, rgb);
    CheckField(reply, "input_mask", 0, kMaxMask, inputs);
    if (spin || cJSON_HasObjectItem(reply.get(), "spin_mask")) {
        CheckField(reply, "spin_mask", 0, kMaxMask, spin);
    }
    if (VibrationMask(reply) != vib) throw BoardError("震动模式未确认，请升级 STC 到 vib1 或更新版。");
    if (CheckField(reply, "enable_mask", 0, kMaxMask) & (rgb | inputs | spin | vib)) {
        throw std::runtime_error("Positional PWM still enabled on a reserved port");
    }
}

Json EnsureModes(const DollConfig& config) {
    auto reply = Exchange("ports_get");
    const int spin = ModeMask(config, PortMode::Spin);
    const int vib = ModeMask(config, PortMode::Vibration);
    const bool has_spin = cJSON_HasObjectItem(reply.get(), "spin_mask");
    if (CheckField(reply, "rgb_mask", 0, kMaxMask) != ModeMask(config, PortMode::Rgb) ||
        CheckField(reply, "input_mask", 0, kMaxMask) != ModeMask(config, PortMode::Input) ||
        VibrationMask(reply) != vib ||
        (has_spin ? CheckField(reply, "spin_mask", 0, kMaxMask) : 0) != spin) {
        ApplyModes(config);
        reply = Exchange("ports_get");
        CheckField(reply, "rgb_mask", 0, kMaxMask, ModeMask(config, PortMode::Rgb));
        CheckField(reply, "input_mask", 0, kMaxMask, ModeMask(config, PortMode::Input));
        if (spin) CheckField(reply, "spin_mask", 0, kMaxMask, spin);
        if (VibrationMask(reply) != vib) throw BoardError("震动通道未生效，请检测扩展板。");
    }
    return reply;
}

Json RequestRgb(int channel, const RgbConfig* light) {
    auto fields = Field("channel", channel);
    bool timed = false;
    if (light) {
        fields += Field("r", light->r) + Field("g", light->g) + Field("b", light->b)
                + Field("brightness", light->brightness) + Field("count", light->led_count);
        // A legacy colour write selects solid on car3 and still works on car2.
        if (light->effect) fields += Field("effect", light->effect);
        if (light->effect >= 2) {
            const auto t = light->Timing();
            if (!t.Valid()) throw std::invalid_argument("灯效时间无效");
            // Keep legacy 3.84 s breathing usable with car3/io1 boards.
            timed = light->effect != 2 || t.on_ms != 1920 || t.off_ms != 1920;
            if (timed) fields += Field("on_ms", t.on_ms) + Field("off_ms", t.off_ms);
        }
    }
    auto reply = Exchange(light ? "rgb_set" : "rgb_get", fields);
    CheckField(reply, "channel", 1, kChannels, channel);
    CheckField(reply, "r", 0, 255, light ? light->r : -1);
    CheckField(reply, "g", 0, 255, light ? light->g : -1);
    CheckField(reply, "b", 0, 255, light ? light->b : -1);
    CheckField(reply, "brightness", 0, 100, light ? light->brightness : -1);
    CheckField(reply, "count", 1, kMaxLeds, light ? light->led_count : -1);
    if (cJSON_HasObjectItem(reply.get(), "effect") || (light && light->effect)) {
        const int effect = CheckField(reply, "effect", 0, kMaxLightEffect, light ? light->effect : -1);
        if (effect >= 2) {
            if (!timed && effect == 2 && !cJSON_HasObjectItem(reply.get(), "on_ms") &&
                !cJSON_HasObjectItem(reply.get(), "off_ms")) {
                cJSON_AddNumberToObject(reply.get(), "on_ms", 1920);
                cJSON_AddNumberToObject(reply.get(), "off_ms", 1920);
            }
            const LightTiming actual{
                CheckField(reply, "on_ms", kMinLightStageMs, kMaxLightStageMs, light ? light->Timing().on_ms : -1),
                CheckField(reply, "off_ms", kMinLightStageMs, kMaxLightStageMs, light ? light->Timing().off_ms : -1)
            };
            if (!actual.Valid()) throw BoardError("STC 回复的灯效时间无效");
        }
    }
    return reply;
}

void InitializePorts() {
    const auto config = GetDollConfig();
    try {
        ApplyModes(config);
    } catch (const std::exception& e) {
        // A missing or older board must not prevent Wi-Fi setup or legacy PWM.
        ESP_LOGW(kTag, "Expansion board did not confirm port setup: %s", e.what());
        return;
    }
    for (size_t i = 0; i < kChannels; ++i) {
        if (config.channels[i].mode != PortMode::Rgb) continue;
        try {
            RequestRgb(i + 1, &config.channels[i].light);
        } catch (const std::exception& e) {
            // An unsupported effect on one strip must not skip the others.
            ESP_LOGW(kTag, "CH%u light setup failed: %s", unsigned(i + 1), e.what());
        }
    }
}

int ReadEnableMask() {
    const Json state(SendRequest(), cJSON_Delete);
    return cJSON_GetObjectItemCaseSensitive(state.get(), "enable_mask")->valueint;
}

int ActiveMotionMask() {
    int channels = 0;
    for (size_t i = 0; i < kChannels; ++i) {
        if (motion[i].step != MotionStep::Idle) {
            channels |= 1 << i;
        }
    }
    return channels;
}

void CancelMotion(int channels) {
    const int active = ActiveMotionMask();
    if ((active & channels) == 0) {
        return;
    }
    for (size_t i = 0; i < kChannels; ++i) {
        if (channels & (1 << i)) {
            motion[i] = {};
        }
    }
    if ((active & ~channels) == 0) {
        esp_timer_stop(motion_timer);
        motion_status = "overridden";
    }
}

bool ScheduleMotionStep(const char* completed_status = "centered") {
    const ChannelMotion* next = nullptr;
    for (const auto& channel : motion) {
        if (channel.step != MotionStep::Idle && (!next || channel.due_us < next->due_us)) {
            next = &channel;
        }
    }
    if (!next) {
        motion_status = completed_status;
        return true;
    }
    switch (next->step) {
        case MotionStep::Center: motion_status = "return_scheduled"; break;
        case MotionStep::Excursion: motion_status = "repeat_scheduled"; break;
        case MotionStep::Release: motion_status = "release_scheduled"; break;
        case MotionStep::Idle: break;
    }
    const int64_t delay_us = std::max<int64_t>(1, next->due_us - esp_timer_get_time());
    return esp_timer_start_once(motion_timer, delay_us) == ESP_OK;
}

void EndMotionAtCenter(const char* status) {
    esp_timer_stop(motion_timer);
    auto center = NoUpdates();
    bool needs_center = false;
    int release_mask = 0;
    int64_t settle_us = 0;
    const int64_t now = esp_timer_get_time();
    for (size_t i = 0; i < kChannels; ++i) {
        const auto& channel = motion[i];
        if (channel.step == MotionStep::Idle) {
            continue;
        }
        if (channel.step != MotionStep::Release) {
            center[i] = channel.center_us;
            needs_center = true;
        }
        if (channel.release_after_motion) {
            release_mask |= 1 << i;
            settle_us = std::max(settle_us, channel.step == MotionStep::Release ?
                                           channel.due_us - now : channel.hold_us);
        }
    }
    motion = {};
    motion_status = status;
    if (needs_center) {
        try {
            const Json reply(SendRequest(&center), cJSON_Delete);
        } catch (const std::exception& e) {
            motion_status = "return_failed";
            ESP_LOGE(kTag, "Doll servo return failed: %s", e.what());
        }
    }
    if (release_mask) {
        // A BOOT transition blocks the application loop until restart, so the
        // final release of an interrupted action cannot use the normal timer.
        if (settle_us > 0) {
            vTaskDelay(pdMS_TO_TICKS((settle_us + 999) / 1000) + 1);
        }
        try {
            auto values = NoUpdates();
            values.back() = ReadEnableMask() & ~release_mask;
            const Json reply(SendRequest(&values), cJSON_Delete);
        } catch (const std::exception& e) {
            motion_status = "release_failed";
            ESP_LOGE(kTag, "Servo release failed: %s", e.what());
        }
    }
}

void StartPlannedMotion(int channels, DollMotion planned) {
    const int64_t start_time = esp_timer_get_time();
    for (size_t i = 0; i < kChannels; ++i) {
        if (channels & (1 << i)) {
            planned[i].due_us = start_time + planned[i].hold_us;
            motion[i] = planned[i];
        }
    }
    if (motion_timer && esp_timer_is_active(motion_timer)) {
        esp_timer_stop(motion_timer);
    }
    if (!ScheduleMotionStep()) {
        EndMotionAtCenter("motion_failed");
        throw std::runtime_error("Unable to schedule the next servo motion step");
    }
}

void AdvanceDollMotion() {
    // Ignore queued callbacks from a cancelled action once a new timer has been armed.
    if (ActiveMotionMask() == 0 || esp_timer_is_active(motion_timer)) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    auto values = NoUpdates();
    int due_channels = 0;
    int release_mask = 0;
    for (size_t i = 0; i < kChannels; ++i) {
        const auto& channel = motion[i];
        if (channel.step == MotionStep::Idle || channel.due_us > now) {
            continue;
        }
        due_channels |= 1 << i;
        switch (channel.step) {
            case MotionStep::Center: values[i] = channel.center_us; break;
            case MotionStep::Excursion: values[i] = channel.excursion_us; break;
            case MotionStep::Release: release_mask |= 1 << i; break;
            case MotionStep::Idle: break;
        }
    }
    if (due_channels != 0) {
        try {
            if (release_mask) {
                values.back() = ReadEnableMask() & ~release_mask;
            }
            const Json reply(SendRequest(&values), cJSON_Delete);
        } catch (const std::exception& e) {
            ESP_LOGE(kTag, "Doll servo motion step failed: %s", e.what());
            EndMotionAtCenter("motion_failed");
            return;
        }

        const int64_t step_time = esp_timer_get_time();
        for (size_t i = 0; i < kChannels; ++i) {
            if (!(due_channels & (1 << i))) {
                continue;
            }
            auto& channel = motion[i];
            switch (channel.step) {
                case MotionStep::Center:
                    if (--channel.remaining > 0) {
                        channel.step = MotionStep::Excursion;
                    } else {
                        channel.step = channel.release_after_motion ? MotionStep::Release : MotionStep::Idle;
                    }
                    break;
                case MotionStep::Excursion: channel.step = MotionStep::Center; break;
                case MotionStep::Release: channel = {}; break;
                case MotionStep::Idle: break;
            }
            channel.due_us = step_time + channel.hold_us;
        }
    }
    if (!ScheduleMotionStep(release_mask ? "released" : "centered")) {
        ESP_LOGE(kTag, "Unable to schedule the next doll motion step");
        EndMotionAtCenter("motion_failed");
    }
}

bool MatchesTarget(std::string_view target, const ServoChannel& channel, bool all_channels) {
    if (channel.mode != PortMode::Servo || channel.role == Role::Unused) {
        return false;
    }
    if (all_channels || target == "center") {
        return true;
    }
    if (target == "hands") {
        return channel.role == Role::LeftHand || channel.role == Role::RightHand;
    }
    if (target == "feet") {
        return channel.role == Role::LeftFoot || channel.role == Role::RightFoot;
    }
    return target == RoleName(channel);
}

cJSON* MoveDoll(std::string_view target, int amplitude) {
    const bool timed = target != "center";
    const auto config = GetDollConfig();
    // Older configurations may already use "all" as a custom role name.
    const bool all_channels = target == "all" &&
        std::none_of(config.channels.begin(), config.channels.end(), [target](const ServoChannel& channel) {
            return channel.mode == PortMode::Servo && channel.role == Role::Custom && channel.custom_name == target;
        });
    int channels = 0;
    auto values = NoUpdates();
    DollMotion planned{};
    for (size_t i = 0; i < kChannels; ++i) {
        const auto& channel = config.channels[i];
        if (!MatchesTarget(target, channel, all_channels)) {
            continue;
        }
        if (timed) {
            const int excursion = amplitude == 0 ? channel.action.amplitude_deg : amplitude;
            const int angle = channel.max_deg > 0 ? std::min(excursion, channel.max_deg) :
                                                   std::max(-excursion, channel.min_deg);
            if (angle == 0) {
                continue;
            }
            values[i] = AngleToPulse(channel, angle);
            planned[i] = {values[i], channel.center_us, channel.action.count,
                          channel.action.hold_ms * 1000LL, 0, MotionStep::Center,
                          channel.release_after_motion};
        } else {
            values[i] = channel.center_us;
            if (channel.release_after_motion) {
                planned[i] = {0, channel.center_us, 0, channel.action.hold_ms * 1000LL, 0,
                              MotionStep::Release, true};
            }
        }
        channels |= 1 << i;
    }
    if (channels == 0) {
        throw std::invalid_argument("No movable servo is assigned to " + std::string(target));
    }
    if (!motion_timer && std::any_of(planned.begin(), planned.end(), [](const ChannelMotion& channel) {
            return channel.step != MotionStep::Idle;
        })) {
        throw std::runtime_error("Servo motion timer unavailable");
    }
    values.back() = ReadEnableMask() | channels;
    Json reply(SendRequest(&values), cJSON_Delete);
    StartPlannedMotion(channels, planned);
    if (timed) {
        int earliest_return_ms = 0;
        int max_count = 0;
        cJSON* actions = cJSON_AddArrayToObject(reply.get(), "channel_actions");
        for (size_t i = 0; i < kChannels; ++i) {
            if (channels & (1 << i)) {
                const auto& action = config.channels[i].action;
                earliest_return_ms = earliest_return_ms == 0 ? action.hold_ms : std::min(earliest_return_ms, action.hold_ms);
                max_count = std::max(max_count, action.count);
                auto* entry = cJSON_CreateObject();
                if (cJSON_AddItemToArray(actions, entry)) {
                    cJSON_AddNumberToObject(entry, "channel", i + 1);
                    cJSON_AddNumberToObject(entry, "return_after_ms", action.hold_ms);
                    cJSON_AddNumberToObject(entry, "action_count", action.count);
                    cJSON_AddBoolToObject(entry, "release_after_motion", config.channels[i].release_after_motion);
                } else {
                    cJSON_Delete(entry);
                }
            }
        }
        cJSON_AddNumberToObject(reply.get(), "return_after_ms", earliest_return_ms);
        cJSON_AddNumberToObject(reply.get(), "action_count", max_count);
    }
    cJSON_AddNumberToObject(reply.get(), "channel_mask", channels);
    cJSON_AddNumberToObject(reply.get(), "return_mask", ActiveMotionMask());
    cJSON_AddStringToObject(reply.get(), "motion_status", motion_status);
    ESP_LOGI(kTag, "Doll target=%.*s channel_mask=0x%02X PWM=%d/%d/%d/%d us enabled=0x%02X",
             static_cast<int>(target.size()), target.data(), static_cast<unsigned>(channels),
             cJSON_GetObjectItemCaseSensitive(reply.get(), kFields[0])->valueint,
             cJSON_GetObjectItemCaseSensitive(reply.get(), kFields[1])->valueint,
             cJSON_GetObjectItemCaseSensitive(reply.get(), kFields[2])->valueint,
             cJSON_GetObjectItemCaseSensitive(reply.get(), kFields[3])->valueint,
             static_cast<unsigned>(values.back()));
    return reply.release();
}

cJSON* PositionServo(int index, int angle, bool enabled, std::optional<int> return_angle = {}) {
    const auto config = GetDollConfig();
    const auto& channel = config.channels[index];
    if (channel.mode != PortMode::Servo) {
        throw std::invalid_argument("此操作只适用于普通定位舵机");
    }
    if (angle < channel.min_deg || angle > channel.max_deg) {
        throw std::invalid_argument("Angle is outside the configured channel limits");
    }
    auto values = NoUpdates();
    values[index] = AngleToPulse(channel, angle);
    const bool release = enabled && channel.release_after_motion;
    const bool pulse = return_angle.has_value();
    if (pulse && (*return_angle < channel.min_deg || *return_angle > channel.max_deg))
        throw std::invalid_argument("Invalid return angle");
    if ((release || pulse) && !motion_timer) {
        throw std::runtime_error("Servo motion timer unavailable");
    }
    const int mask = ReadEnableMask();
    const int bit = 1 << index;
    values.back() = enabled ? mask | bit : mask & ~bit;
    Json reply(SendRequest(&values), cJSON_Delete);
    if (release || pulse) {
        DollMotion planned{};
        planned[index] = {0, pulse ? AngleToPulse(channel, *return_angle) : channel.center_us,
                          1, channel.action.hold_ms * 1000LL, 0,
                          pulse ? MotionStep::Center : MotionStep::Release, channel.release_after_motion};
        StartPlannedMotion(bit, planned);
    } else {
        CancelMotion(bit);
    }
    cJSON_AddNumberToObject(reply.get(), "channel", index + 1);
    cJSON_AddNumberToObject(reply.get(), "angle_deg", angle);
    return reply.release();
}

// This runs on the application's existing event loop, never under uart_mutex.
// Captive portal, activation and firmware updates must not move the toy.
void ProcessInputs() {
    input_queued = false;
    auto& app = Application::GetInstance();
    const auto state = app.GetDeviceState();
    const bool idle = state == kDeviceStateIdle;
    const bool ready = actions_enabled && (idle || state == kDeviceStateListening || state == kDeviceStateSpeaking);
    static int64_t emotion_until = 0;
    static bool synced = false;
    if (!idle) emotion_until = 0;
    if (emotion_until && esp_timer_get_time() >= emotion_until) {
        Board::GetInstance().GetDisplay()->SetEmotion("neutral");
        emotion_until = 0;
    }
    const bool touched = foil_pending.exchange(false);
    input_pending = false;
    InputEvents events;
    if (monitor_uart) {
        const std::lock_guard<std::mutex> lock(uart_mutex);
        DrainInput();
        events = input_events;
        input_events.ClearPending();
    }
    if (!ready) {
        synced = false;
        sync_when_ready = true;
        return;
    }
    sync_when_ready = false;
    if (!synced) {
        events.changed = events.mask;
        events.rising = events.falling = 0;
        synced = true;
    }
    if (emotion_until) input_pending = true;
    if (!events.changed && !touched) return;
    const auto config = GetDollConfig();
    bool wake = false;
    auto dispatch = [&](const InputRule& rule, bool active, bool trigger, const char* source) {
        if (trigger && rule.vib_target) {
            try {
                Json ack(ControlVibration(rule.vib_target, false), cJSON_Delete);
            } catch (const std::exception& e) {
                ESP_LOGW(kTag, "%s vibration failed: %s", source, e.what());
            }
        }
        try {
            if (rule.action == InputAction::Servo) {
                if (!trigger && !rule.follow) return;
                const int angle = rule.follow && !active ? rule.rest_deg : rule.active_deg;
                Json ack(PositionServo(rule.target - 1, angle, true,
                         rule.follow ? std::nullopt : std::optional<int>(rule.rest_deg)), cJSON_Delete);
            } else if (idle && trigger && rule.action == InputAction::Wake) {
                wake = true;
            } else if (idle && trigger && rule.action != InputAction::Report) {
                const char* expression = rule.action == InputAction::Happy ? "happy" :
                    rule.action == InputAction::Loving ? "loving" : "surprised";
                Board::GetInstance().GetDisplay()->SetEmotion(expression);
                emotion_until = esp_timer_get_time() + 2000000;
                input_pending = true;
            }
        } catch (const std::exception& e) {
            ESP_LOGW(kTag, "%s input action failed: %s", source, e.what());
        }
    };
    // IO1 is independent of the extension board and needs no UART baseline.
    if (touched && config.foil.enabled) dispatch(config.foil.input, true, true, "IO1");
    if (events.mask == ModeMask(config, PortMode::Input)) {
        for (int i = 0; i < int(kChannels); ++i) {
            if (!(events.changed & (1 << i))) continue;
            const auto& rule = config.channels[i].input;
            dispatch(rule, events.Active(i, rule), events.Triggered(i, rule), kServoPins[i]);
        }
    }
    if (wake && app.GetDeviceState() == kDeviceStateIdle) app.ToggleChatState();
}

cJSON* ReadAngles() {
    const auto config = GetDollConfig();
    // The STC may have rebooted independently. Read drive_mask only after
    // its mode assignment has been restored. Legacy PWM-only boards need no probe.
    if (ModeMask(config, PortMode::Servo) != kMaxMask) EnsureModes(config);
    Json reply(SendRequest(), cJSON_Delete);
    const int mask = cJSON_GetObjectItemCaseSensitive(reply.get(), "enable_mask")->valueint;
    cJSON_AddBoolToObject(reply.get(), "car_mode", config.car_mode);
    cJSON_AddNumberToObject(reply.get(), "car_speed", config.car_speed);
    cJSON* channels = cJSON_AddArrayToObject(reply.get(), "channels");
    int max_remaining = 0;
    for (size_t i = 0; i < kChannels; ++i) {
        const auto& calibration = config.channels[i];
        const int pulse = cJSON_GetObjectItemCaseSensitive(reply.get(), kFields[i])->valueint;
        cJSON* channel = cJSON_CreateObject();
        cJSON_AddItemToArray(channels, channel);
        cJSON_AddNumberToObject(channel, "channel", i + 1);
        cJSON_AddStringToObject(channel, "pin", kServoPins[i]);
        cJSON_AddStringToObject(channel, "connector", kServoConnectors[i]);
        if (calibration.mode == PortMode::Spin) {
            const auto& spin = calibration.spin;
            const int active = CheckField(reply, "drive_mask", 0, kMaxMask);
            cJSON_AddStringToObject(channel, "mode", "spin");
            cJSON_AddStringToObject(channel, "wheel", !config.car_mode ? "independent" :
                spin.wheel == Wheel::Left ? "left" : spin.wheel == Wheel::Right ? "right" : "independent");
            cJSON_AddBoolToObject(channel, "reversed", spin.reversed);
            cJSON_AddNumberToObject(channel, "stop_us", spin.stop_us);
            cJSON_AddNumberToObject(channel, "span_us", spin.span_us);
            cJSON_AddBoolToObject(channel, "driving", (active & (1 << i)) != 0);
            continue;
        }
        if (calibration.mode != PortMode::Servo) {
            cJSON_AddStringToObject(channel, "mode", calibration.mode == PortMode::Rgb ? "rgb" :
                calibration.mode == PortMode::Vibration ? "vibration" : "input");
            if (calibration.mode == PortMode::Rgb) {
                cJSON_AddNumberToObject(channel, "led_count", calibration.light.led_count);
            }
            continue;
        }
        cJSON_AddStringToObject(channel, "mode", "servo");
        cJSON_AddStringToObject(channel, "role", RoleName(calibration));
        cJSON_AddBoolToObject(channel, "enabled", (mask & (1 << i)) != 0);
        cJSON_AddBoolToObject(channel, "reversed", calibration.direction < 0);
        cJSON_AddNumberToObject(channel, "min_deg", calibration.min_deg);
        cJSON_AddNumberToObject(channel, "max_deg", calibration.max_deg);
        cJSON_AddNumberToObject(channel, "low_us", calibration.low_us);
        cJSON_AddNumberToObject(channel, "center_us", calibration.center_us);
        cJSON_AddNumberToObject(channel, "high_us", calibration.high_us);
        cJSON_AddNumberToObject(channel, "amplitude_deg", calibration.action.amplitude_deg);
        cJSON_AddNumberToObject(channel, "hold_ms", calibration.action.hold_ms);
        cJSON_AddNumberToObject(channel, "action_count", calibration.action.count);
        cJSON_AddBoolToObject(channel, "release_after_motion", calibration.release_after_motion);
        cJSON_AddNumberToObject(channel, "remaining_count", motion[i].remaining);
        max_remaining = std::max(max_remaining, motion[i].remaining);
        if (pulse >= calibration.low_us && pulse <= calibration.high_us) {
            cJSON_AddNumberToObject(channel, "angle_deg", PulseToAngle(calibration, pulse));
        } else {
            cJSON_AddNullToObject(channel, "angle_deg");
        }
    }
    cJSON_AddStringToObject(reply.get(), "motion_status", motion_status);
    cJSON_AddNumberToObject(reply.get(), "return_mask", ActiveMotionMask());
    cJSON_AddNumberToObject(reply.get(), "remaining_count", max_remaining);
    return reply.release();
}

}  // namespace

cJSON* one_g_servo::ProbeBoard() {
    const auto info = Exchange("info");
    const char* app = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(info.get(), "app"));
    const char* build = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(info.get(), "build"));
    if (!app || std::string_view(app) != "ONE-G-STC32G12K128" || !build || !*build) {
        throw BoardError("串口已响应，但无法识别 STC 应用版本。");
    }
    // Do not call EnsureModes here. Diagnostics must not change pin directions.
    auto state = Exchange("ports_get");
    const int rgb = CheckField(state, "rgb_mask", 0, kMaxMask);
    const int inputs = CheckField(state, "input_mask", 0, kMaxMask);
    const int spin = cJSON_HasObjectItem(state.get(), "spin_mask") ? CheckField(state, "spin_mask", 0, kMaxMask) : 0;
    const int vib = VibrationMask(state);
    if ((rgb & inputs) || (spin & (rgb | inputs)) || (vib & (rgb | inputs | spin)) ||
        (CheckField(state, "enable_mask", 0, kMaxMask) & (rgb | inputs | spin | vib)) ||
        (CheckField(state, "levels", 0, kMaxMask) & ~inputs)) {
        throw BoardError("STC 回复的通道模式与电平冲突。");
    }
    if (!cJSON_AddStringToObject(state.get(), "build", build)) throw std::bad_alloc();
    const int effects = cJSON_HasObjectItem(info.get(), "max_effect") ?
        CheckField(info, "max_effect", 0, 255) : 0;
    if (!cJSON_AddNumberToObject(state.get(), "max_effect", effects)) throw std::bad_alloc();
    cJSON_AddBoolToObject(state.get(), "io_events", cJSON_HasObjectItem(info.get(), "io") &&
                          CheckField(info, "io", 0, 1));
    return state.release();
}

cJSON* one_g_servo::ControlVibration(int channel, bool stop) {
    const auto config = GetDollConfig();
    if (channel < 1 || channel > int(kChannels) || config.channels[channel - 1].mode != PortMode::Vibration)
        throw std::invalid_argument("请先保存震动模块模式并重启");
    const int ms = stop ? 0 : config.channels[channel - 1].vib_ms;
    if (!stop) EnsureModes(config);
    auto reply = Exchange("vibrate", Field("channel", channel) + Field("ms", ms));
    CheckField(reply, "channel", 1, kChannels, channel);
    CheckField(reply, "ms", 0, 3000, ms);
    return reply.release();
}

cJSON* one_g_servo::ControlPort(int channel, PortMode mode, const RgbConfig* light) {
    const auto config = GetDollConfig();
    if (channel < 1 || channel > static_cast<int>(kChannels) ||
        (mode != PortMode::Rgb && mode != PortMode::Input) ||
        config.channels[channel - 1].mode != mode) {
        throw std::invalid_argument("请先保存此通道的工作模式并重启");
    }
    // Restore routing if the STC was independently reset. Leave already
    // configured pins alone when sampling a switch or reading an LED.
    auto reply = EnsureModes(config);
    if (mode == PortMode::Rgb) return RequestRgb(channel, light).release();
    const int inputs = CheckField(reply, "input_mask", 0, kMaxMask, ModeMask(config, PortMode::Input));
    CheckField(reply, "rgb_mask", 0, kMaxMask, ModeMask(config, PortMode::Rgb));
    const int levels = CheckField(reply, "levels", 0, kMaxMask);
    if (levels & ~inputs) throw std::runtime_error("Invalid input levels");
    const bool high = (levels & (1 << (channel - 1))) != 0;
    cJSON_AddNumberToObject(reply.get(), "channel", channel);
    cJSON_AddNumberToObject(reply.get(), "level", high ? 1 : 0);
    const auto& rule = config.channels[channel - 1].input;
    cJSON_AddBoolToObject(reply.get(), "pressed", high == rule.high);
    {
        const std::lock_guard<std::mutex> lock(uart_mutex);
        cJSON_AddNumberToObject(reply.get(), "triggers",
            (rule.high ? input_events.rises : input_events.falls)[channel - 1]);
        cJSON_AddBoolToObject(reply.get(), "io_events", input_events.mask == inputs);
    }
    return reply.release();
}

namespace {
// Serialize voice, AP and LAN wheel changes. The positioning planner stays
// on the application thread and uses only uart_mutex for individual frames.
std::mutex drive_mutex;

Json StopDrive() {
    auto reply = Exchange("stop");
    CheckField(reply, "drive_mask", 0, kMaxMask, 0);
    return reply;
}

std::pair<int, int> WheelSpeeds(std::string_view action, int speed) {
    if (action == "forward") return {speed, speed};
    if (action == "backward") return {-speed, -speed};
    if (action == "left") return {-speed, speed};
    if (action == "right") return {speed, -speed};
    if (action == "forward_left") return {speed / 2, speed};
    if (action == "forward_right") return {speed, speed / 2};
    if (action == "backward_left") return {-speed / 2, -speed};
    if (action == "backward_right") return {-speed, -speed / 2};
    throw std::invalid_argument("未知行驶方向");
}
void TryStopDrive() {
    try {
        StopDrive();
    } catch (const std::exception& e) {
        ESP_LOGW(kTag, "Drive stop not confirmed: %s", e.what());
    }
}

cJSON* RunDrive(std::string_view action, int speed, int duration_ms, int channel,
                one_g_control::DriveWindow window) {
    const std::lock_guard<std::mutex> lock(drive_mutex);
    if (action == "stop") return StopDrive().release();
    if (window.send_before_us && esp_timer_get_time() >= window.send_before_us) throw DriveExpired{};
    const auto config = GetDollConfig();
    const bool single = action == "spin";
    if (single) {
        if (channel < 1 || channel > static_cast<int>(kChannels) ||
            config.channels[channel - 1].mode != PortMode::Spin) {
            throw std::invalid_argument("请选择已保存的 360° 连续旋转舵机");
        }
    } else if (!config.car_mode || channel != 0) {
        throw std::invalid_argument("请先配置小车左右轮并保存");
    }
    if (duration_ms < 100 || duration_ms > kMaxDriveMs || speed < (single ? -100 : 1) || speed > 100) {
        throw std::invalid_argument("行驶速度或时长超出范围");
    }
    const auto [left, right] = single ? std::pair{speed, speed} : WheelSpeeds(action, speed);
    int mask = 0;
    std::array<int, kChannels> pulses{};
    std::string fields = Field("ms", duration_ms);
    for (size_t i = 0; i < kChannels; ++i) {
        const auto& port = config.channels[i];
        if (port.mode != PortMode::Spin ||
            (single ? channel != static_cast<int>(i + 1) : port.spin.wheel == Wheel::Independent)) continue;
        pulses[i] = port.spin.Pulse(port.spin.wheel == Wheel::Right ? right : left);
        fields += Field(kFields[i], pulses[i]);
        mask |= 1 << i;
    }
    if (!mask) throw std::invalid_argument("未配置车轮");
    // Check the assignment once per press. STC validates spin_mask on every
    // timed drive write. A reset mid-press must fail closed, not reconfigure
    // a freshly booted board and restart its wheels.
    if (!window.renewal) EnsureModes(config);
    try {
        auto reply = Exchange("drive", fields, window.send_before_us);
        CheckField(reply, "drive_mask", 0, kMaxMask, mask);
        for (size_t i = 0; i < kChannels; ++i) {
            if (mask & (1 << i)) CheckField(reply, kFields[i], kMinPulseUs, kMaxPulseUs, pulses[i]);
        }
        cJSON_AddNumberToObject(reply.get(), "duration_ms", duration_ms);
        cJSON_AddNumberToObject(reply.get(), "speed", speed);
        return reply.release();
    } catch (const std::exception&) {
        TryStopDrive();
        throw;
    }
}
}  // namespace

cJSON* one_g_servo::ControlDrive(std::string_view action, int speed, int duration_ms, int channel) {
    return RunDrive(action, speed, duration_ms, channel, {});
}

void one_g_servo::StopDriveIfConfigured() {
    if (!ModeMask(GetDollConfig(), PortMode::Spin)) return;
    const std::lock_guard<std::mutex> lock(drive_mutex);
    TryStopDrive();
}

std::string one_g_control::Execute(std::string_view command, DriveWindow window) {
    // Short enough for a single ATT write at the default 23-byte MTU.
    if (command.empty() || command.size() > 20) return "ERR SIZE";
    while (command.ends_with('\n') || command.ends_with('\r')) command.remove_suffix(1);
    std::array<std::string_view, 5> fields{};
    size_t n = 0;
    while (!command.empty()) {
        if (n == fields.size()) return "ERR ARG";
        const size_t space = command.find(' ');
        fields[n++] = command.substr(0, space);
        if (space == std::string_view::npos) break;
        command.remove_prefix(space + 1);
    }
    auto parse = [](std::string_view field, int low, int high, int base) {
        int value = 0;
        if (field.empty()) throw std::invalid_argument("empty");
        const auto end = field.data() + field.size();
        const auto parsed = std::from_chars(field.data(), end, value, base);
        if (parsed.ec != std::errc{} || parsed.ptr != end || value < low || value > high) {
            throw std::invalid_argument("range");
        }
        return value;
    };
    auto number = [&](size_t i, int low, int high, int base = 10) {
        return parse(fields[i], low, high, base);
    };
    try {
        const auto op = fields[0];
        if (op == "S" && n == 1) {
            const std::lock_guard<std::mutex> lock(drive_mutex);
            StopDrive();
            return "OK S";
        }
        if (op == "SPEED" && n == 2) {
            const int speed = number(1, 1, 100);
            const auto result = SetCarSpeed(speed);
            if (result == ESP_ERR_INVALID_STATE) return "ERR ARG";
            if (result != ESP_OK) return "ERR SAVE";
            return "OK SPEED " + std::to_string(speed);
        }
        if (op == "CFG" && n == 1) {
            const auto config = GetDollConfig();
            std::string result = "CFG ";
            for (const auto& c : config.channels) {
                if (c.mode == PortMode::Spin && config.car_mode && c.spin.wheel != Wheel::Independent) {
                    result += c.spin.wheel == Wheel::Left ? 'L' : 'R';
                } else {
                    result += "PBIVH"[static_cast<int>(c.mode)];
                }
            }
            return result + " " + std::to_string(config.car_mode ? config.car_speed : 0);
        }
        Json ack(nullptr, cJSON_Delete);
        if (op == "D" && n == 3) {
            constexpr std::array<std::string_view, 8> keys{"F","B","L","R","FL","FR","BL","BR"};
            constexpr std::array<std::string_view, 8> actions{"forward","backward","left","right",
                "forward_left","forward_right","backward_left","backward_right"};
            auto entry = std::find(keys.begin(), keys.end(), fields[1]);
            if (entry == keys.end()) return "ERR ARG";
            ack.reset(RunDrive(actions[entry - keys.begin()], number(2, 1, 100), kWebDriveMs, 0, window));
        } else if (op == "M" && n == 2 && !fields[1].empty()) {
            ack.reset(MoveDoll(fields[1], 0));
        } else if (op == "A" && n == 3) {
            ack.reset(PositionServo(number(1, 1, 4) - 1, number(2, -90, 90), true));
        } else if (op == "V" && n == 3) {
            const int channel = number(1, 1, 4);
            const auto config = GetDollConfig();
            if (config.car_mode && config.channels[channel - 1].spin.wheel != Wheel::Independent)
                return "ERR WHEEL";
            ack.reset(RunDrive("spin", number(2, -100, 100), kWebDriveMs, channel, window));
        } else if (op == "L" && n == 2 && fields[1].size() == 18) {
            // "L " + channel, effect, RRGGBB, percent, on_ms, off_ms.
            // Fixed-width hex lets a complete edit fit in one 20-byte ATT write.
            const auto packed = fields[1];
            const int channel = parse(packed.substr(0,1), 1, 4, 10);
            const int rgb = parse(packed.substr(2,6), 0, 0xffffff, 16);
            RgbConfig light{rgb >> 16, (rgb >> 8) & 255, rgb & 255,
                            parse(packed.substr(8,2), 0, 100, 16),
                            GetDollConfig().channels[channel - 1].light.led_count,
                            parse(packed.substr(1,1), 2, 3, 10)};
            light.SetTiming({parse(packed.substr(10,4), kMinLightStageMs, kMaxLightStageMs, 16),
                             parse(packed.substr(14,4), kMinLightStageMs, kMaxLightStageMs, 16)});
            ack.reset(ControlPort(channel, PortMode::Rgb, &light));
        } else if (op == "T" && n == 4) {
            // Human-readable timing-only command for generic BLE terminals.
            const int channel = number(1, 1, 4);
            const LightTiming timing{number(2,kMinLightStageMs,kMaxLightStageMs),
                                     number(3,kMinLightStageMs,kMaxLightStageMs)};
            if (!timing.Valid()) return "ERR ARG";
            ack.reset(ControlPort(channel, PortMode::Rgb, nullptr));
            RgbConfig light{CheckField(ack,"r",0,255), CheckField(ack,"g",0,255),
                            CheckField(ack,"b",0,255), CheckField(ack,"brightness",0,100),
                            CheckField(ack,"count",1,kMaxLeds), CheckField(ack,"effect",0,kMaxLightEffect)};
            light.SetTiming(timing);
            ack = RequestRgb(channel, &light);
        } else if (op == "L" && (n == 4 || n == 5) && fields[2].size() == 6) {
            const int channel = number(1, 1, 4);
            const int rgb = number(2, 0, 0xffffff, 16);
            RgbConfig light{rgb >> 16, (rgb >> 8) & 255, rgb & 255, number(3, 0, 100),
                                  GetDollConfig().channels[channel - 1].light.led_count,
                                  n == 5 ? number(4, 0, kMaxLightEffect) : 0};
            if (light.effect == 2) light.breathe = {1920,1920};
            ack.reset(ControlPort(channel, PortMode::Rgb, &light));
        } else if (op == "H" && n == 3) {
            ack.reset(ControlVibration(number(1, 1, 4), number(2, 0, 1) == 0));
        } else if (op == "I" && n == 2) {
            const int channel = number(1, 1, 4);
            ack.reset(ControlPort(channel, PortMode::Input, nullptr));
            return "I " + std::to_string(channel) + " " + std::to_string(CheckField(ack, "level", 0, 1));
        } else {
            return "ERR ARG";
        }
        return "OK " + std::string(op);
    } catch (const DriveExpired&) {
        return "ERR EXPIRED";
    } catch (const std::invalid_argument&) {
        return "ERR ARG";
    } catch (const std::exception&) {
        return "ERR BOARD";
    }
}


void CenterActiveOneGDollMotion() {
    StopDriveIfConfigured();
    if (ActiveMotionMask() != 0) {
        EndMotionAtCenter("centered");
    }
}

bool RestoreOneGServoDefaults() {
    StopDriveIfConfigured();
    const esp_err_t result = ResetDollConfig();
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "Cannot reset doll configuration: %s", esp_err_to_name(result));
        return false;
    }
    if (motion_timer) {
        esp_timer_stop(motion_timer);
    }
    motion = {};
    motion_status = "idle";

    InitializePorts();
    const auto defaults = GetDollConfig();
    ServoValues values{};
    for (size_t i = 0; i < kChannels; ++i) {
        values[i] = defaults.channels[i].center_us;
    }
    values.back() = 0;
    try {
        const Json reply(SendRequest(&values), cJSON_Delete);
    } catch (const std::exception& e) {
        ESP_LOGW(kTag, "Doll configuration reset, but the servo board did not confirm PWM reset: %s", e.what());
    }
    return true;
}

void EnableOneGInputActions() {
    actions_enabled = true;
    input_pending = true;
}

void StartOneGInputs() {
    static esp_timer_handle_t timer = nullptr;
    if (timer) return;
    const auto config = GetDollConfig();
    const bool foil = config.foil.enabled && one_g_foil::Start(config.foil.threshold);
    if (ModeMask(config, PortMode::Input)) {
        try {
            const std::lock_guard<std::mutex> lock(uart_mutex);
            EnsureServoUart();
            monitor_uart = true;
        } catch (const std::exception& e) {
            ESP_LOGW(kTag, "Cannot start input monitor: %s", e.what());
        }
    }
    if (!foil && !monitor_uart) return;
    esp_timer_create_args_t args{};
    args.name = "io_events";
    args.skip_unhandled_events = true;
    args.callback = [](void*) {
        size_t bytes = 0;
        if (one_g_foil::Poll() && actions_enabled) foil_pending = true;
        if (!foil_pending && !input_pending &&
            (!monitor_uart || uart_get_buffered_data_len(kUart, &bytes) != ESP_OK || !bytes)) {
            if (!actions_enabled || !sync_when_ready ||
                Application::GetInstance().GetDeviceState() != kDeviceStateIdle) return;
        }
        if (!input_queued.exchange(true)) Application::GetInstance().Schedule(ProcessInputs);
    };
    input_pending = true;
    if (esp_timer_create(&args, &timer) != ESP_OK || esp_timer_start_periodic(timer, 40000) != ESP_OK)
        ESP_LOGE(kTag, "Cannot monitor input events");
}

void RegisterOneGServoMcpTools() {
    InitializePorts();
    esp_timer_create_args_t timer_args{};
    timer_args.callback = [](void*) {
        Application::GetInstance().Schedule(AdvanceDollMotion);
    };
    timer_args.name = "servo_return";
    const esp_err_t err = esp_timer_create(&timer_args, &motion_timer);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "Cannot initialize servo return timer: %s", esp_err_to_name(err));
    }

    auto& server = McpServer::GetInstance();
    server.AddTool("self.remote.status",
        "查询手机遥控方式、局域网控制页地址或蓝牙设备名，以及内部内存和 PSRAM 剩余字节数。无控制码时需进入配网热点设置。",
        PropertyList(), [](const PropertyList&) -> ReturnValue { return one_g_control::RemoteStatus(); });
    server.AddTool("self.servo.get",
        "Read the four PWM servo pulse widths in microseconds and their enable mask.",
        PropertyList(), [](const PropertyList&) -> ReturnValue { return SendRequest(); });
    server.AddTool("self.servo.set",
        "Diagnostic tool for positional servos only. Set CH1–CH4 to 500–2500 microseconds. "
        "Use self.servo.set_angle for calibrated motion. Set enable_mask to select enabled "
        "positional channels (bits 0–3 map to CH1–CH4). Does not control car wheels. "
        "Omitted fields keep their current values. All channels start disabled.",
        PropertyList({
            Property(kFields[0], kPropertyTypeInteger, -1, -1, kMaxPulseUs),
            Property(kFields[1], kPropertyTypeInteger, -1, -1, kMaxPulseUs),
            Property(kFields[2], kPropertyTypeInteger, -1, -1, kMaxPulseUs),
            Property(kFields[3], kPropertyTypeInteger, -1, -1, kMaxPulseUs),
            Property(kFields[4], kPropertyTypeInteger, -1, -1, kMaxMask),
        }),
        [](const PropertyList& properties) -> ReturnValue {
            ServoValues values;
            int overridden = 0;
            for (size_t i = 0; i < values.size(); ++i) {
                values[i] = properties[kFields[i]].value<int>();
                if (values[i] == -1) {
                    continue;
                }
                if (i < kChannels) {
                    if (values[i] < kMinPulseUs) {
                        throw std::invalid_argument("Servo pulse width must be 500–2500 microseconds");
                    }
                    overridden |= 1 << i;
                }
            }
            if (overridden == 0 && values.back() < 0) {
                throw std::invalid_argument("Specify a pulse width or enable_mask");
            }
            if (values.back() >= 0) {
                overridden |= kMaxMask & ~values.back();
            }
            Json reply(SendRequest(&values), cJSON_Delete);
            if (values.back() >= 0) {
                for (size_t i = 0; i < kChannels; ++i) {
                    if (values.back() & (1 << i)) {
                        motion[i].release_after_motion = false;
                        if (motion[i].step == MotionStep::Release) {
                            overridden |= 1 << i;
                        }
                    }
                }
            }
            CancelMotion(overridden);
            return reply.release();
        });
    server.AddTool("self.servo.get_angles",
        "查询小车模式、车轮分配、CH1 到 CH4 的模式（servo 定位、spin 连续旋转、rgb 灯带、input 输入、vibration 震动）和灯珠数。"
        "Read each servo's configured function, target angle, enable state and angle limits. "
        "Angles are calculated from the commanded PWM. Also reports pending doll motion and release_after_motion.",
        PropertyList(), [](const PropertyList&) -> ReturnValue { return ReadAngles(); });
    server.AddTool("self.servo.set_after_motion",
        "设置舵机运动结束后的状态。channel 为 1 到 4 分别对应 P20 到 P23，0 表示全部四路。"
        "release=true 表示解除使能并停止 PWM，release=false 表示保持使能。"
        "设置会保存，从下一次动作生效。要求调整运动后状态时使用本工具。",
        PropertyList({
            Property("channel", kPropertyTypeInteger, 0, static_cast<int>(kChannels)),
            Property("release", kPropertyTypeBoolean),
        }),
        [](const PropertyList& properties) -> ReturnValue {
            const int channel = properties["channel"].value<int>();
            const bool release = properties["release"].value<bool>();
            const esp_err_t result = SetReleaseAfterMotion(channel, release);
            if (result != ESP_OK) {
                throw std::runtime_error(std::string("Cannot save servo post-motion setting: ") + esp_err_to_name(result));
            }
            return true;
        });
    server.AddTool("self.servo.set_angle",
        "Set a PWM servo by channel and degrees. 0 is center. Range is -90 to +90 degrees "
        "within the channel's calibration limits. When enabled, apply the channel's post-motion "
        "setting after its dwell time. Set enabled=false to store the angle with PWM off.",
        PropertyList({
            Property("channel", kPropertyTypeInteger, 1, 4),
            Property("angle_deg", kPropertyTypeInteger, -kMaxAngle, kMaxAngle),
            Property("enabled", kPropertyTypeBoolean, true),
        }),
        [](const PropertyList& properties) -> ReturnValue {
            return PositionServo(properties["channel"].value<int>() - 1, properties["angle_deg"].value<int>(),
                                 properties["enabled"].value<bool>());
        });
    server.AddTool("self.doll.move",
        "玩偶动作。全身一起动用一次 target=all，双腿或双脚一起动用 feet，双手用 hands。"
        "left_hand 或 right_hand 动单手，"
        "left_foot 或 right_foot 动单脚，neck 动脖子，tail 动尾巴，也可传已配置的自定义用途名称。"
        "各路按各自时长和次数偏转并回中，完成后按通道配置保持或解除使能。新指令更新所选通道的动作。"
        "center 直接回中。amplitude_deg 为 0 时使用各路配置幅度。",
        PropertyList({
            Property("target", kPropertyTypeString),
            Property("amplitude_deg", kPropertyTypeInteger, 0, 0, kMaxAngle),
        }),
        [](const PropertyList& properties) -> ReturnValue {
            return MoveDoll(properties["target"].value<std::string>(), properties["amplitude_deg"].value<int>());
        });
    const auto config = GetDollConfig();
    if (config.car_mode) {
        server.AddTool("self.car.move",
            "小车行驶。direction 必填，forward 前进，backward 后退，left/right 原地左转/右转，"
            "forward_left/forward_right 前进转弯，backward_left/backward_right 倒车转弯，stop 立即停车。"
            "speed 1～100%，省略使用网页速度，0 停车。duration_ms 为 100～3000 毫秒，默认 600，到时自动停。"
            "仅在用户明确要求行驶时调用一次，不循环续发。返回的是指令确认。",
            PropertyList({
                Property("direction", kPropertyTypeString),
                Property("speed", kPropertyTypeInteger, config.car_speed, 0, 100),
                Property("duration_ms", kPropertyTypeInteger, 600, 100, kMaxDriveMs),
            }),
            [](const PropertyList& properties) -> ReturnValue {
                const auto direction = properties["direction"].value<std::string>();
                // The MCP tool can outlive several saves from a driving page.
                const auto& argument = properties["speed"];
                const int speed = argument.supplied() ? argument.value<int>() : ActiveCarSpeed();
                return ControlDrive(speed ? direction : "stop", speed, properties["duration_ms"].value<int>());
            });
    }
    if (ModeMask(config, PortMode::Spin)) {
        server.AddTool("self.servo.spin",
            "独立 360° 连续旋转舵机。channel 1～4，speed 为有符号百分比，默认 50%，负数反转，0 停止所有连续旋转。"
            "duration_ms 100～3000 毫秒，默认 500。小车轮请用 self.car.move。",
            PropertyList({
                Property("channel", kPropertyTypeInteger, 1, 4),
                Property("speed", kPropertyTypeInteger, kDefaultSpeed, -100, 100),
                Property("duration_ms", kPropertyTypeInteger, 500, 100, kMaxDriveMs),
            }),
            [](const PropertyList& properties) -> ReturnValue {
                const int channel = properties["channel"].value<int>();
                const int speed = properties["speed"].value<int>();
                if (!speed) return ControlDrive("stop", 0, 0);
                const auto config = GetDollConfig();
                if (config.car_mode && config.channels.at(channel - 1).spin.wheel != Wheel::Independent) {
                    throw std::invalid_argument("小车轮请使用 self.car.move");
                }
                return ControlDrive("spin", speed, properties["duration_ms"].value<int>(), channel);
            });
    }
    server.AddTool("self.rgb.set",
        "设置玩偶 WS2812 灯带。channel 为灯带通道 1 到 4。effect 0 单色常亮，1 流动彩虹（默认），2 单色呼吸，3 闪烁。仅指定颜色时常亮。"
        "r/g/b 为 0 到 255，brightness 为最高亮度百分比，0 关灯。灯珠数量按网页配置。"
        "on_ms 和 off_ms 同时指定渐亮/渐暗或亮/灭毫秒，每段 100～30000，合计至少 500。都为 0 沿用网页时长。"
        "不确定通道时先用 self.servo.get_angles 查看 mode。",
        PropertyList({
            Property("channel", kPropertyTypeInteger, 1, 4),
            Property("r", kPropertyTypeInteger, 255, 0, 255),
            Property("g", kPropertyTypeInteger, 255, 0, 255),
            Property("b", kPropertyTypeInteger, 255, 0, 255),
            Property("brightness", kPropertyTypeInteger, 30, 0, 100),
            Property("effect", kPropertyTypeInteger, 1, 0, kMaxLightEffect),
            Property("on_ms", kPropertyTypeInteger, 0, 0, kMaxLightStageMs),
            Property("off_ms", kPropertyTypeInteger, 0, 0, kMaxLightStageMs),
        }),
        [](const PropertyList& properties) -> ReturnValue {
            const int channel = properties["channel"].value<int>();
            auto light = GetDollConfig().channels.at(channel - 1).light;
            light.r = properties["r"].value<int>();
            light.g = properties["g"].value<int>();
            light.b = properties["b"].value<int>();
            light.brightness = properties["brightness"].value<int>();
            light.effect = properties["effect"].value<int>();
            // Older voice clients sent a colour without an effect number.
            if (!properties["effect"].supplied() &&
                (properties["r"].supplied() || properties["g"].supplied() || properties["b"].supplied())) {
                light.effect = 0;
            }
            const LightTiming t{properties["on_ms"].value<int>(), properties["off_ms"].value<int>()};
            if (t.on_ms || t.off_ms) light.SetTiming(t);
            return ControlPort(channel, PortMode::Rgb, &light);
        });
    server.AddTool("self.rgb.get",
        "读取灯带通道 1 到 4 的设定颜色、最高亮度、灯珠数及 effect（0 常亮，1 流动彩虹，2 呼吸，3 闪烁）。on_ms/off_ms 为两段毫秒数。",
        PropertyList({Property("channel", kPropertyTypeInteger, 1, 4)}),
        [](const PropertyList& properties) -> ReturnValue {
            return ControlPort(properties["channel"].value<int>(), PortMode::Rgb, nullptr);
        });
    server.AddTool("self.io.get",
        "读取玩偶 IO 输入通道 1 到 4 的即时电平。pressed 表示有效电平，triggers 为本次启动以来的触摸或触发次数。"
        "不确定通道时先用 self.servo.get_angles 查看 mode。",
        PropertyList({Property("channel", kPropertyTypeInteger, 1, 4)}),
        [](const PropertyList& properties) -> ReturnValue {
            return ControlPort(properties["channel"].value<int>(), PortMode::Input, nullptr);
        });
}
