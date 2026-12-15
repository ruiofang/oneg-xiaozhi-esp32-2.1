#pragma once

#include <cstdint>
#include <esp_err.h>
#include <esp_http_server.h>

namespace one_g_hardware {

enum class Panel : uint8_t { Gc9d01, Gc9a01, St7789Square, St7789Rectangular };
enum class LcdRotation : uint8_t { FirmwareDefault, Degrees0, Degrees90, Degrees180, Degrees270 };

struct Config {
    Panel panel;
    bool dual_screen;
    bool use_modem;
    LcdRotation rotation = LcdRotation::FirmwareDefault;
};

constexpr uint8_t Encode(Config config) {
    return static_cast<uint8_t>(config.panel) |
           (config.dual_screen ? 4 : 0) | (config.use_modem ? 8 : 0);
}

constexpr Config Decode(uint8_t value, Config fallback) {
    // Retired panel IDs share the normal layout and UART bits.
    // Fall back to the build's panel without switching the attached module.
    const int saved_panel = value & ~0x0c;
    if (saved_panel == 0x10 || saved_panel == 0x11) {
        return {fallback.panel, (value & 4) != 0, (value & 8) != 0};
    }
    return value <= 15 ? Config{
        static_cast<Panel>(value & 3), (value & 4) != 0, (value & 8) != 0
    } : fallback;
}

Config BuildDefaults();
const Config& ActiveConfig();
esp_err_t ResetConfig();
const char* CatEyeAssetPrefix(bool dual_screen);
void RegisterHandlers(httpd_handle_t server, bool (*is_provisioning)());

}  // namespace one_g_hardware
