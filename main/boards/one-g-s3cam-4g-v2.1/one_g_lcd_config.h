#pragma once

#include "one_g_hardware_config.h"
#include "sdkconfig.h"

namespace one_g_hardware {

struct LcdProfile {
    int width;
    int height;
    int offset_x;
    int offset_y;
    bool mirror_x;
    bool mirror_y;
    bool swap_xy;
    bool invert_colors;
    bool bgr;
    bool round;
    int clock_hz;
};

constexpr LcdProfile ProfileFor(Panel panel) {
    const bool rectangular = panel == Panel::St7789Rectangular;
    const bool st7789 = rectangular || panel == Panel::St7789Square;
    const int side = panel == Panel::Gc9d01 ? 160 : 240;
    bool mirror_x = panel != Panel::Gc9d01;
    bool mirror_y = st7789;
    bool swap_xy = false;

#if defined(CONFIG_ONE_G_LCD_ROTATION_CUSTOM)
    mirror_x =
#ifdef CONFIG_ONE_G_LCD_CUSTOM_MIRROR_X
        true;
#else
        false;
#endif
    mirror_y =
#ifdef CONFIG_ONE_G_LCD_CUSTOM_MIRROR_Y
        true;
#else
        false;
#endif
#ifdef CONFIG_ONE_G_LCD_CUSTOM_SWAP_XY
    swap_xy = true;
#endif
#elif defined(CONFIG_ONE_G_LCD_ROTATION_90)
    mirror_y = !mirror_y;
    swap_xy = true;
#elif defined(CONFIG_ONE_G_LCD_ROTATION_180)
    mirror_x = !mirror_x;
    mirror_y = !mirror_y;
#elif defined(CONFIG_ONE_G_LCD_ROTATION_270)
    mirror_x = !mirror_x;
    swap_xy = true;
#endif

    const int height = rectangular ? 320 : side;
    const int gap = panel == Panel::St7789Square && mirror_y ? 80 : 0;
    return {
        swap_xy ? height : side, swap_xy ? side : height,
        swap_xy ? gap : 0, swap_xy ? 0 : gap, mirror_x, mirror_y, swap_xy,
        panel != Panel::Gc9d01, panel == Panel::Gc9a01, !st7789,
        st7789 ? 80000000 : 40000000,
    };
}

}  // namespace one_g_hardware
