#pragma once

#include <array>
#include <stdexcept>
#include <string>
#include <string_view>

#include <esp_http_server.h>
#include <cJSON.h>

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
enum class PortMode { Servo, Rgb, Input, Spin };
enum class Wheel { Independent, Left, Right };
inline constexpr int kMaxLeds = 60;
inline constexpr int kMaxLightEffect = 2;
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

struct RgbConfig {
    int r = 255;
    int g = 128;
    int b = 0;
    int brightness = 0;
    int led_count = kMaxLeds;
    int effect = 0;  // 0 solid, 1 travelling rainbow, 2 single-colour breathing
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
};

struct RemoteConfig {
    // The local webpage is the default. Both transports require a configured PIN.
    bool bluetooth = false;
    int pin = 0;
};

struct DollConfig {
    std::array<ServoChannel, kChannels> channels;
    bool car_mode = false;
    int car_speed = 25;
    RemoteConfig remote{};
};

DollConfig GetDollConfig();
RemoteConfig GetRemoteConfig();
// Only locally generated messages from this exception may be shown on the portal.
class BoardError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
// Read-only, even when the saved pin assignment differs from the STC.
cJSON* ProbeBoard();
// Uses the saved port assignment. A null light reads the live pin or RGB state.
cJSON* ControlPort(int channel, PortMode mode, const RgbConfig* light);
cJSON* ControlDrive(std::string_view action, int speed, int duration_ms, int channel = 0);
void StopDriveIfConfigured();
esp_err_t SetReleaseAfterMotion(int channel, bool release);
esp_err_t ResetDollConfig();
void RegisterDollConfigHandlers(httpd_handle_t server);

}  // namespace one_g_servo
