#pragma once

#include <array>
#include <string>

#include <esp_http_server.h>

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
};

using DollConfig = std::array<ServoChannel, kChannels>;

DollConfig GetDollConfig();
esp_err_t SetReleaseAfterMotion(int channel, bool release);
esp_err_t ResetDollConfig();
void RegisterDollConfigHandlers(httpd_handle_t server);

}  // namespace one_g_servo
