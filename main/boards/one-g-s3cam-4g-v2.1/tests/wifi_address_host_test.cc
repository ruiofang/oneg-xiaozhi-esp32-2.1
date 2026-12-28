// Exercise the production IP overlay with real LVGL, a fake clock and no ESP hardware.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <lvgl.h>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

struct WifiStation {
    static WifiStation& GetInstance() { static WifiStation wifi; return wifi; }
    bool IsConnected() const { return connected; }
    bool connected = true;
};
struct LvglImage { const lv_image_dsc_t* image_dsc() const { return nullptr; } };
struct SpiLcdDisplay {
    SpiLcdDisplay(lv_display_t* d, int w, int h) : display_(d), width_(w), height_(h) {}
    virtual ~SpiLcdDisplay() = default;
    virtual void SetPreviewImage(std::unique_ptr<LvglImage>) {}
    lv_display_t* display_;
    int width_, height_;
    std::unique_ptr<LvglImage> preview_image_cached_;
};
struct DisplayLockGuard { explicit DisplayLockGuard(SpiLcdDisplay*) {} };
constexpr int PREVIEW_IMAGE_DURATION_MS = 1000;
extern const lv_font_t one_g_boot_prompt_font = *LV_FONT_DEFAULT;
#include "one_g_lcd_display.cc"

struct Panel : OneGLcdDisplay {
    using OneGLcdDisplay::OneGLcdDisplay;
    using OneGLcdDisplay::WifiAddressFont;
    using OneGLcdDisplay::persistent_message_active_;
};

static uint32_t now;
static void Advance(int half_seconds) {
    for (int i = 0; i < half_seconds; ++i) {
        now += 500;
        lv_timer_handler();
    }
}

static void CheckPanel(int w, int h, const std::string& address) {
    auto* display = lv_display_create(w, h);
    auto* screen = lv_display_get_screen_active(display);
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    {
        Panel panel(display, w, h);
        panel.SetRoundPanel(w == h);
        panel.ShowWifiAddress(address.c_str());
        auto* label = lv_obj_get_child(screen, -1);
        assert(label && std::string(lv_label_get_text(label)).find(address) != std::string::npos);
        lv_obj_update_layout(screen);
        assert(lv_obj_get_height(label) == lv_font_get_line_height(panel.WifiAddressFont()) + 20);
        auto* frame = lv_snapshot_create_draw_buf(screen, LV_COLOR_FORMAT_RGB888);
        assert(frame && lv_snapshot_take_to_draw_buf(screen, LV_COLOR_FORMAT_RGB888, frame) == LV_RESULT_OK);
        int ink = 0;
        double radial_extent = 0;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (frame->data[y * frame->header.stride + x * 3 + 1]) {
                    ++ink;
                    radial_extent = std::max(radial_extent, std::hypot(x + .5 - w/2, y + .5 - h/2));
                }
            }
        }
        assert(ink > 100);
        std::printf("%dx%d %s: %d text pixels, max radius %.1f\n", w, h, address.c_str(), ink, radial_extent);
        if (w == h) assert(radial_extent <= w * 0.45);
        lv_draw_buf_destroy(frame);

        Advance(29);
        assert(lv_obj_get_child_count(screen) == 1);
        panel.ShowWifiAddress("10.0.0.27");
        assert(lv_obj_get_child_count(screen) == 1);
        assert(std::string(lv_label_get_text(label)).find("10.0.0.27") != std::string::npos);
        Advance(29);
        assert(lv_obj_get_child_count(screen) == 1);
        Advance(1);
        assert(lv_obj_get_child_count(screen) == 0);
        panel.ShowWifiAddress("10.1.2.3");
        WifiStation::GetInstance().connected = false;
        Advance(1);
        assert(lv_obj_get_child_count(screen) == 0);
        WifiStation::GetInstance().connected = true;
        panel.ShowWifiAddress("10.2.3.4");
        panel.persistent_message_active_ = true;
        Advance(1);
        panel.ShowWifiAddress("10.2.3.5");
        assert(lv_obj_get_child_count(screen) == 0);
        panel.persistent_message_active_ = false;
        panel.ShowWifiAddress("10.2.3.6");
    }
    Advance(31);
    assert(lv_obj_get_child_count(screen) == 0);
    lv_display_delete(display);
}

int main() {
    lv_init();
    lv_tick_set_cb([]{ return now; });
    std::string widest;
    int width = 0;
    for (int n = 0; n <= 255; ++n) {
        auto text = std::to_string(n);
        int pixels = lv_text_get_width(text.c_str(), text.size(), LV_FONT_DEFAULT, 0);
        if (pixels > width) {
            widest = text;
            width = pixels;
        }
    }
    auto ip = widest + "." + widest + "." + widest + "." + widest;
    CheckPanel(160, 160, ip);
    CheckPanel(160, 160, "255.255.255.255");
    CheckPanel(240, 240, ip);
    CheckPanel(240, 320, ip);
    CheckPanel(320, 240, ip);
    lv_deinit();
}
