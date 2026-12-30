#pragma once

#include <array>
#include <stdexcept>
#include <string>
#include <string_view>

#include <esp_http_server.h>
#include <cJSON.h>
#include "one_g_inputs.h"

namespace one_g_servo {

inline constexpr int kMinPulseUs = 500;
inline constexpr int kMaxPulseUs = 2500;
inline constexpr int kMaxAngle = 90;
inline constexpr size_t kChannels = 4;
inline constexpr std::array<const char*, kChannels> kServoPins = {"P20", "P21", "P22", "P23"};
inline constexpr std::array<const char*, kChannels> kServoConnectors = {"H2", "H1", "H3", "H4"};
inline constexpr std::array<const char*, 7> kRoleNames = {
    "unused", "left_hand", "right_hand", "left_foot", "right_foot", "neck", "tail",
};

enum class Role { Unused, LeftHand, RightHand, LeftFoot, RightFoot, Neck, Tail, Custom };
enum class PortMode { Servo, Rgb, Input, Spin, Vibration };
enum class Wheel { Independent, Left, Right };
inline constexpr int kMaxLeds = 60;
inline constexpr int kMaxLightEffect = 3;
inline constexpr int kMinLightStageMs = 100;
inline constexpr int kMaxLightStageMs = 30000;
inline constexpr int kMinLightCycleMs = 500;
inline constexpr int kWebDriveMs = 400;
inline constexpr int kMaxDriveMs = 3000;

struct SpinConfig {
    Wheel wheel = Wheel::Independent;
    bool reversed = false;
    int stop_us = 1500;
    int span_us = 300;

    constexpr int Pulse(int speed) const {
        const int signed_speed = reversed ? -speed : speed;
        return stop_us + (signed_speed * span_us + (signed_speed < 0 ? -50 : 50)) / 100;
    }
};

struct LightTiming {
    int on_ms, off_ms;
    constexpr bool Valid() const {
        return on_ms >= kMinLightStageMs && on_ms <= kMaxLightStageMs &&
               off_ms >= kMinLightStageMs && off_ms <= kMaxLightStageMs &&
               on_ms + off_ms >= kMinLightCycleMs;
    }
};

struct RgbConfig {
    int r = 255;
    int g = 128;
    int b = 0;
    int brightness = 30;
    int led_count = kMaxLeds;
    int effect = 1;  // 0 solid, 1 travelling rainbow, 2 breathe, 3 blink
    LightTiming breathe{1000, 1000};
    LightTiming blink{500, 500};
    LightTiming Timing() const { return effect == 2 ? breathe : blink; }
    void SetTiming(LightTiming timing) {
        if ((effect != 2 && effect != 3) || !timing.Valid())
            throw std::invalid_argument("呼吸或闪烁每段 100～30000 ms，合计至少 500 ms");
        (effect == 2 ? breathe : blink) = timing;
    }
};

struct ServoAction {
    int amplitude_deg;
    int hold_ms;
    int count;
};

struct ServoChannel {
    Role role;
    int direction;
    int min_deg;
    int max_deg;
    int low_us;
    int center_us;
    int high_us;
    std::string custom_name;
    ServoAction action;
    bool release_after_motion;
    PortMode mode = PortMode::Servo;
    RgbConfig light{};
    SpinConfig spin{};
    InputRule input{};
    int vib_ms = 200;
};

inline constexpr int kDefaultPin = 123456;
inline constexpr int kDefaultSpeed = 50;
struct RemoteConfig {
    bool bluetooth = false;
    int pin = kDefaultPin;
};

struct FoilConfig {
    bool enabled = false;
    int threshold = 15;  // thousandths above the idle reading
    InputRule input{};
};

struct DollConfig {
    std::array<ServoChannel, kChannels> channels;
    bool car_mode = false;
    int car_speed = kDefaultSpeed;
    RemoteConfig remote{};
    FoilConfig foil{};
};

DollConfig GetDollConfig();
RemoteConfig GetRemoteConfig();
// Returns 0 outside car mode. Reading CFG in the BLE host must never wait for flash.
int ActiveCarSpeed();
esp_err_t SetCarSpeed(int speed);
// Only locally generated messages from this exception may be shown on the portal.
class BoardError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
// Read-only, even when the saved pin assignment differs from the STC.
cJSON* ProbeBoard();
// Uses the saved port assignment. A null light reads the live pin or RGB state.
cJSON* ControlPort(int channel, PortMode mode, const RgbConfig* light);
cJSON* ControlVibration(int channel, bool stop);
cJSON* ReadFoilStatus();
cJSON* ControlDrive(std::string_view action, int speed, int duration_ms, int channel = 0);
void StopDriveIfConfigured();
esp_err_t SetReleaseAfterMotion(int channel, bool release);
esp_err_t ResetDollConfig();
void RegisterDollConfigHandlers(httpd_handle_t server);

}  // namespace one_g_servo
