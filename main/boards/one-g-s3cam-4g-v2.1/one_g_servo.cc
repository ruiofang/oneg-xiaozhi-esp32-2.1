#include "sdkconfig.h"

#ifdef CONFIG_ONE_G_UART1_SERVO

#include "one_g_servo.h"
#include "one_g_servo_config.h"

#include "application.h"
#include "config.h"
#include "mcp_server.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>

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

Json ReadReply(uint16_t request_id, const ServoValues* requested) {
    const int64_t deadline = esp_timer_get_time() + 250000;
    std::array<char, 113> line{};
    size_t length = 0;
    bool discard = false;
    while (true) {
        const int64_t remaining_us = deadline - esp_timer_get_time();
        if (remaining_us <= 0) {
            throw std::runtime_error("Servo board did not reply before timeout");
        }
        const TickType_t ticks = pdMS_TO_TICKS((remaining_us + 999) / 1000);
        char byte;
        const int count = uart_read_bytes(kUart, &byte, 1, ticks > 0 ? ticks : 1);
        if (count < 0) {
            throw std::runtime_error("Servo UART read failed");
        }
        if (count == 0) {
            continue;
        }
        if (byte != '\n') {
            if (byte == '\0' || length == line.size() - 1) {
                discard = true;
            }
            if (!discard) {
                line[length++] = byte;
            }
            continue;
        }
        line[length] = '\0';
        Json reply(discard ? nullptr : cJSON_ParseWithOpts(line.data(), nullptr, true), cJSON_Delete);
        length = 0;
        discard = false;
        const cJSON* id = cJSON_GetObjectItemCaseSensitive(reply.get(), "id");
        if (!cJSON_IsNumber(id) || id->valuedouble != request_id) {
            continue;
        }
        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply.get(), "ok"))) {
            const char* error = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply.get(), "error"));
            throw std::runtime_error(std::string("Servo board error: ") + (error ? error : "invalid reply"));
        }
        for (size_t i = 0; i < kFields.size(); ++i) {
            const bool is_mask = i == kFields.size() - 1;
            const cJSON* value = cJSON_GetObjectItemCaseSensitive(reply.get(), kFields[i]);
            if (!cJSON_IsNumber(value) || value->valuedouble != value->valueint ||
                value->valueint < (is_mask ? 0 : kMinPulseUs) ||
                value->valueint > (is_mask ? kMaxMask : kMaxPulseUs) ||
                (requested && (*requested)[i] >= 0 && (*requested)[i] != value->valueint)) {
                throw std::runtime_error("Servo board returned an invalid setting");
            }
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
        err = uart_driver_install(kUart, 256, 0, 0, nullptr, 0);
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
        throw std::runtime_error(std::string("Cannot initialize servo UART1: ") + esp_err_to_name(err));
    }
}

cJSON* SendRequest(const ServoValues* values = nullptr) {
    static std::mutex uart_mutex;
    static uint16_t next_id = 0;
    const std::lock_guard<std::mutex> lock(uart_mutex);
    // The servo board is optional. Leave its UART inactive until it is needed.
    EnsureServoUart();
    const uint16_t id = ++next_id;
    std::string line = "{\"id\":" + std::to_string(id) +
                       (values ? ",\"cmd\":\"set\"" : ",\"cmd\":\"get\"");
    if (values) {
        for (size_t i = 0; i < values->size(); ++i) {
            if ((*values)[i] >= 0) {
                line += ",\"";
                line += kFields[i];
                line += "\":" + std::to_string((*values)[i]);
            }
        }
    }
    line += "}\n";
    if (uart_flush_input(kUart) != ESP_OK ||
        uart_write_bytes(kUart, line.data(), line.size()) != static_cast<int>(line.size())) {
        throw std::runtime_error("Servo UART write failed");
    }
    return ReadReply(id, values).release();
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
    if (channel.role == Role::Unused) {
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
        std::none_of(config.begin(), config.end(), [target](const ServoChannel& channel) {
            return channel.role == Role::Custom && channel.custom_name == target;
        });
    int channels = 0;
    auto values = NoUpdates();
    DollMotion planned{};
    for (size_t i = 0; i < kChannels; ++i) {
        const auto& channel = config[i];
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
                const auto& action = config[i].action;
                earliest_return_ms = earliest_return_ms == 0 ? action.hold_ms : std::min(earliest_return_ms, action.hold_ms);
                max_count = std::max(max_count, action.count);
                auto* entry = cJSON_CreateObject();
                if (cJSON_AddItemToArray(actions, entry)) {
                    cJSON_AddNumberToObject(entry, "channel", i + 1);
                    cJSON_AddNumberToObject(entry, "return_after_ms", action.hold_ms);
                    cJSON_AddNumberToObject(entry, "action_count", action.count);
                    cJSON_AddBoolToObject(entry, "release_after_motion", config[i].release_after_motion);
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

cJSON* ReadAngles() {
    Json reply(SendRequest(), cJSON_Delete);
    const int mask = cJSON_GetObjectItemCaseSensitive(reply.get(), "enable_mask")->valueint;
    const auto config = GetDollConfig();
    cJSON* channels = cJSON_AddArrayToObject(reply.get(), "channels");
    int max_remaining = 0;
    for (size_t i = 0; i < kChannels; ++i) {
        const auto& calibration = config[i];
        const int pulse = cJSON_GetObjectItemCaseSensitive(reply.get(), kFields[i])->valueint;
        cJSON* channel = cJSON_CreateObject();
        cJSON_AddItemToArray(channels, channel);
        cJSON_AddNumberToObject(channel, "channel", i + 1);
        cJSON_AddStringToObject(channel, "pin", kServoPins[i]);
        cJSON_AddStringToObject(channel, "connector", kServoConnectors[i]);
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

void CenterActiveOneGDollMotion() {
    if (ActiveMotionMask() != 0) {
        EndMotionAtCenter("centered");
    }
}

bool RestoreOneGServoDefaults() {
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

    const auto defaults = GetDollConfig();
    ServoValues values{};
    for (size_t i = 0; i < kChannels; ++i) {
        values[i] = defaults[i].center_us;
    }
    values.back() = 0;
    try {
        const Json reply(SendRequest(&values), cJSON_Delete);
    } catch (const std::exception& e) {
        ESP_LOGW(kTag, "Doll configuration reset, but the servo board did not confirm PWM reset: %s", e.what());
    }
    return true;
}

void RegisterOneGServoMcpTools() {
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
    server.AddTool("self.servo.get",
        "Read the four PWM servo pulse widths in microseconds and their enable mask.",
        PropertyList(), [](const PropertyList&) -> ReturnValue { return SendRequest(); });
    server.AddTool("self.servo.set",
        "Diagnostic tool for raw PWM. Set any of CH1–CH4 to 500–2500 microseconds. "
        "Use self.servo.set_angle for calibrated motion. Set enable_mask to select enabled "
        "channels (bits 0–3 map to CH1–CH4, 0 disables all, 15 enables all). "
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
            const int index = properties["channel"].value<int>() - 1;
            const int angle = properties["angle_deg"].value<int>();
            const auto config = GetDollConfig();
            const auto& channel = config[index];
            if (angle < channel.min_deg || angle > channel.max_deg) {
                throw std::invalid_argument("Angle is outside the configured channel limits");
            }
            auto values = NoUpdates();
            values[index] = AngleToPulse(channel, angle);
            const bool enabled = properties["enabled"].value<bool>();
            const bool release = enabled && channel.release_after_motion;
            if (release && !motion_timer) {
                throw std::runtime_error("Servo motion timer unavailable");
            }
            const int mask = ReadEnableMask();
            const int bit = 1 << index;
            values.back() = enabled ? mask | bit : mask & ~bit;
            Json reply(SendRequest(&values), cJSON_Delete);
            if (release) {
                DollMotion planned{};
                planned[index] = {0, channel.center_us, 0, channel.action.hold_ms * 1000LL, 0,
                                  MotionStep::Release, true};
                StartPlannedMotion(bit, planned);
            } else {
                CancelMotion(bit);
            }
            cJSON_AddNumberToObject(reply.get(), "channel", index + 1);
            cJSON_AddNumberToObject(reply.get(), "angle_deg", angle);
            return reply.release();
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
}

#endif
