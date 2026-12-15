"""Check ONE-G LCD profiles and persisted hardware IDs without a device."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

BOARD = Path(__file__).resolve().parents[1]


class LcdTest(unittest.TestCase):
    def test_profiles_and_nvs(self):
        with tempfile.TemporaryDirectory(prefix="one-g-lcd-") as directory:
            tmp = Path(directory)
            (tmp / "sdkconfig.h").touch()
            (tmp / "esp_err.h").write_text("using esp_err_t = int;")
            (tmp / "esp_http_server.h").write_text("using httpd_handle_t = void*;")
            binary = tmp / "check"
            subprocess.run([
                os.environ.get("CXX", "g++"), "-std=c++17", "-Wall", "-Wextra",
                "-Werror", "-I", directory, "-I", str(BOARD), "-x", "c++", "-", "-o", str(binary),
            ], input=r"""
#include "one_g_lcd_config.h"
#include <cassert>
#include <initializer_list>
using namespace one_g_hardware;

int main() {
    const Config fallback{Panel::Gc9d01, false, false};
    bool used[256]{};
    for (int id = 0; id < 4; ++id) {
        for (int flags = 0; flags < 4; ++flags) {
            Config cfg{static_cast<Panel>(id), bool(flags & 1), bool(flags & 2)};
            auto nvs = Encode(cfg);
            assert(nvs == id + 4 * flags);
            assert(!used[nvs]);
            used[nvs] = true;
            auto result = Decode(nvs, fallback);
            assert(result.panel == cfg.panel && result.dual_screen == cfg.dual_screen &&
                   result.use_modem == cfg.use_modem);
        }
    }
    for (int flags = 0; flags < 4; ++flags) {
        for (int id : {0x10, 0x11}) {
            const auto value = id + 4 * flags;
            const auto cfg = Decode(value, fallback);
            assert(cfg.panel == fallback.panel && cfg.dual_screen == bool(flags & 1) &&
                   cfg.use_modem == bool(flags & 2));
            used[value] = true;
        }
    }
    for (int i = 0; i < 256; ++i) {
        if (!used[i]) assert(Encode(Decode(i, fallback)) == Encode(fallback));
    }

    // Panel ID order. Offsets below are for 0, 90, 180 and 270 degrees.
    struct Expected { int width, height, x[4], y[4]; };
    constexpr Expected expected[] = {
        {160, 160, {}, {}}, {240, 240, {}, {}},
        {240, 240, {0,0,0,80}, {80,0,0,0}}, {240, 320, {}, {}},
    };
    int id = 0;
    for (auto& e : expected) {
        auto panel = static_cast<Panel>(id++);
        for (int i = 0; i < 4; ++i) {
            auto p = ProfileFor(panel, static_cast<LcdRotation>(i + 1));
            assert(p.swap_xy == bool(i & 1));
            assert(p.width == (p.swap_xy ? e.height : e.width));
            assert(p.height == (p.swap_xy ? e.width : e.height));
            assert(p.offset_x == e.x[i] && p.offset_y == e.y[i]);
            assert(p.clock_hz == (panel == Panel::Gc9a01 || panel == Panel::Gc9d01 ? 40000000 : 80000000));
        }
    }
}
""", text=True, check=True, timeout=30)
            subprocess.run([str(binary)], check=True, timeout=5)


if __name__ == "__main__":
    unittest.main()
