#include <lvgl.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

// Provide the display and settings interfaces used by the real renderer.
using esp_lcd_panel_io_handle_t = void*;
using esp_lcd_panel_handle_t = void*;
struct Theme {};
struct LvglImage {};
struct LvglTheme : Theme {
    struct Font { const lv_font_t* font() const { return LV_FONT_DEFAULT; } };
    const Font* text_font() const { return &font_; }
    Font font_;
};

class SpiLcdDisplay {
public:
    SpiLcdDisplay(void*, void*, int width, int height, int, int, bool, bool, bool)
        : width_(width), height_(height) {}
    virtual ~SpiLcdDisplay() = default;
    virtual void SetTheme(Theme*) {}
    virtual void SetPreviewImage(std::unique_ptr<LvglImage>) {}
    virtual void SetEmotion(const char*) {}
    virtual void SetStatus(const char*) {}
    virtual void SetChatMessage(const char*, const char*) {}
    virtual void ShowNotification(const char*, int) {}
    virtual bool HasStatusSounds() const { return false; }

protected:
    int width_, height_;
    std::chrono::system_clock::time_point last_status_update_time_;
    bool show_idle_clock_ = false;
    lv_obj_t* container_ = nullptr;
    lv_obj_t* emoji_box_ = nullptr;
    lv_obj_t* emoji_label_ = nullptr;
    lv_obj_t* emoji_image_ = nullptr;
};

struct DisplayLockGuard { explicit DisplayLockGuard(SpiLcdDisplay*) {} };
struct Settings {
    Settings(const char*, bool = false) {}
    bool GetBool(const char*, bool fallback) const { return fallback; }
    void SetBool(const char*, bool) {}
};

#define ONE_G_FACE_STATUS_H
namespace one_g {
constexpr uint32_t kFaceStatusDisplayMs = 3000;
bool IsTransientFaceStatus(const char*) { return false; }
void CancelFaceStatusSound(std::shared_ptr<std::atomic<bool>>&) {}
void QueueFaceStatusSound(const char*, const std::shared_ptr<std::atomic<bool>>&) {}
void StyleFaceStatus(lv_obj_t*, lv_obj_t*, const char*) {}
void LayoutFaceMessage(lv_obj_t*, lv_obj_t*, lv_obj_t*, int, int, bool) {}
}

#define ESP_LOGI(...)
#define BUILTIN_TEXT_FONT font_puhui_basic_20_4
uint32_t esp_random() { return 0; }

// Set gaze, clock and blink timing deterministically for the exported loops.
#define private public
#include "one_g_eye_display.h"
#undef private
#include "one_g_eye_display.cc"

OneGLcdDisplay::~OneGLcdDisplay() = default;
void OneGLcdDisplay::SetBootPrompt(const char*) {}
void OneGLcdDisplay::ShowWifiAddress(const char*) {}
void OneGLcdDisplay::SetPreviewImage(std::unique_ptr<LvglImage>) {}

namespace {
constexpr int kSize = 160;
constexpr int kFrameMs = 50;
constexpr int kLoopMs = 3600;
constexpr uint32_t kStartTick = 9000;  // Start at the accent animation's phase zero.
constexpr float kTau = 6.2831853f;
uint32_t clock_ms;

bool Render(const std::filesystem::path& directory, const char* emotion, bool single) {
    std::ofstream raw(directory / (std::string(emotion) + ".bgr"), std::ios::binary);
    if (!raw) return false;

    clock_ms = kStartTick - 1000;
    OneGEyeDisplay face(nullptr, nullptr, kSize, kSize, 0, 0, false, false, false, single);
    const bool wink = std::strcmp(emotion, "winking") == 0;
    face.SetEmotion(wink ? "neutral" : emotion);
    for (int ms = -1000 + kFrameMs; ms < 0; ms += kFrameMs) {
        clock_ms = kStartTick + ms;
        OneGEyeDisplay::AnimationTimerCb(face.animation_timer_);
    }

    auto* screen = lv_screen_active();
    std::unique_ptr<lv_draw_buf_t, decltype(&lv_draw_buf_destroy)> frame(
        lv_snapshot_create_draw_buf(screen, LV_COLOR_FORMAT_RGB888), lv_draw_buf_destroy);
    if (!frame) return false;

    for (int ms = 0; ms < kLoopMs; ms += kFrameMs) {
        clock_ms = kStartTick + ms;
        const float phase = kTau * ms / kLoopMs;
        const float gaze = (1.0f - std::cos(phase)) / 2.0f;
        face.target_gaze_x_ = 0.31f * gaze * std::sin(phase);
        face.target_gaze_y_ = -0.13f * gaze;
        if (wink && ms == 950) face.SetEmotion("winking");
        if (wink && ms == 1450) face.SetEmotion("neutral");
        if (!wink && ms == 2350) face.StartBlink(face.relaxed_);
        OneGEyeDisplay::AnimationTimerCb(face.animation_timer_);
        if (lv_snapshot_take_to_draw_buf(screen, LV_COLOR_FORMAT_RGB888, frame.get()) != LV_RESULT_OK ||
            frame->header.w != kSize || frame->header.h != kSize) return false;
        for (int y = 0; y < kSize; ++y) {
            const auto* row = frame->data + y * frame->header.stride;
            raw.write(reinterpret_cast<const char*>(row), kSize * 3);
        }
    }
    return raw.good();
}
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const std::string layout = argv[2];
    if (layout != "single" && layout != "dual") return 2;
    lv_init();
    lv_tick_set_cb([] { return clock_ms; });
    auto* display = lv_display_create(kSize, kSize);
    for (const auto& expression : kExpressionTable) {
        const std::string name = expression.name;
        if (name == "idle" || name == "microchip_ai") continue;
        if (!Render(argv[1], expression.name, layout == "single")) {
            std::cerr << "Frame capture failed for " << layout << '/' << name << '\n';
            return 1;
        }
    }
    lv_display_delete(display);
    lv_deinit();
}
