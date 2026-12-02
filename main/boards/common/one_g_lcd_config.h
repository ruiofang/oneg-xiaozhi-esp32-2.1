#ifndef ONE_G_LCD_CONFIG_H_
#define ONE_G_LCD_CONFIG_H_

#include "sdkconfig.h"

// Panel defaults preserve the existing board orientation at rotation 0.
#if defined(CONFIG_DISPLAY_USE_GC9D01)
#define ONE_G_LCD_NATIVE_WIDTH 160
#define ONE_G_LCD_NATIVE_HEIGHT 160
#define ONE_G_LCD_BASE_MIRROR_X false
#define ONE_G_LCD_BASE_MIRROR_Y false
#define ONE_G_LCD_SHORT_PANEL_GAP 0
#define DISPLAY_INVERT_COLOR false
#define DISPLAY_RGB_ORDER LCD_RGB_ELEMENT_ORDER_RGB
#define DISPLAY_PCLK_HZ (40 * 1000 * 1000)
#elif defined(CONFIG_DISPLAY_USE_GC9A01)
#define ONE_G_LCD_NATIVE_WIDTH 240
#define ONE_G_LCD_NATIVE_HEIGHT 240
#define ONE_G_LCD_BASE_MIRROR_X true
#define ONE_G_LCD_BASE_MIRROR_Y false
#define ONE_G_LCD_SHORT_PANEL_GAP 0
#define DISPLAY_INVERT_COLOR true
#define DISPLAY_RGB_ORDER LCD_RGB_ELEMENT_ORDER_BGR
#define DISPLAY_PCLK_HZ (40 * 1000 * 1000)
#elif defined(CONFIG_DISPLAY_USE_ST7789_240X320)
#define ONE_G_LCD_NATIVE_WIDTH 240
#define ONE_G_LCD_NATIVE_HEIGHT 320
#define ONE_G_LCD_BASE_MIRROR_X true
#define ONE_G_LCD_BASE_MIRROR_Y true
#define ONE_G_LCD_SHORT_PANEL_GAP 0
#define DISPLAY_INVERT_COLOR true
#define DISPLAY_RGB_ORDER LCD_RGB_ELEMENT_ORDER_RGB
#define DISPLAY_PCLK_HZ (80 * 1000 * 1000)
#else
// ST7789 240x240: its visible square occupies part of the 240x320 RAM.
#define ONE_G_LCD_NATIVE_WIDTH 240
#define ONE_G_LCD_NATIVE_HEIGHT 240
#define ONE_G_LCD_BASE_MIRROR_X true
#define ONE_G_LCD_BASE_MIRROR_Y true
#define ONE_G_LCD_SHORT_PANEL_GAP 80
#define DISPLAY_INVERT_COLOR true
#define DISPLAY_RGB_ORDER LCD_RGB_ELEMENT_ORDER_RGB
#define DISPLAY_PCLK_HZ (80 * 1000 * 1000)
#endif

#define DISPLAY_SPI_MODE 0

// Use the same relative MADCTL rotations as esp_lvgl_port. These are passed
// as the panel's initial orientation; do not additionally rotate the LVGL display.
#if defined(CONFIG_ONE_G_LCD_ROTATION_CUSTOM)
#ifdef CONFIG_ONE_G_LCD_CUSTOM_MIRROR_X
#define DISPLAY_MIRROR_X true
#else
#define DISPLAY_MIRROR_X false
#endif
#ifdef CONFIG_ONE_G_LCD_CUSTOM_MIRROR_Y
#define DISPLAY_MIRROR_Y true
#else
#define DISPLAY_MIRROR_Y false
#endif
#ifdef CONFIG_ONE_G_LCD_CUSTOM_SWAP_XY
#define DISPLAY_SWAP_XY true
#else
#define DISPLAY_SWAP_XY false
#endif
#elif defined(CONFIG_ONE_G_LCD_ROTATION_90)
#define DISPLAY_MIRROR_X ONE_G_LCD_BASE_MIRROR_X
#define DISPLAY_MIRROR_Y (!ONE_G_LCD_BASE_MIRROR_Y)
#define DISPLAY_SWAP_XY true
#elif defined(CONFIG_ONE_G_LCD_ROTATION_180)
#define DISPLAY_MIRROR_X (!ONE_G_LCD_BASE_MIRROR_X)
#define DISPLAY_MIRROR_Y (!ONE_G_LCD_BASE_MIRROR_Y)
#define DISPLAY_SWAP_XY false
#elif defined(CONFIG_ONE_G_LCD_ROTATION_270)
#define DISPLAY_MIRROR_X (!ONE_G_LCD_BASE_MIRROR_X)
#define DISPLAY_MIRROR_Y ONE_G_LCD_BASE_MIRROR_Y
#define DISPLAY_SWAP_XY true
#else
// Also covers older sdkconfig files before the new choice is generated.
#define DISPLAY_MIRROR_X ONE_G_LCD_BASE_MIRROR_X
#define DISPLAY_MIRROR_Y ONE_G_LCD_BASE_MIRROR_Y
#define DISPLAY_SWAP_XY false
#endif

#define DISPLAY_WIDTH (DISPLAY_SWAP_XY ? ONE_G_LCD_NATIVE_HEIGHT : ONE_G_LCD_NATIVE_WIDTH)
#define DISPLAY_HEIGHT (DISPLAY_SWAP_XY ? ONE_G_LCD_NATIVE_WIDTH : ONE_G_LCD_NATIVE_HEIGHT)

// MX/MY are native panel axes. For the short ST7789 panel, MY chooses the
// 80-pixel RAM offset; MV moves that offset from the logical Y axis to X.
// Both LVGL and the direct bitmap-eye writer consume these exact offsets.
#define DISPLAY_OFFSET_X ((DISPLAY_SWAP_XY && DISPLAY_MIRROR_Y) ? ONE_G_LCD_SHORT_PANEL_GAP : 0)
#define DISPLAY_OFFSET_Y ((!DISPLAY_SWAP_XY && DISPLAY_MIRROR_Y) ? ONE_G_LCD_SHORT_PANEL_GAP : 0)

#endif  // ONE_G_LCD_CONFIG_H_
