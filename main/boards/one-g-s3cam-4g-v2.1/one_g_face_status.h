#ifndef ONE_G_FACE_STATUS_H
#define ONE_G_FACE_STATUS_H

#include "assets/lang_config.h"
#include "application.h"
#include <lvgl.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>

namespace one_g {

constexpr uint32_t kFaceStatusDisplayMs = 3000;

inline bool IsTransientFaceStatus(const char* status) {
    return status && (std::strcmp(status, Lang::Strings::STANDBY) == 0 ||
                      std::strcmp(status, Lang::Strings::LISTENING) == 0);
}

inline void CancelFaceStatusSound(std::shared_ptr<std::atomic<bool>>& token) {
    if (token) token->store(false);
    token.reset();
}

// Only enqueue while holding the LVGL lock. Audio playback runs on the main
// loop after the state transition finishes its decoder reset. No display
// pointer escapes into the queue, and a newer/expired status cancels the cue.
inline void QueueFaceStatusSound(const char* status,
                                const std::shared_ptr<std::atomic<bool>>& token) {
    const bool listening = std::strcmp(status, Lang::Strings::LISTENING) == 0;
    const DeviceState expected_state = listening ? kDeviceStateListening : kDeviceStateIdle;
    const auto sound = listening ? Lang::Sounds::OGG_POPUP : Lang::Sounds::OGG_SUCCESS;
    Application::GetInstance().Schedule(
        [weak_token = std::weak_ptr<std::atomic<bool>>(token), expected_state, sound] {
            auto active = weak_token.lock();
            auto& app = Application::GetInstance();
            if (active && active->load() && app.GetDeviceState() == expected_state) {
                app.PlaySound(sound);
            }
        });
}

// Use the application's localized status strings, independent of face emotion.
inline void StyleFaceStatus(lv_obj_t* box, lv_obj_t* label, const char* status) {
    uint32_t color = 0xE0E8F0;
    if (status && std::strcmp(status, Lang::Strings::LISTENING) == 0) {
        color = 0x66FF99;
    } else if (status && std::strcmp(status, Lang::Strings::STANDBY) == 0) {
        color = 0x80D8FF;
    } else if (status && std::strcmp(status, Lang::Strings::SPEAKING) == 0) {
        color = 0xFFD166;
    } else if (status && std::strcmp(status, Lang::Strings::CONNECTING) == 0) {
        color = 0xFFA866;
    }
    lv_obj_set_style_bg_opa(box, LV_OPA_90, 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(color), 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_width(label, lv_pct(100));
}

// Reserve space above the status badge for ordinary subtitles. Persistent
// activation/provisioning messages retain the original full message area.
inline void LayoutFaceMessage(lv_obj_t* message_box, lv_obj_t* message_label,
                              lv_obj_t* status_box,
                              int width, int height, bool show_status) {
    if (!message_box || !message_label) return;
    // The upper part of a round panel is narrower. Keep ordinary subtitles
    // within its safe chord; activation/provisioning retains the original size.
    const int message_width = show_status && width == height ? width * 3 / 4 - 8 : width - 20;
    lv_obj_set_width(message_box, message_width);
    lv_obj_set_width(message_label, lv_pct(100));
    if (!show_status) {
        lv_obj_set_style_max_height(message_box, height * 2 / 3, 0);
        lv_obj_center(message_box);
        return;
    }
    lv_obj_update_layout(status_box);
    const int inset = std::min(width, height) / 8;
    const int bottom = height - inset - lv_obj_get_height(status_box) - 6;
    const int available = std::max(1, bottom - inset);
    lv_obj_set_style_max_height(message_box, std::min(height * 2 / 3, available), 0);
    lv_obj_align(message_box, LV_ALIGN_CENTER, 0, (inset + bottom - height) / 2);
}

}  // namespace one_g

#endif  // ONE_G_FACE_STATUS_H
