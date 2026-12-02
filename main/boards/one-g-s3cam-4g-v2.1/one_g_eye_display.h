#ifndef ONE_G_EYE_DISPLAY_H
#define ONE_G_EYE_DISPLAY_H

#include "one_g_lcd_display.h"
#include <lvgl.h>
#include <atomic>
#include <memory>
#include <string>

struct EyeParams {
    float lw, lh, rw, rh;
    float lpdx, lpdy, rpdx, rpdy;
    float dilation = 1.0f;
    float smile = 0.0f;
    float lid_tilt = 0.0f;
    float lower_lid_raise = 0.0f;
};

enum class CatEyeSymbol { None, Heart, Star, Spiral };
enum class CatEyeAccent { None, Tears, Blush, Sweat, Sleep, Question, Thinking };

struct CatEyeDetails {
    lv_obj_t* symbol = nullptr;
    lv_obj_t* lid = nullptr;
    lv_obj_t* accent = nullptr;
    lv_obj_t* hint_label = nullptr;
    lv_point_precise_t symbol_points[65] = {};
    lv_point_precise_t lid_points[2] = {};
};

// 单眼/双眼矢量猫眼：统一逐帧更新眼型、视线和眨眼，高光随瞳孔继承移动。
class OneGEyeDisplay : public OneGLcdDisplay {
public:
    OneGEyeDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                   int width, int height, int offset_x, int offset_y,
                   bool mirror_x, bool mirror_y, bool swap_xy,
                   bool single_eye = false);
    ~OneGEyeDisplay();

    void SetEmotion(const char* emotion) override;
    void SetStatus(const char* status) override;
    bool HasStatusSounds() const override { return true; }
    void SetChatMessage(const char* role, const char* content) override;
    void SetChatTextEnabled(bool enabled);
    bool IsChatTextEnabled();
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    void SetTheme(Theme* theme) override;
    void SetChargingStatus(bool connected, bool charging, int level);

private:
    void CreateFace();
    void CreateEye(lv_obj_t*& eye, lv_obj_t*& pupil, lv_obj_t*& highlight,
                   lv_obj_t*& glint, lv_obj_t*& smile_line);
    void RenderEyes(float openness);
    void CreateDetails(lv_obj_t* eye, CatEyeDetails& details);
    void RenderDetails(lv_obj_t* eye, lv_obj_t* pupil, CatEyeDetails& details,
                       int center_x, int ew, int eh, int px, int py);
    void RenderEye(lv_obj_t* eye, lv_obj_t* pupil, lv_obj_t* highlight,
                   lv_obj_t* glint, lv_obj_t* smile_line, lv_point_precise_t* smile_points, float w, float h, float dx, float dy,
                   int center_x, float openness);
    void RenderSingleLowerLid(int width, int height, int bend);
    void RenderSingleSmilePupil(lv_obj_t* pupil, int x, int y);
    void StartBlink(bool slow);
    void ShowFace();
    void UpdateStatusVisibility();
    void HideMessageShowFace();
    static void AnimationTimerCb(lv_timer_t* timer);
    static void BlinkTimerCb(lv_timer_t* timer);
    static void PupilDriftCb(lv_timer_t* timer);
    static void StatusTimeoutCb(lv_timer_t* timer);
    static void MessageTimeoutCb(lv_timer_t* timer);
    static void NotificationTimeoutCb(lv_timer_t* timer);

    lv_obj_t* eye_container_ = nullptr;
    lv_obj_t* left_eye_ = nullptr;
    lv_obj_t* right_eye_ = nullptr;
    lv_obj_t* single_iris_ = nullptr;
    lv_obj_t* single_smile_pupil_ = nullptr;
    lv_point_precise_t single_smile_pupil_points_[17] = {};
    lv_obj_t* single_lower_lid_ = nullptr;
    lv_point_precise_t single_lower_lid_points_[25] = {};
    lv_obj_t* left_pupil_ = nullptr;
    lv_obj_t* right_pupil_ = nullptr;
    lv_obj_t* left_highlight_ = nullptr;
    lv_obj_t* right_highlight_ = nullptr;
    lv_obj_t* left_glint_ = nullptr;
    lv_obj_t* right_glint_ = nullptr;
    lv_obj_t* left_smile_line_ = nullptr;
    lv_obj_t* right_smile_line_ = nullptr;
    lv_point_precise_t left_smile_points_[17] = {};
    lv_point_precise_t right_smile_points_[17] = {};
    CatEyeDetails left_details_, right_details_;
    CatEyeSymbol symbol_ = CatEyeSymbol::None;
    CatEyeAccent accent_ = CatEyeAccent::None;
    lv_obj_t* face_status_box_ = nullptr;
    lv_obj_t* face_status_label_ = nullptr;
    lv_timer_t* status_timeout_timer_ = nullptr;
    std::shared_ptr<std::atomic<bool>> status_sound_token_;
    bool status_started_ = false;
    bool status_expired_ = false;
    bool chat_text_enabled_ = true;
    lv_obj_t* overlay_label_ = nullptr;
    lv_obj_t* overlay_box_ = nullptr;
    lv_obj_t* notification_box_ = nullptr;
    lv_obj_t* notification_label_ = nullptr;
    lv_obj_t* charging_box_ = nullptr;
    lv_obj_t* charging_label_ = nullptr;
    std::string charging_text_;

    lv_timer_t* animation_timer_ = nullptr;
    lv_timer_t* blink_timer_ = nullptr;
    lv_timer_t* pupil_drift_timer_ = nullptr;
    lv_timer_t* message_timeout_timer_ = nullptr;
    lv_timer_t* notification_timeout_timer_ = nullptr;
    int eye_w_, eye_h_, pupil_w_, pupil_h_, eye_gap_;
    EyeParams cur_params_ = {1, 1, 1, 1, 0, 0, 0, 0};
    EyeParams target_params_ = {1, 1, 1, 1, 0, 0, 0, 0};
    float gaze_x_ = 0, gaze_y_ = 0;
    float target_gaze_x_ = 0, target_gaze_y_ = 0;
    uint32_t last_frame_tick_ = 0, blink_start_tick_ = 0;
    bool is_blinking_ = false, slow_blink_ = false;
    bool relaxed_ = false;
    int blink_count_ = 0;
    bool single_eye_ = false;
    bool persistent_message_active_ = false;
    bool activation_message_active_ = false;
};

#endif
