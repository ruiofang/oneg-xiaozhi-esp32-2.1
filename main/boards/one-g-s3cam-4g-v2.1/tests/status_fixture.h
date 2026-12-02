#ifndef ONE_G_STATUS_FIXTURE_H
#define ONE_G_STATUS_FIXTURE_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

inline void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

inline int display_lock_depth = 0;
struct DisplayLockGuard {
    explicit DisplayLockGuard(void*) { ++display_lock_depth; }
    ~DisplayLockGuard() { --display_lock_depth; }
};

namespace Lang {
namespace Strings {
inline constexpr const char* STANDBY = "待命";
inline constexpr const char* LISTENING = "聆听中";
inline constexpr const char* SPEAKING = "说话中";
inline constexpr const char* CONNECTING = "连接中";
}
namespace Sounds {
inline constexpr std::string_view OGG_POPUP = "popup";
inline constexpr std::string_view OGG_SUCCESS = "success";
}
}

enum DeviceState { kDeviceStateIdle, kDeviceStateListening, kDeviceStateSpeaking };
class Application {
public:
    static Application& GetInstance() { static Application app; return app; }
    void Schedule(std::function<void()> callback) { tasks.push_back(std::move(callback)); }
    DeviceState GetDeviceState() const { return state; }
    void PlaySound(std::string_view sound) {
        Check(display_lock_depth == 0, "audio playback must run outside the LVGL lock");
        sounds.emplace_back(sound);
    }
    void Drain() {
        auto pending = std::move(tasks);
        tasks.clear();
        for (auto& task : pending) task();
    }
    void Reset() { tasks.clear(); sounds.clear(); state = kDeviceStateIdle; }
    DeviceState state = kDeviceStateIdle;
    std::vector<std::function<void()>> tasks;
    std::vector<std::string> sounds;
};

inline constexpr int LV_OBJ_FLAG_HIDDEN = 1;
inline constexpr int LV_OPA_90 = 230;
inline constexpr int LV_ALIGN_CENTER = 0;
struct lv_obj_t {
    std::string text;
    bool hidden = true;
    bool deleted = false;
    int width = 0;
    int height = 20;
};
inline std::vector<std::unique_ptr<lv_obj_t>> objects;
inline lv_obj_t* NewObject() {
    objects.push_back(std::make_unique<lv_obj_t>());
    return objects.back().get();
}
inline void lv_label_set_text(lv_obj_t* object, const char* text) { object->text = text; }
inline const char* lv_label_get_text(lv_obj_t* object) { return object->text.c_str(); }
inline void lv_obj_add_flag(lv_obj_t* object, int) { object->hidden = true; }
inline void lv_obj_remove_flag(lv_obj_t* object, int) { object->hidden = false; }
inline bool lv_obj_has_flag(lv_obj_t* object, int) { return object->hidden; }
inline void lv_obj_delete(lv_obj_t* object) {
    Check(!object->deleted, "object double deletion");
    object->deleted = true;
}
inline void lv_obj_set_style_bg_opa(lv_obj_t*, int, int) {}
inline void lv_obj_set_style_border_width(lv_obj_t*, int, int) {}
inline void lv_obj_set_style_border_color(lv_obj_t*, uint32_t, int) {}
inline void lv_obj_set_style_text_color(lv_obj_t*, uint32_t, int) {}
inline uint32_t lv_color_hex(uint32_t color) { return color; }
inline void lv_obj_set_width(lv_obj_t* object, int width) { object->width = width; }
inline int lv_pct(int percent) { return percent; }
inline void lv_obj_set_style_max_height(lv_obj_t*, int, int) {}
inline void lv_obj_center(lv_obj_t*) {}
inline void lv_obj_update_layout(lv_obj_t*) {}
inline int lv_obj_get_height(lv_obj_t* object) { return object->height; }
inline void lv_obj_align(lv_obj_t*, int, int, int) {}
inline void lv_obj_move_foreground(lv_obj_t*) {}
inline void lv_obj_set_style_text_font(lv_obj_t*, const void*, int) {}
inline void heap_caps_free(void* ptr) { Check(ptr == nullptr, "unexpected GIF allocation in fixture"); }

struct lv_timer_t {
    void (*callback)(lv_timer_t*);
    uint32_t period;
    uint64_t deadline;
    void* user_data;
    int repeat_count = -1;
    bool deleted = false;
};
inline uint64_t now_ms = 0;
inline std::vector<std::unique_ptr<lv_timer_t>> timers;
inline lv_timer_t* lv_timer_create(void (*callback)(lv_timer_t*), uint32_t period, void* user) {
    timers.push_back(std::make_unique<lv_timer_t>(lv_timer_t{callback, period, now_ms + period, user}));
    return timers.back().get();
}
inline void lv_timer_set_repeat_count(lv_timer_t* timer, int repeat) { timer->repeat_count = repeat; }
inline void lv_timer_delete(lv_timer_t* timer) {
    Check(!timer->deleted, "timer double deletion");
    timer->deleted = true;
}
inline void* lv_timer_get_user_data(lv_timer_t* timer) { return timer->user_data; }
inline void lv_timer_set_period(lv_timer_t* timer, uint32_t period) { timer->period = period; }
inline void lv_timer_reset(lv_timer_t* timer) { timer->deadline = now_ms + timer->period; }
inline void lv_timer_resume(lv_timer_t*) {}
inline void Advance(uint64_t delta) {
    const auto target = now_ms + delta;
    while (true) {
        lv_timer_t* next = nullptr;
        for (const auto& timer : timers) {
            if (!timer->deleted && timer->deadline <= target &&
                (!next || timer->deadline < next->deadline)) next = timer.get();
        }
        if (!next) break;
        now_ms = next->deadline;
        {
            DisplayLockGuard lock(nullptr);
            next->callback(next);
        }
        if (!next->deleted) {
            if (next->repeat_count == 1) next->deleted = true;
            else next->deadline = now_ms + next->period;
        }
    }
    now_ms = target;
}
inline bool saved_chat_text = true;
struct Settings {
    Settings(const char* ns, bool writable) {
        Check(std::strcmp(ns, "material_eye") == 0 && writable, "unexpected subtitle settings namespace");
    }
    void SetBool(const char* key, bool value) {
        Check(std::strcmp(key, "chat_text") == 0, "unexpected subtitle settings key");
        saved_chat_text = value;
    }
};
inline void ResetFixture() {
    Check(display_lock_depth == 0, "leaked display lock");
    Application::GetInstance().Reset();
    saved_chat_text = true;
    timers.clear(); objects.clear(); now_ms = 0;
}

struct Theme {};
struct StubFont { const void* font() const { return this; } };
struct LvglTheme : Theme { StubFont* text_font() { return &value; } StubFont value; };
struct SpiLcdDisplay { void SetTheme(Theme*) {} };

// Hardware construction is omitted; status-owned fields match both real classes.
// All state transitions, timer callbacks, notification/chat/theme methods and
// destructors are extracted from the production .cc files by test_status.py.
struct FixtureFields : SpiLcdDisplay {
    lv_obj_t* face_status_box_ = NewObject();
    lv_obj_t* face_status_label_ = NewObject();
    lv_obj_t* overlay_box_ = NewObject();
    lv_obj_t* overlay_label_ = NewObject();
    lv_obj_t* notification_box_ = NewObject();
    lv_obj_t* notification_label_ = NewObject();
    lv_obj_t* container_ = NewObject();
    lv_obj_t* charging_box_ = nullptr;
    lv_obj_t* charging_label_ = nullptr;
    lv_obj_t* eye_container_ = nullptr;
    lv_obj_t* material_image_ = nullptr;
    lv_obj_t* startup_label_ = nullptr;
    lv_timer_t* status_timeout_timer_ = nullptr;
    lv_timer_t* message_timeout_timer_ = nullptr;
    lv_timer_t* notification_timeout_timer_ = nullptr;
    lv_timer_t* animation_timer_ = nullptr;
    lv_timer_t* blink_timer_ = nullptr;
    lv_timer_t* pupil_drift_timer_ = nullptr;
    std::shared_ptr<std::atomic<bool>> status_sound_token_;
    std::unique_ptr<int> gif_controller_;
    void* gif_data_ = nullptr;
    bool status_started_ = false;
    bool status_expired_ = false;
    bool persistent_message_active_ = false;
    bool activation_message_active_ = false;
    bool chat_text_enabled_ = true;
    int width_ = 160;
    int height_ = 160;
    std::chrono::system_clock::time_point last_status_update_time_;
};

#define STATUS_METHOD_DECLARATIONS \
    void SetStatus(const char* status); \
    void UpdateStatusVisibility(); \
    static void StatusTimeoutCb(lv_timer_t* timer); \
    void SetChatMessage(const char* role, const char* content); \
    void SetChatTextEnabled(bool enabled); \
    bool IsChatTextEnabled(); \
    void ShowNotification(const char* notification, int duration_ms = 3000); \
    static void NotificationTimeoutCb(lv_timer_t* timer); \
    static void MessageTimeoutCb(lv_timer_t* timer); \
    void SetTheme(Theme* theme)
struct OneGMaterialEyeDisplay : FixtureFields {
    ~OneGMaterialEyeDisplay();
    STATUS_METHOD_DECLARATIONS;
};
struct OneGEyeDisplay : FixtureFields {
    ~OneGEyeDisplay();
    STATUS_METHOD_DECLARATIONS;
    void HideMessageShowFace();
};
#undef STATUS_METHOD_DECLARATIONS
inline constexpr uint32_t kMessageDisplayMs = 3000;
inline constexpr uint32_t MESSAGE_DISPLAY_MS = 3000;
#endif
