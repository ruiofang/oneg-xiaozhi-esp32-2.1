#include "one_g_eye_display.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "one_g_face_status.h"
#include "settings.h"
#include <esp_log.h>
#include <esp_random.h>
#include <cstring>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <iterator>

#define TAG "OneGEyeDisplay"
LV_FONT_DECLARE(BUILTIN_TEXT_FONT);
constexpr int MESSAGE_DISPLAY_MS = 3000;

namespace {
constexpr float kSingleSmileLidRaise = 0.20f;

float SmoothStep(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
}

static const struct { const char* name; EyeParams p; } kExpressionTable[] = {
    {"neutral", {1.00f, 1.00f, 1.00f, 1.00f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"idle", {1.00f, 1.00f, 1.00f, 1.00f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"relaxed", {1.00f, 0.85f, 1.00f, 0.85f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"microchip_ai", {1.00f, 1.00f, 1.00f, 1.00f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"happy", {1.10f, 0.40f, 1.10f, 0.40f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"laughing", {1.15f, 0.25f, 1.15f, 0.25f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"funny", {1.05f, 0.35f, 1.05f, 0.35f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"loving", {1.00f, 0.45f, 1.00f, 0.45f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"confident", {0.95f, 0.70f, 0.95f, 0.70f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"delicious", {1.00f, 0.30f, 1.00f, 0.30f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"kissy", {0.85f, 0.50f, 0.85f, 0.50f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"cool", {1.20f, 0.35f, 1.20f, 0.35f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"sad", {1.00f, 0.70f, 1.00f, 0.70f,  0.00f, 0.35f, 0.00f, 0.35f}},
    {"crying", {1.00f, 0.80f, 1.00f, 0.80f,  0.00f, 0.40f, 0.00f, 0.40f}},
    {"angry", {1.10f, 0.50f, 1.10f, 0.50f,  0.00f, 0.20f, 0.00f, 0.20f}},
    {"surprised", {1.20f, 1.25f, 1.20f, 1.25f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"shocked", {1.30f, 1.35f, 1.30f, 1.35f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"thinking", {0.80f, 0.70f, 1.10f, 1.05f,  0.25f, -0.30f, 0.25f, -0.30f}},
    {"confused", {0.85f, 0.80f, 1.10f, 1.10f,  -0.25f, 0.00f, 0.30f, 0.00f}},
    {"embarrassed", {0.90f, 0.60f, 0.90f, 0.60f,  0.30f, 0.00f, 0.30f, 0.00f}},
    {"sleepy", {1.00f, 0.15f, 1.00f, 0.15f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"winking", {1.00f, 0.06f, 1.00f, 1.00f,  0.00f, 0.00f, 0.00f, 0.00f}},
    {"silly", {1.10f, 1.10f, 0.85f, 0.06f,  -0.20f, 0.20f, 0.00f, 0.00f}},
    {"excited", {1.08f, 1.10f, 1.08f, 1.10f, 0, 0, 0, 0}},
    {"curious", {0.90f, 0.92f, 1.05f, 1.08f, 0.35f, -0.35f, 0.35f, -0.35f}},
    {"worried", {0.95f, 0.78f, 0.95f, 0.78f, -0.25f, 0.15f, -0.25f, 0.15f}},
    {"scared", {1.05f, 1.08f, 1.05f, 1.08f, 0, 0, 0, 0}},
    {"tired", {1.00f, 0.35f, 1.00f, 0.40f, 0, 0.25f, 0, 0.25f}},
    {"sleeping", {1.00f, 0.06f, 1.00f, 0.06f, 0, 0, 0, 0}},
    {"bored", {1.00f, 0.50f, 1.00f, 0.50f, -0.40f, 0, -0.40f, 0}},
    {"dizzy", {1.00f, 1.00f, 1.00f, 1.00f, 0, 0, 0, 0}},
    {"proud", {1.02f, 0.65f, 0.95f, 0.78f, 0.25f, -0.10f, 0.25f, -0.10f}},
    {"shy", {0.88f, 0.72f, 0.88f, 0.72f, 0.40f, 0.35f, 0.40f, 0.35f}},
    {"frustrated", {1.05f, 0.42f, 1.05f, 0.42f, 0, 0.20f, 0, 0.20f}},
    {"focused", {0.95f, 0.80f, 0.95f, 0.80f, 0, 0, 0, 0}},
};

static const char* CanonicalEmotion(const char* emotion) {
    static const struct { const char* alias; const char* name; } aliases[] = {
        {"love", "loving"}, {"smile", "happy"}, {"laugh", "laughing"},
        {"wink", "winking"}, {"sleep", "sleeping"}, {"fear", "scared"},
        {"confusion", "confused"}, {"anger", "angry"}, {"sadness", "sad"},
        {"disgusted", "frustrated"}, {"surprise", "surprised"},
    };
    for (const auto& item : aliases) if (!strcmp(emotion, item.alias)) return item.name;
    return emotion;
}

static EyeParams GetEyeParams(const char* emotion, bool single_eye) {
    if (emotion) {
        for (const auto& e : kExpressionTable) {
            if (strcmp(e.name, emotion) == 0) {
                auto p = e.p;
                const bool happy = !strcmp(emotion, "happy");
                if (single_eye && happy) {
                    EyeParams subtle_smile = {1, 1, 1, 1, 0, 0, 0, 0};
                    subtle_smile.lower_lid_raise = kSingleSmileLidRaise;
                    return subtle_smile;
                }
                if (!strcmp(emotion, "surprised") || !strcmp(emotion, "shocked")) p.dilation = 1.45f;
                else if (!strcmp(emotion, "loving") || happy) p.dilation = 1.20f;
                else if (!strcmp(emotion, "angry") || !strcmp(emotion, "cool")) p.dilation = 0.70f;
                else if (!strcmp(emotion, "sleepy")) p.dilation = 0.85f;
                if (happy || !strcmp(emotion, "laughing") ||
                    !strcmp(emotion, "delicious") || !strcmp(emotion, "funny")) {
                    p.smile = 1.0f;
                }
                if (!strcmp(emotion, "loving")) p.lh = p.rh = 0.95f;
                if (!strcmp(emotion, "kissy")) { p.lh = p.rh = 0.80f; p.dilation = 1.15f; }
                if (!strcmp(emotion, "shocked") || !strcmp(emotion, "scared")) p.dilation = 0.65f;
                if (!strcmp(emotion, "focused")) p.dilation = 0.60f;
                if (!strcmp(emotion, "angry") || !strcmp(emotion, "frustrated")) p.lid_tilt = 1.0f;
                if (!strcmp(emotion, "sad") || !strcmp(emotion, "crying") || !strcmp(emotion, "worried")) p.lid_tilt = -0.7f;
                if (!strcmp(emotion, "confident") || !strcmp(emotion, "proud")) p.lid_tilt = 0.45f;
                return p;
            }
        }
    }
    return {1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
}


OneGEyeDisplay::OneGEyeDisplay(
    esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
    int width, int height, int offset_x, int offset_y,
    bool mirror_x, bool mirror_y, bool swap_xy, bool single_eye)
    : OneGLcdDisplay(panel_io, panel, width, height, offset_x, offset_y,
                     mirror_x, mirror_y, swap_xy), single_eye_(single_eye) {
    show_idle_clock_ = false;
    chat_text_enabled_ = Settings("material_eye").GetBool("chat_text", true);
    const int ds = std::min(width_, height_);
    // 单眼略横向展开，减少睁眼时上下两侧的留白。
    eye_w_ = ds * (single_eye_ ? 84 : 36) / 100;
    eye_h_ = ds * (single_eye_ ? 74 : 43) / 100;
    pupil_w_ = ds * (single_eye_ ? 26 : 12) / 100;
    pupil_h_ = ds * (single_eye_ ? 57 : 30) / 100;
    eye_gap_ = single_eye_ ? 0 : ds * 10 / 100;
    CreateFace();
    ESP_LOGI(TAG, "Vector eyes ready (%dx%d, %s)", width_, height_,
             single_eye_ ? "single" : "dual");
}

OneGEyeDisplay::~OneGEyeDisplay() {
    DisplayLockGuard lock(this);
    one_g::CancelFaceStatusSound(status_sound_token_);
    if (status_timeout_timer_) {
        lv_timer_delete(status_timeout_timer_);
        status_timeout_timer_ = nullptr;
    }
    if (animation_timer_) lv_timer_delete(animation_timer_);
    if (blink_timer_) lv_timer_delete(blink_timer_);
    if (pupil_drift_timer_) lv_timer_delete(pupil_drift_timer_);
    if (message_timeout_timer_) lv_timer_delete(message_timeout_timer_);
    if (notification_timeout_timer_) lv_timer_delete(notification_timeout_timer_);
    if (charging_box_) lv_obj_delete(charging_box_);
    if (notification_box_) lv_obj_delete(notification_box_);
    if (overlay_box_) lv_obj_delete(overlay_box_);
    if (face_status_box_) lv_obj_delete(face_status_box_);
    if (eye_container_) lv_obj_delete(eye_container_);
}

void OneGEyeDisplay::CreateEye(lv_obj_t*& eye, lv_obj_t*& pupil,
                              lv_obj_t*& highlight, lv_obj_t*& glint,
                              lv_obj_t*& smile_line) {
    eye = lv_obj_create(eye_container_);
    lv_obj_remove_style_all(eye);
    lv_obj_remove_flag(eye, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(eye, lv_color_hex(single_eye_ ? 0xF0F5F1 : 0xF1FFF9), 0);
    lv_obj_set_style_bg_grad_color(eye, lv_color_hex(single_eye_ ? 0xBACAC4 : 0x78BDAE), 0);
    lv_obj_set_style_bg_grad_dir(eye, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(eye, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(eye, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_color(eye, lv_color_hex(0x365E57), 0);
    lv_obj_set_style_border_width(eye, 2, 0);
    // 眨眼时统一裁切虹膜、瞳孔和高光。
    lv_obj_set_style_clip_corner(eye, true, 0);

    if (single_eye_) {
        single_iris_ = lv_obj_create(eye);
        lv_obj_remove_style_all(single_iris_);
        lv_obj_remove_flag(single_iris_, LV_OBJ_FLAG_SCROLLABLE);
        const int iris_size = std::min(width_, height_) * 68 / 100;
        lv_obj_set_size(single_iris_, iris_size, iris_size);
        lv_obj_set_style_radius(single_iris_, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(single_iris_, lv_color_hex(0x2A6E68), 0);
        lv_obj_set_style_bg_grad_color(single_iris_, lv_color_hex(0x73C4A8), 0);
        lv_obj_set_style_bg_grad_dir(single_iris_, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_opa(single_iris_, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(single_iris_, lv_color_hex(0x376D62), 0);
        lv_obj_set_style_border_width(single_iris_, 2, 0);

        single_smile_pupil_ = lv_line_create(eye);
        lv_obj_remove_style_all(single_smile_pupil_);
        lv_obj_set_style_line_color(single_smile_pupil_, lv_color_hex(0x0B2028), 0);
        lv_obj_set_style_line_width(single_smile_pupil_, pupil_h_ * 12 / 100, 0);
        lv_obj_set_style_line_rounded(single_smile_pupil_, true, 0);
        lv_obj_add_flag(single_smile_pupil_, LV_OBJ_FLAG_HIDDEN);
    }

    pupil = lv_obj_create(eye);
    lv_obj_remove_style_all(pupil);
    lv_obj_remove_flag(pupil, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(pupil, lv_color_hex(0x07131A), 0);
    lv_obj_set_style_bg_grad_color(pupil, lv_color_hex(0x152D35), 0);
    lv_obj_set_style_bg_grad_dir(pupil, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(pupil, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(pupil, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_color(pupil, lv_color_hex(0x3F8276), 0);
    lv_obj_set_style_border_width(pupil, 1, 0);
    lv_obj_set_style_clip_corner(pupil, true, 0);

    // 高光是瞳孔子对象，X/Y 移动及眼型变化始终同步，无独立漂移动画。
    highlight = lv_obj_create(pupil);
    glint = lv_obj_create(pupil);
    for (auto* spot : {highlight, glint}) {
        lv_obj_remove_style_all(spot);
        lv_obj_remove_flag(spot, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_color(spot, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(spot, spot == highlight ? LV_OPA_90 : LV_OPA_60, 0);
        lv_obj_set_style_radius(spot, LV_RADIUS_CIRCLE, 0);
    }
    // 用圆头弧线绘制真正的笑眼；与普通眼型平滑交替。
    smile_line = lv_line_create(eye_container_);
    lv_obj_remove_style_all(smile_line);
    lv_obj_set_style_line_color(smile_line, lv_color_hex(0xDDF9ED), 0);
    lv_obj_set_style_line_width(smile_line, std::max(3, eye_h_ / 12), 0);
    lv_obj_set_style_line_rounded(smile_line, true, 0);

}

void OneGEyeDisplay::CreateFace() {
    DisplayLockGuard lock(this);
    auto* screen = lv_screen_active();
    if (container_) lv_obj_add_flag(container_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

    // 容器覆盖显示区，惊讶时放大眼睛不会被旧的小容器截断。
    eye_container_ = lv_obj_create(screen);
    lv_obj_remove_style_all(eye_container_);
    lv_obj_remove_flag(eye_container_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(eye_container_, width_, height_);
    lv_obj_center(eye_container_);
    CreateEye(left_eye_, left_pupil_, left_highlight_, left_glint_, left_smile_line_);
    if (!single_eye_) CreateEye(right_eye_, right_pupil_, right_highlight_, right_glint_, right_smile_line_);

    // The base status bar belongs to the hidden standard UI. Keep state text
    // on the face layer, independently of timed conversation messages.
    const int ds = std::min(width_, height_);
    face_status_box_ = lv_obj_create(screen);
    lv_obj_remove_style_all(face_status_box_);
    lv_obj_set_size(face_status_box_, ds * 3 / 4, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(face_status_box_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(face_status_box_, LV_OPA_70, 0);
    lv_obj_set_style_radius(face_status_box_, 10, 0);
    lv_obj_set_style_pad_hor(face_status_box_, 6, 0);
    lv_obj_set_style_pad_ver(face_status_box_, 4, 0);
    lv_obj_remove_flag(face_status_box_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(face_status_box_, LV_ALIGN_BOTTOM_MID, 0, -ds / 8);
    lv_obj_add_flag(face_status_box_, LV_OBJ_FLAG_HIDDEN);

    face_status_label_ = lv_label_create(face_status_box_);
    lv_obj_remove_style_all(face_status_label_);
    lv_obj_set_width(face_status_label_, ds * 3 / 4 - 12);
    lv_label_set_long_mode(face_status_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(face_status_label_, &BUILTIN_TEXT_FONT, 0);
    lv_obj_set_style_text_color(face_status_label_, lv_color_white(), 0);
    lv_obj_set_style_text_align(face_status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(face_status_label_, "");
    lv_obj_center(face_status_label_);

    overlay_box_ = lv_obj_create(screen);
    lv_obj_remove_style_all(overlay_box_);
    lv_obj_set_size(overlay_box_, width_ - 20, LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(overlay_box_, height_ * 2 / 3, 0);
    lv_obj_set_style_bg_color(overlay_box_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(overlay_box_, LV_OPA_50, 0);
    lv_obj_set_style_radius(overlay_box_, 10, 0);
    lv_obj_set_style_pad_hor(overlay_box_, 8, 0);
    lv_obj_set_style_pad_ver(overlay_box_, 6, 0);
    lv_obj_set_style_clip_corner(overlay_box_, true, 0);
    lv_obj_set_scrollbar_mode(overlay_box_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(overlay_box_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(overlay_box_);
    lv_obj_add_flag(overlay_box_, LV_OBJ_FLAG_HIDDEN);
    overlay_label_ = lv_label_create(overlay_box_);
    lv_obj_remove_style_all(overlay_label_);
    lv_obj_set_width(overlay_label_, width_ - 36);
    lv_label_set_long_mode(overlay_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(overlay_label_, lv_color_white(), 0);
    lv_obj_set_style_text_opa(overlay_label_, LV_OPA_90, 0);
    lv_obj_set_style_text_align(overlay_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(overlay_label_, &BUILTIN_TEXT_FONT, 0);
    lv_obj_center(overlay_label_);
    lv_label_set_text(overlay_label_, "");

    notification_box_ = lv_obj_create(screen);
    lv_obj_remove_style_all(notification_box_);
    lv_obj_set_size(notification_box_, width_ - 20, LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(notification_box_, height_ * 2 / 3, 0);
    lv_obj_set_style_bg_color(notification_box_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(notification_box_, LV_OPA_70, 0);
    lv_obj_set_style_radius(notification_box_, 10, 0);
    lv_obj_set_style_pad_hor(notification_box_, 8, 0);
    lv_obj_set_style_pad_ver(notification_box_, 6, 0);
    lv_obj_remove_flag(notification_box_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(notification_box_);
    lv_obj_add_flag(notification_box_, LV_OBJ_FLAG_HIDDEN);

    notification_label_ = lv_label_create(notification_box_);
    lv_obj_remove_style_all(notification_label_);
    lv_obj_set_width(notification_label_, width_ - 36);
    lv_label_set_long_mode(notification_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(notification_label_, lv_color_white(), 0);
    lv_obj_set_style_text_align(notification_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(notification_label_, &BUILTIN_TEXT_FONT, 0);
    lv_label_set_text(notification_label_, "");
    lv_obj_center(notification_label_);

    charging_box_ = lv_obj_create(screen);
    lv_obj_remove_style_all(charging_box_);
    lv_obj_remove_flag(charging_box_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(charging_box_, ds * 3 / 4, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(charging_box_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(charging_box_, LV_OPA_50, 0);
    lv_obj_set_style_radius(charging_box_, 10, 0);
    lv_obj_set_style_pad_hor(charging_box_, 6, 0);
    lv_obj_set_style_pad_ver(charging_box_, 4, 0);
    lv_obj_align(charging_box_, LV_ALIGN_TOP_MID, 0, ds / 8);
    lv_obj_add_flag(charging_box_, LV_OBJ_FLAG_HIDDEN);
    charging_label_ = lv_label_create(charging_box_);
    lv_obj_remove_style_all(charging_label_);
    lv_obj_set_width(charging_label_, ds * 3 / 4 - 12);
    lv_label_set_long_mode(charging_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(charging_label_, &BUILTIN_TEXT_FONT, 0);
    lv_obj_set_style_text_color(charging_label_, lv_color_hex(0x80E8A0), 0);
    lv_obj_set_style_text_align(charging_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(charging_label_, "");
    lv_obj_center(charging_label_);

    CreateDetails(left_eye_, left_details_);
    if (right_eye_) CreateDetails(right_eye_, right_details_);
    if (single_eye_) {
        single_lower_lid_ = lv_line_create(left_eye_);
        lv_obj_remove_style_all(single_lower_lid_);
        lv_obj_set_style_line_color(single_lower_lid_, lv_color_black(), 0);
        lv_obj_set_style_line_rounded(single_lower_lid_, true, 0);
        lv_obj_add_flag(single_lower_lid_, LV_OBJ_FLAG_HIDDEN);
    }
    // 装饰在眼睛层内，字幕和充电状态继续位于最上方。
    RenderEyes(1.0f);
    last_frame_tick_ = lv_tick_get();
    animation_timer_ = lv_timer_create(AnimationTimerCb, 33, this);
    blink_timer_ = lv_timer_create(BlinkTimerCb, 2400 + esp_random() % 2800, this);
    pupil_drift_timer_ = lv_timer_create(PupilDriftCb, 1000 + esp_random() % 1600, this);
}

void OneGEyeDisplay::RenderEye(lv_obj_t* eye, lv_obj_t* pupil,
                              lv_obj_t* highlight, lv_obj_t* glint,
                              lv_obj_t* smile_line, lv_point_precise_t* smile_points,
                              float w, float h, float dx, float dy,
                              int center_x, float openness) {
    const int ds = std::min(width_, height_);
    const int max_w = single_eye_ ? ds * 94 / 100 : eye_w_ + eye_gap_ / 2;
    const int max_h = ds * (single_eye_ ? 94 : 88) / 100;
    const int ew = std::clamp(static_cast<int>(std::lround(eye_w_ * w)), 8, max_w);
    const int open_h = std::clamp(static_cast<int>(std::lround(eye_h_ * h)), 3, max_h);
    const float lower_lid_rise = open_h * cur_params_.lower_lid_raise;
    const float edge_rise = lower_lid_rise / 3.0f;
    const int eh = std::max(3, static_cast<int>(std::lround((open_h - edge_rise) * openness)));
    const int lid_offset = std::lround(edge_rise * openness / 2);
    const float breath = std::sin((lv_tick_get() % 5000) * 6.2831853f / 5000);
    const int pw = std::clamp(static_cast<int>(std::lround(pupil_w_ * cur_params_.dilation *
                                      (1.0f + 0.025f * breath))), 6, ew * 2 / 3);
    // 微笑时从下端收短竖瞳，让圆弧露在抬起的下眼睑上方。
    const int pupil_trim = std::lround(lower_lid_rise * 0.75f);
    const int ph = pupil_h_ - pupil_trim;
    const int pupil_lift = pupil_trim / 2;
    lv_obj_set_size(eye, ew, eh);
    lv_obj_align(eye, LV_ALIGN_CENTER, center_x, -lid_offset);
    lv_obj_set_size(pupil, pw, ph);

    // 视线先归一化再限幅；眼睑闭合只裁切，不反转 Y 偏移、不挤压瞳孔。
    const int range_x = std::max(0, (ew - pw) / 2 - 3);
    const int range_y = std::max(0, (eye_h_ - pupil_h_) / 2 - 3);
    const int px = std::lround(std::clamp(dx + gaze_x_, -0.75f, 0.75f) * range_x);
    // 下眼睑抬起时补偿裁切区域偏移，视线位置保持连续。
    const int py = std::lround(std::clamp(dy + gaze_y_, -0.65f, 0.65f) * range_y) + lid_offset;
    if (single_iris_) lv_obj_align(single_iris_, LV_ALIGN_CENTER, px, py);
    lv_obj_align(pupil, LV_ALIGN_CENTER, px, py - pupil_lift);
    const int shine = std::max(3, pw * 32 / 100);
    lv_obj_set_size(highlight, shine, shine * 5 / 4);
    lv_obj_align(highlight, LV_ALIGN_CENTER, -pw / 6, -pupil_h_ / 4 + pupil_lift);
    const int tiny = std::max(2, shine / 2);
    lv_obj_set_size(glint, tiny, tiny);
    lv_obj_align(glint, LV_ALIGN_CENTER, pw / 5, ph / 5);
    auto& details = eye == left_eye_ ? left_details_ : right_details_;
    RenderDetails(eye, pupil, details, center_x, ew, eh, px, py);
    if (single_smile_pupil_) RenderSingleSmilePupil(pupil, px, py);
    RenderSingleLowerLid(ew, eh, std::lround((lower_lid_rise - edge_rise) * openness));
    const float smile = std::clamp(cur_params_.smile, 0.0f, 1.0f);
    lv_obj_set_style_opa(eye, static_cast<lv_opa_t>(std::lround((1.0f - smile) * 255)), 0);
    for (int i = 0; i < 17; ++i) {
        const float x = (i - 8) / 8.0f;
        smile_points[i].x = i * (ew - 8) / 16;
        smile_points[i].y = std::lround(x * x * eh * 0.6f);
    }
    lv_line_set_points(smile_line, smile_points, 17);
    lv_obj_align(smile_line, LV_ALIGN_CENTER, center_x, 0);
    lv_obj_set_style_opa(smile_line, static_cast<lv_opa_t>(std::lround(smile * 255)), 0);

}

void OneGEyeDisplay::RenderSingleSmilePupil(lv_obj_t* pupil, int x, int y) {
    const float smile = symbol_ == CatEyeSymbol::None
        ? std::clamp(cur_params_.lower_lid_raise / kSingleSmileLidRaise, 0.0f, 1.0f)
        : 0.0f;
    const auto opacity = static_cast<lv_opa_t>(std::lround(smile * LV_OPA_COVER));
    // 保留竖瞳的高光子对象，只将底色和描边过渡到微笑弧线。
    lv_obj_set_style_bg_opa(pupil, LV_OPA_COVER - opacity, 0);
    lv_obj_set_style_border_opa(pupil, LV_OPA_COVER - opacity, 0);
    if (opacity == LV_OPA_TRANSP) {
        lv_obj_add_flag(single_smile_pupil_, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    const int span = eye_w_ * 52 / 100;
    const int depth = pupil_h_ * 18 / 100;
    const int segments = std::size(single_smile_pupil_points_) - 1;
    for (int i = 0; i <= segments; ++i) {
        const float u = 2.0f * i / segments - 1.0f;
        single_smile_pupil_points_[i].x = i * span / segments;
        single_smile_pupil_points_[i].y = std::lround(depth * u * u);
    }
    lv_line_set_points(single_smile_pupil_, single_smile_pupil_points_, segments + 1);
    lv_obj_align(single_smile_pupil_, LV_ALIGN_CENTER, x, y + pupil_h_ / 14);
    lv_obj_set_style_line_opa(single_smile_pupil_, opacity, 0);
    lv_obj_remove_flag(single_smile_pupil_, LV_OBJ_FLAG_HIDDEN);
}

void OneGEyeDisplay::RenderSingleLowerLid(int width, int height, int bend) {
    if (!single_lower_lid_) return;
    if (bend == 0) {
        lv_obj_add_flag(single_lower_lid_, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    const int segments = std::size(single_lower_lid_points_) - 1;
    for (int i = 0; i <= segments; ++i) {
        const float x = 2.0f * i / segments - 1.0f;
        single_lower_lid_points_[i].x = i * (width - 1) / segments;
        single_lower_lid_points_[i].y = std::lround(bend * x * x);
    }
    // 描边主体位于开口下方，只有上沿进入眼型，形成弯曲的下眼睑。
    const int half_stroke = bend + 2;
    lv_line_set_points(single_lower_lid_, single_lower_lid_points_, segments + 1);
    lv_obj_set_style_line_width(single_lower_lid_, half_stroke * 2, 0);
    lv_obj_align(single_lower_lid_, LV_ALIGN_TOP_LEFT, 0, height + half_stroke - bend);
    lv_obj_remove_flag(single_lower_lid_, LV_OBJ_FLAG_HIDDEN);
}

void OneGEyeDisplay::CreateDetails(lv_obj_t* eye, CatEyeDetails& d) {
    d.symbol = lv_line_create(eye);
    d.lid = lv_line_create(eye);
    for (auto* line : {d.symbol, d.lid}) {
        lv_obj_remove_style_all(line);
        lv_obj_set_style_line_rounded(line, true, 0);
    }
    lv_obj_set_style_line_color(d.lid, lv_color_black(), 0);
    d.accent = lv_obj_create(eye_container_);
    lv_obj_remove_style_all(d.accent);
    lv_obj_remove_flag(d.accent, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(d.accent, LV_RADIUS_CIRCLE, 0);
    d.hint_label = lv_label_create(eye_container_);
    lv_obj_remove_style_all(d.hint_label);
    lv_obj_set_style_text_font(d.hint_label, &BUILTIN_TEXT_FONT, 0);
    lv_obj_set_style_text_color(d.hint_label, lv_color_hex(0xB0D9EA), 0);
    lv_label_set_text(d.hint_label, "z");
}

void OneGEyeDisplay::RenderDetails(lv_obj_t* eye, lv_obj_t* pupil, CatEyeDetails& d,
                                  int center_x, int ew, int eh, int px, int py) {
    const int ds = std::min(width_, height_);
    const float phase = (lv_tick_get() % 1800) / 1800.0f;
    auto visible = [](lv_obj_t* obj, bool show) {
        if (show) lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    };
    visible(pupil, symbol_ == CatEyeSymbol::None);
    visible(d.symbol, symbol_ != CatEyeSymbol::None);
    if (symbol_ != CatEyeSymbol::None) {
        const int size = std::max(12, std::min(ew * 3 / 5, pupil_h_ * 3 / 4));
        const float r = size / 2.0f;
        int count = 0;
        uint32_t color = 0xFF7DAA;
        if (symbol_ == CatEyeSymbol::Heart) {
            count = 65;
            for (int i = 0; i < count; ++i) {
                const float t = i * 6.2831853f / (count - 1);
                const float sn = std::sin(t);
                d.symbol_points[i].x = std::lround(r + r * sn * sn * sn);
                d.symbol_points[i].y = std::lround((17 - (13 * std::cos(t) - 5 * std::cos(2*t) -
                    2 * std::cos(3*t) - std::cos(4*t))) * size / 30.0f);
            }
        } else if (symbol_ == CatEyeSymbol::Star) {
            color = 0xFFCD55; count = 11;
            for (int i = 0; i < count; ++i) {
                const float t = i * 3.14159265f / 5 - 1.5707963f;
                const float radius = i % 2 ? r * 0.43f : r;
                d.symbol_points[i].x = std::lround(r + radius * std::cos(t));
                d.symbol_points[i].y = std::lround(r + radius * std::sin(t));
            }
        } else {
            color = 0x456A80; count = 65;
            for (int i = 0; i < count; ++i) {
                const float radius = r * i / 64;
                const float t = i * 6.2831853f / 24 + phase * 6.2831853f;
                d.symbol_points[i].x = std::lround(r + radius * std::cos(t));
                d.symbol_points[i].y = std::lround(r + radius * std::sin(t));
            }
        }
        lv_obj_set_style_line_color(d.symbol, lv_color_hex(color), 0);
        lv_obj_set_style_line_width(d.symbol, std::max(2, size / 12), 0);
        lv_line_set_points(d.symbol, d.symbol_points, count);
        lv_obj_align(d.symbol, LV_ALIGN_CENTER, px, py);
    }
    // 镜像斜眼睑，让生气、委屈与自信具有不同的眼神。
    const float tilt = cur_params_.lid_tilt * (eye == right_eye_ ? -1 : 1);
    const int slope = std::lround(eh * 0.35f * tilt);
    d.lid_points[0] = {0, std::max(0, -slope)};
    d.lid_points[1] = {ew, std::max(0, slope)};
    lv_line_set_points(d.lid, d.lid_points, 2);
    lv_obj_set_style_line_width(d.lid, std::max(2, eh / 3), 0);
    lv_obj_set_style_opa(d.lid, std::lround(std::min(1.0f, std::fabs(tilt) * 5.0f) * 255), 0);
    lv_obj_align(d.lid, LV_ALIGN_TOP_LEFT, 0, -eh / 10);

    visible(d.accent, accent_ == CatEyeAccent::Tears || accent_ == CatEyeAccent::Blush || accent_ == CatEyeAccent::Sweat);
    visible(d.hint_label, accent_ == CatEyeAccent::Sleep || accent_ == CatEyeAccent::Question || accent_ == CatEyeAccent::Thinking);
    lv_obj_set_style_text_color(d.hint_label,
        lv_color_hex(accent_ == CatEyeAccent::Sleep ? 0xB0D9EA : 0x263F55), 0);
    const int side = eye == right_eye_ ? -1 : 1;
    if (accent_ == CatEyeAccent::Blush) {
        lv_obj_set_size(d.accent, ew / 3, std::max(4, ds / 22));
        lv_obj_set_style_bg_color(d.accent, lv_color_hex(0xFF819F), 0);
        lv_obj_set_style_bg_opa(d.accent, LV_OPA_60, 0);
        lv_obj_align(d.accent, LV_ALIGN_CENTER, center_x + side * ew / 4, eh / 2 + ds / 20);
    } else if (accent_ == CatEyeAccent::Tears || accent_ == CatEyeAccent::Sweat) {
        const int drop = std::max(4, ds / (single_eye_ ? 16 : 24));
        lv_obj_set_size(d.accent, drop, drop * 2);
        lv_obj_set_style_bg_color(d.accent, lv_color_hex(0x68CAFF), 0);
        lv_obj_set_style_bg_opa(d.accent, static_cast<lv_opa_t>(220 * (1.0f - phase * 0.6f)), 0);
        const int y = accent_ == CatEyeAccent::Tears ? eh / 3 + phase * ds / 8 : -eh / 4 + phase * ds / 12;
        lv_obj_align(d.accent, LV_ALIGN_CENTER, center_x + side * ew / 3, std::min(y, ds / 2 - drop));
    } else if (accent_ == CatEyeAccent::Sleep) {
        lv_label_set_text(d.hint_label, phase < 0.5f ? "z" : "Z");
        lv_obj_align(d.hint_label, LV_ALIGN_CENTER, center_x + ew / 4, -ds / 8 - phase * ds / 10);
    }
    if (accent_ == CatEyeAccent::Question || accent_ == CatEyeAccent::Thinking) {
        lv_label_set_text(d.hint_label, accent_ == CatEyeAccent::Question ? "?" :
                          (phase < 0.33f ? "." : phase < 0.66f ? ".." : "..."));
        lv_obj_align(d.hint_label, LV_ALIGN_CENTER, center_x + ew / 3, -eh / 4);
    }
    // 眼内符号由父眼睑裁切，眼外泪滴/脸红在眨眼时仍可见。
}

void OneGEyeDisplay::RenderEyes(float openness) {
    const int center = single_eye_ ? 0 : (eye_w_ + eye_gap_) / 2;
    RenderEye(left_eye_, left_pupil_, left_highlight_, left_glint_, left_smile_line_, left_smile_points_,
              cur_params_.lw, cur_params_.lh, cur_params_.lpdx, cur_params_.lpdy, -center, openness);
    if (right_eye_) {
        RenderEye(right_eye_, right_pupil_, right_highlight_, right_glint_, right_smile_line_, right_smile_points_,
                  cur_params_.rw, cur_params_.rh, cur_params_.rpdx, cur_params_.rpdy, center, openness);
    }
}

void OneGEyeDisplay::AnimationTimerCb(lv_timer_t* timer) {
    auto* self = static_cast<OneGEyeDisplay*>(lv_timer_get_user_data(timer));
    const float dt = std::min<uint32_t>(lv_tick_elaps(self->last_frame_tick_), 100);
    self->last_frame_tick_ = lv_tick_get();
    const float pose_blend = 1.0f - std::exp(-dt / 110.0f);
    auto blend = [pose_blend](float& value, float target) {
        value += (target - value) * pose_blend;
        if (std::fabs(target - value) < 0.001f) value = target;
    };
    auto& p = self->cur_params_;
    const auto& t = self->target_params_;
    blend(p.lw, t.lw); blend(p.lh, t.lh); blend(p.rw, t.rw); blend(p.rh, t.rh);
    blend(p.lpdx, t.lpdx); blend(p.lpdy, t.lpdy); blend(p.rpdx, t.rpdx); blend(p.rpdy, t.rpdy);
    blend(p.dilation, t.dilation);
    blend(p.smile, t.smile);
    blend(p.lid_tilt, t.lid_tilt);
    blend(p.lower_lid_raise, t.lower_lid_raise);
    const float gaze_blend = 1.0f - std::exp(-dt / 75.0f);
    self->gaze_x_ += (self->target_gaze_x_ - self->gaze_x_) * gaze_blend;
    self->gaze_y_ += (self->target_gaze_y_ - self->gaze_y_) * gaze_blend;

    float openness = 1.0f;
    if (self->is_blinking_) {
        const uint32_t elapsed = lv_tick_elaps(self->blink_start_tick_);
        const uint32_t close = self->slow_blink_ ? 280 : 85;
        const uint32_t hold = self->slow_blink_ ? 120 : 35;
        const uint32_t open = self->slow_blink_ ? 420 : 180;
        if (elapsed < close) openness = 1.0f - SmoothStep(float(elapsed) / close);
        else if (elapsed < close + hold) openness = 0.0f;
        else if (elapsed < close + hold + open) openness = SmoothStep(float(elapsed - close - hold) / open);
        else self->is_blinking_ = false;
    }
    self->RenderEyes(openness);
}

void OneGEyeDisplay::StartBlink(bool slow) {
    if (is_blinking_) return;
    slow_blink_ = slow;
    is_blinking_ = true;
    blink_start_tick_ = lv_tick_get();
}

void OneGEyeDisplay::BlinkTimerCb(lv_timer_t* timer) {
    auto* self = static_cast<OneGEyeDisplay*>(lv_timer_get_user_data(timer));
    if (self->is_blinking_) return;
    self->StartBlink(self->relaxed_ || ++self->blink_count_ % 4 == 0);
    lv_timer_set_period(timer, 2400 + esp_random() % 3200);
}

void OneGEyeDisplay::PupilDriftCb(lv_timer_t* timer) {
    auto* self = static_cast<OneGEyeDisplay*>(lv_timer_get_user_data(timer));
    // 先注视，再快速而柔和地转向；两眼共享同一目标，避免各自动画造成斗鸡眼。
    if (self->is_blinking_) return;
    if (esp_random() % 4 == 0) {
        self->target_gaze_x_ = self->target_gaze_y_ = 0;
    } else {
        const float scale = self->relaxed_ ? 0.35f : 1.0f;
        self->target_gaze_x_ = (static_cast<int>(esp_random() % 101) - 50) / 100.0f * scale;
        self->target_gaze_y_ = (static_cast<int>(esp_random() % 71) - 35) / 100.0f * scale;
    }
    lv_timer_set_period(timer, 1100 + esp_random() % 2400);
}

void OneGEyeDisplay::SetTheme(Theme* theme) {
    SpiLcdDisplay::SetTheme(theme);
    DisplayLockGuard lock(this);
    if (overlay_label_ && theme) {
        auto* font = static_cast<LvglTheme*>(theme)->text_font()->font();
        if (font) {
            lv_obj_set_style_text_font(overlay_label_, font, 0);
            lv_obj_set_style_text_font(face_status_label_, font, 0);
        }
    }
    if (container_) lv_obj_add_flag(container_, LV_OBJ_FLAG_HIDDEN);
    UpdateStatusVisibility();
}

void OneGEyeDisplay::SetEmotion(const char* emotion) {
    if (!emotion) return;
    DisplayLockGuard lock(this);
    emotion = CanonicalEmotion(emotion);
    target_params_ = GetEyeParams(emotion, single_eye_);
    symbol_ = CatEyeSymbol::None;
    accent_ = CatEyeAccent::None;
    if (!strcmp(emotion, "loving") || !strcmp(emotion, "kissy")) symbol_ = CatEyeSymbol::Heart;
    else if (!strcmp(emotion, "excited")) symbol_ = CatEyeSymbol::Star;
    else if (!strcmp(emotion, "dizzy")) symbol_ = CatEyeSymbol::Spiral;
    if (!strcmp(emotion, "crying") || !strcmp(emotion, "funny")) accent_ = CatEyeAccent::Tears;
    else if (!strcmp(emotion, "embarrassed") || !strcmp(emotion, "shy") || !strcmp(emotion, "kissy")) accent_ = CatEyeAccent::Blush;
    else if (!strcmp(emotion, "worried") || !strcmp(emotion, "scared") || !strcmp(emotion, "shocked")) accent_ = CatEyeAccent::Sweat;
    else if (!strcmp(emotion, "sleepy") || !strcmp(emotion, "sleeping") || !strcmp(emotion, "tired")) accent_ = CatEyeAccent::Sleep;
    else if (!strcmp(emotion, "confused") || !strcmp(emotion, "curious")) accent_ = CatEyeAccent::Question;
    else if (!strcmp(emotion, "thinking")) accent_ = CatEyeAccent::Thinking;
    relaxed_ = accent_ == CatEyeAccent::Sleep || !strcmp(emotion, "sleepy") || !strcmp(emotion, "relaxed") || !strcmp(emotion, "loving");
    // 表情切换期间由同一个逐帧更新器接管，不与旧的眨眼高度动画争抢对象。
    target_gaze_x_ = target_gaze_y_ = 0;
    ShowFace();
}

void OneGEyeDisplay::SetChargingStatus(bool connected, bool charging, int level) {
    DisplayLockGuard lock(this);
    if (!connected) {
        lv_obj_add_flag(charging_box_, LV_OBJ_FLAG_HIDDEN);
        charging_text_.clear();
        return;
    }
    char text[64];
    std::snprintf(text, sizeof(text), "%s %d%%", charging ? "充电" : "接电", std::clamp(level, 0, 100));
    if (charging_text_ != text) {
        charging_text_ = text;
        lv_label_set_text(charging_label_, text);
    }
    lv_obj_remove_flag(charging_box_, LV_OBJ_FLAG_HIDDEN);
}

void OneGEyeDisplay::SetStatus(const char* status) {
    DisplayLockGuard lock(this);
    if (!face_status_label_) return;
    const char* text = status ? status : "";
    // Repeated updates to the same state must neither extend its display time
    // nor bring back an expired badge or replay its cue.
    if (std::strcmp(lv_label_get_text(face_status_label_), text) == 0) return;
    if (status_timeout_timer_) {
        lv_timer_delete(status_timeout_timer_);
        status_timeout_timer_ = nullptr;
    }
    one_g::CancelFaceStatusSound(status_sound_token_);
    status_started_ = false;
    status_expired_ = false;
    lv_label_set_text(face_status_label_, text);
    one_g::StyleFaceStatus(face_status_box_, face_status_label_, text);
    last_status_update_time_ = std::chrono::system_clock::now();
    UpdateStatusVisibility();
}

void OneGEyeDisplay::StatusTimeoutCb(lv_timer_t* timer) {
    auto* self = static_cast<OneGEyeDisplay*>(lv_timer_get_user_data(timer));
    if (self->status_timeout_timer_ != timer) return;
    self->status_timeout_timer_ = nullptr;
    self->status_expired_ = true;
    one_g::CancelFaceStatusSound(self->status_sound_token_);
    self->UpdateStatusVisibility();
}

void OneGEyeDisplay::UpdateStatusVisibility() {
    if (!face_status_box_ || !face_status_label_) return;
    // Ordinary subtitles must not obscure listening/standby. Critical messages
    // and temporary notifications still take priority over the status badge.
    const bool notification_visible = notification_box_ &&
        !lv_obj_has_flag(notification_box_, LV_OBJ_FLAG_HIDDEN);
    const char* status = lv_label_get_text(face_status_label_);
    const bool show_status = !persistent_message_active_ && !notification_visible &&
        !status_expired_ && status[0] != '\0';
    if (show_status) {
        lv_obj_remove_flag(face_status_box_, LV_OBJ_FLAG_HIDDEN);
        // Start only when the badge is actually visible. Once started, its
        // deadline keeps running while notifications temporarily cover it.
        if (!status_started_ && one_g::IsTransientFaceStatus(status)) {
            status_started_ = true;
            status_timeout_timer_ = lv_timer_create(StatusTimeoutCb,
                                                    one_g::kFaceStatusDisplayMs, this);
            lv_timer_set_repeat_count(status_timeout_timer_, 1);
            status_sound_token_ = std::make_shared<std::atomic<bool>>(true);
            one_g::QueueFaceStatusSound(status, status_sound_token_);
        }
    } else {
        lv_obj_add_flag(face_status_box_, LV_OBJ_FLAG_HIDDEN);
    }
    one_g::LayoutFaceMessage(overlay_box_, overlay_label_, face_status_box_,
                            width_, height_, show_status);
}

void OneGEyeDisplay::SetChatTextEnabled(bool enabled) {
    DisplayLockGuard lock(this);
    if (chat_text_enabled_ == enabled) {
        return;
    }
    chat_text_enabled_ = enabled;
    if (!enabled && !persistent_message_active_) {
        if (message_timeout_timer_) {
            lv_timer_delete(message_timeout_timer_);
            message_timeout_timer_ = nullptr;
        }
        if (overlay_label_) {
            lv_label_set_text(overlay_label_, "");
        }
        HideMessageShowFace();
    }
    Settings("material_eye", true).SetBool("chat_text", enabled);
}

bool OneGEyeDisplay::IsChatTextEnabled() {
    DisplayLockGuard lock(this);
    return chat_text_enabled_;
}

void OneGEyeDisplay::SetChatMessage(const char* role, const char* content) {
    DisplayLockGuard lock(this);
    if (!overlay_label_ || !overlay_box_) return;

    const bool is_activation = role && std::strcmp(role, "activation") == 0;
    const bool is_persistent = is_activation ||
                               (role && std::strcmp(role, "wifi_config") == 0);
    // 空内容则隐藏
    if (!content || strlen(content) == 0) {
        persistent_message_active_ = false;
        activation_message_active_ = false;
        if (message_timeout_timer_) {
            lv_timer_delete(message_timeout_timer_);
            message_timeout_timer_ = nullptr;
        }
        lv_obj_add_flag(overlay_box_, LV_OBJ_FLAG_HIDDEN);
        UpdateStatusVisibility();
        return;
    }

    // Keep activation/configuration text on screen until the application
    // leaves that state. Other messages must not replace it in the meantime.
    if ((activation_message_active_ && !is_activation) ||
        (persistent_message_active_ && !is_persistent)) {
        return;
    }
    if (!chat_text_enabled_ && !is_persistent) {
        return;
    }
    persistent_message_active_ = is_persistent;
    activation_message_active_ = is_activation;
    if (is_persistent && message_timeout_timer_) {
        lv_timer_delete(message_timeout_timer_);
        message_timeout_timer_ = nullptr;
    }
    if (is_persistent && notification_timeout_timer_) {
        lv_timer_delete(notification_timeout_timer_);
        notification_timeout_timer_ = nullptr;
    }
    if (is_persistent && notification_box_) {
        lv_obj_add_flag(notification_box_, LV_OBJ_FLAG_HIDDEN);
    }

    // 直接显示完整文字, 由LVGL自动换行+容器max_height裁剪
    lv_label_set_text(overlay_label_, content);
    lv_obj_update_layout(overlay_box_);

    // 显示浮层
    lv_obj_remove_flag(overlay_box_, LV_OBJ_FLAG_HIDDEN);
    UpdateStatusVisibility();

    if (is_persistent) {
        return;
    }

    // 启动/重置自动消失定时器 (每次新消息重新计时)
    if (message_timeout_timer_) {
        lv_timer_reset(message_timeout_timer_);
    } else {
        message_timeout_timer_ = lv_timer_create(MessageTimeoutCb, MESSAGE_DISPLAY_MS, this);
        lv_timer_set_repeat_count(message_timeout_timer_, 1);
    }
}

void OneGEyeDisplay::ShowNotification(const char* notification, int duration_ms) {
    DisplayLockGuard lock(this);
    if (persistent_message_active_) {
        return;
    }
    if (!notification_box_ || !notification_label_ || !notification || !notification[0]) return;
    lv_label_set_text(notification_label_, notification);
    lv_obj_update_layout(notification_box_);
    lv_obj_remove_flag(notification_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(notification_box_);
    UpdateStatusVisibility();
    if (notification_timeout_timer_) {
        lv_timer_set_period(notification_timeout_timer_, std::max(duration_ms, 1));
        lv_timer_reset(notification_timeout_timer_);
        lv_timer_resume(notification_timeout_timer_);
    } else {
        notification_timeout_timer_ = lv_timer_create(NotificationTimeoutCb,
                                                       std::max(duration_ms, 1), this);
        lv_timer_set_repeat_count(notification_timeout_timer_, 1);
    }
}

void OneGEyeDisplay::NotificationTimeoutCb(lv_timer_t* timer) {
    auto* self = static_cast<OneGEyeDisplay*>(lv_timer_get_user_data(timer));
    if (self->notification_box_) lv_obj_add_flag(self->notification_box_, LV_OBJ_FLAG_HIDDEN);
    self->notification_timeout_timer_ = nullptr;
    self->UpdateStatusVisibility();
}

void OneGEyeDisplay::MessageTimeoutCb(lv_timer_t* timer) {
    auto* self = static_cast<OneGEyeDisplay*>(lv_timer_get_user_data(timer));
    if (self->message_timeout_timer_ != timer) return;
    self->message_timeout_timer_ = nullptr;
    self->HideMessageShowFace();
}

void OneGEyeDisplay::HideMessageShowFace() {
    if (overlay_box_) lv_obj_add_flag(overlay_box_, LV_OBJ_FLAG_HIDDEN);
    UpdateStatusVisibility();
}

void OneGEyeDisplay::ShowFace() {
    if (eye_container_) lv_obj_remove_flag(eye_container_, LV_OBJ_FLAG_HIDDEN);
    if (emoji_box_)     lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
    if (emoji_label_)   lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
    if (emoji_image_)   lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
}
