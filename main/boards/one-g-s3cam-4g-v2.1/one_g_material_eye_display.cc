#include "one_g_material_eye_display.h"

#include "assets.h"
#include "settings.h"
#include "display/lvgl_display/lvgl_image.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "one_g_face_status.h"

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <sdkconfig.h>

namespace {

constexpr int kMessageDisplayMs = 3000;
constexpr const char* kTag = "MaterialEye";

struct EmotionAsset {
    const char* emotion;
    const char* asset;
};

constexpr EmotionAsset kEmotionAssets[] = {
    {"neutral",     "neutral"},
    {"idle",        "neutral"},
    {"microchip_ai","neutral"},
    {"relaxed",     "relaxed"},
    {"happy",       "happy"},
    {"laughing",    "laughing"},
    {"funny",       "funny"},
    {"loving",      "loving"},
    {"confident",   "confident"},
    {"delicious",   "delicious"},
    {"kissy",       "kissy"},
    {"cool",        "cool"},
    {"sad",         "sad"},
    {"crying",      "crying"},
    {"angry",       "angry"},
    {"surprised",   "surprised"},
    {"shocked",     "shocked"},
    {"thinking",    "thinking"},
    {"confused",    "confused"},
    {"embarrassed", "embarrassed"},
    {"sleepy",      "sleepy"},
    {"winking",     "winking"},
    {"silly",       "silly"},
#ifdef CONFIG_ONE_G_EYE_CAT_GIF
    {"excited",     "excited"},
    {"curious",     "curious"},
    {"worried",     "worried"},
    {"scared",      "scared"},
    {"tired",       "tired"},
    {"sleeping",    "sleeping"},
    {"bored",       "bored"},
    {"dizzy",       "dizzy"},
    {"proud",       "proud"},
    {"shy",         "shy"},
    {"frustrated",  "frustrated"},
    {"focused",     "focused"},
    {"love",        "loving"},
    {"smile",       "happy"},
    {"laugh",       "laughing"},
    {"wink",        "winking"},
    {"sleep",       "sleeping"},
    {"fear",        "scared"},
    {"confusion",   "confused"},
    {"anger",       "angry"},
    {"sadness",     "sad"},
    {"disgusted",   "frustrated"},
    {"surprise",    "surprised"},
#endif
};

}  // namespace

LV_FONT_DECLARE(BUILTIN_TEXT_FONT);

OneGMaterialEyeDisplay::OneGMaterialEyeDisplay(
    esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
    int width, int height, int offset_x, int offset_y,
    bool mirror_x, bool mirror_y, bool swap_xy,
    const char* asset_prefix, int source_size)
    : OneGLcdDisplay(panel_io, panel, width, height, offset_x, offset_y,
                     mirror_x, mirror_y, swap_xy),
      asset_prefix_(asset_prefix), source_size_(source_size) {
    show_idle_clock_ = false;
    Settings settings("material_eye");
    chat_text_enabled_ = settings.GetBool("chat_text", true);
    CreateUi();
    // Local assets are available before the modem/network is ready.
    // LoadEmotion owns a PSRAM copy, safe across later assets flash updates.
    SetEmotion("neutral");
    ESP_LOGI(kTag, "GIF face ready (%dx%d, source %dx%d, prefix %s)",
             width_, height_, source_size_, source_size_, asset_prefix_.c_str());
}

OneGMaterialEyeDisplay::~OneGMaterialEyeDisplay() {
    DisplayLockGuard lock(this);
    one_g::CancelFaceStatusSound(status_sound_token_);
    if (status_timeout_timer_) {
        lv_timer_delete(status_timeout_timer_);
        status_timeout_timer_ = nullptr;
    }
    gif_controller_.reset();
    heap_caps_free(gif_data_);
    gif_data_ = nullptr;
    if (startup_label_) {
        lv_obj_delete(startup_label_);
        startup_label_ = nullptr;
    }
    if (message_timeout_timer_) {
        lv_timer_delete(message_timeout_timer_);
        message_timeout_timer_ = nullptr;
    }
    if (notification_timeout_timer_) {
        lv_timer_delete(notification_timeout_timer_);
        notification_timeout_timer_ = nullptr;
    }
    if (notification_box_) {
        lv_obj_delete(notification_box_);
        notification_box_ = nullptr;
        notification_label_ = nullptr;
    }
    if (overlay_box_) {
        lv_obj_delete(overlay_box_);
        overlay_box_ = nullptr;
        overlay_label_ = nullptr;
    }
    if (face_status_box_) {
        lv_obj_delete(face_status_box_);
        face_status_box_ = nullptr;
        face_status_label_ = nullptr;
    }
    if (charging_box_) {
        lv_obj_delete(charging_box_);
        charging_box_ = nullptr;
        charging_label_ = nullptr;
    }
    if (material_image_) {
        lv_obj_delete(material_image_);
        material_image_ = nullptr;
    }
}

void OneGMaterialEyeDisplay::CreateUi() {
    DisplayLockGuard lock(this);
    auto* screen = lv_screen_active();

    if (container_) {
        lv_obj_add_flag(container_, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

    // Visible fallback if assets have not yet been flashed at the new address.
    startup_label_ = lv_label_create(screen);
    lv_label_set_text(startup_label_, "Starting...");
    lv_obj_set_style_text_color(startup_label_, lv_color_white(), 0);
    lv_obj_center(startup_label_);

    material_image_ = lv_image_create(screen);
    lv_obj_remove_style_all(material_image_);
    lv_obj_center(material_image_);
    const int display_size = std::min(width_, height_);
    lv_image_set_scale(material_image_, display_size * 256 / source_size_);

    // The base status bar belongs to the hidden container_. Keep application
    // status on the face screen, independently of subtitles and their timeout.
    face_status_box_ = lv_obj_create(screen);
    lv_obj_remove_style_all(face_status_box_);
    lv_obj_set_size(face_status_box_, display_size * 3 / 4, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(face_status_box_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(face_status_box_, LV_OPA_70, 0);
    lv_obj_set_style_radius(face_status_box_, 10, 0);
    lv_obj_set_style_pad_hor(face_status_box_, 6, 0);
    lv_obj_set_style_pad_ver(face_status_box_, 4, 0);
    lv_obj_remove_flag(face_status_box_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(face_status_box_, LV_ALIGN_BOTTOM_MID, 0, -display_size / 8);
    lv_obj_add_flag(face_status_box_, LV_OBJ_FLAG_HIDDEN);

    face_status_label_ = lv_label_create(face_status_box_);
    lv_obj_remove_style_all(face_status_label_);
    lv_obj_set_width(face_status_label_, display_size * 3 / 4 - 12);
    lv_label_set_long_mode(face_status_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(face_status_label_, lv_color_white(), 0);
    lv_obj_set_style_text_align(face_status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(face_status_label_, &BUILTIN_TEXT_FONT, 0);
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
    lv_label_set_text(overlay_label_, "");
    lv_obj_center(overlay_label_);

    // Notifications remain visible even when conversation subtitles are off.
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

    // 独立于字幕开关与字幕超时；圆屏顶部留出边缘，避免被圆形边界裁切。
    charging_box_ = lv_obj_create(screen);
    lv_obj_remove_style_all(charging_box_);
    lv_obj_set_size(charging_box_, display_size * 3 / 4, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(charging_box_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(charging_box_, LV_OPA_50, 0);
    lv_obj_set_style_radius(charging_box_, 10, 0);
    lv_obj_set_style_pad_hor(charging_box_, 6, 0);
    lv_obj_set_style_pad_ver(charging_box_, 4, 0);
    lv_obj_remove_flag(charging_box_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(charging_box_, LV_ALIGN_TOP_MID, 0, display_size / 8);
    lv_obj_add_flag(charging_box_, LV_OBJ_FLAG_HIDDEN);

    charging_label_ = lv_label_create(charging_box_);
    lv_obj_remove_style_all(charging_label_);
    lv_obj_set_width(charging_label_, display_size * 3 / 4 - 12);
    lv_label_set_long_mode(charging_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(charging_label_, &BUILTIN_TEXT_FONT, 0);
    lv_obj_set_style_text_color(charging_label_, lv_color_hex(0x80E8A0), 0);
    lv_obj_set_style_text_align(charging_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(charging_label_, "");
    lv_obj_center(charging_label_);
}

void OneGMaterialEyeDisplay::SetChargingStatus(bool connected, bool charging, int level) {
    DisplayLockGuard lock(this);
    if (!charging_box_ || !charging_label_) {
        return;
    }
    if (!connected) {
        lv_obj_add_flag(charging_box_, LV_OBJ_FLAG_HIDDEN);
        charging_text_.clear();
        return;
    }

    // 电量由电压估算；停止充电不一定表示充满，不能直接显示“已充满”。
    char text[64];
    std::snprintf(text, sizeof(text), "%s %d%%",
                  charging ? "充电" : "接电", std::clamp(level, 0, 100));
    if (charging_text_ != text) {
        charging_text_ = text;
        lv_label_set_text(charging_label_, text);
    }
    lv_obj_remove_flag(charging_box_, LV_OBJ_FLAG_HIDDEN);
}

std::string OneGMaterialEyeDisplay::ResolveAssetName(const char* emotion) const {
    if (emotion) {
        for (const auto& item : kEmotionAssets) {
            if (std::strcmp(item.emotion, emotion) == 0) {
                return asset_prefix_ + item.asset + ".gif";
            }
        }
    }
    return asset_prefix_ + "neutral.gif";
}

void OneGMaterialEyeDisplay::LoadEmotion(const char* emotion) {
    const char* requested = emotion ? emotion : "neutral";
    if (current_emotion_ == requested && gif_controller_ && gif_controller_->IsLoaded()) {
        return;
    }

    const std::string asset_name = ResolveAssetName(requested);
    void* data = nullptr;
    size_t size = 0;
    if (!Assets::GetInstance().GetAssetData(asset_name.c_str(), data, size)) {
        ESP_LOGE(kTag, "Eye asset not found: %s", asset_name.c_str());
        return;
    }

    void* next_data = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!next_data) {
        ESP_LOGE(kTag, "Not enough PSRAM for eye GIF (%u bytes)", static_cast<unsigned>(size));
        return;
    }
    std::memcpy(next_data, data, size);
    // Detach the old canvas before freeing it, including on decode failure.
    lv_image_set_src(material_image_, nullptr);
    lv_obj_add_flag(material_image_, LV_OBJ_FLAG_HIDDEN);
    gif_controller_.reset();
    heap_caps_free(gif_data_);
    gif_data_ = next_data;
    LvglRawImage source(gif_data_, size);
    auto next_gif = std::make_unique<LvglGif>(source.image_dsc());
    if (!next_gif->IsLoaded()) {
        next_gif.reset();
        heap_caps_free(gif_data_);
        gif_data_ = nullptr;
        lv_obj_remove_flag(startup_label_, LV_OBJ_FLAG_HIDDEN);
        ESP_LOGE(kTag, "Failed to decode eye asset: %s", asset_name.c_str());
        return;
    }

    gif_controller_ = std::move(next_gif);
    gif_controller_->SetFrameCallback([this]() {
        if (material_image_ && gif_controller_) {
            lv_image_set_src(material_image_, gif_controller_->image_dsc());
        }
    });
    lv_image_set_src(material_image_, gif_controller_->image_dsc());
    lv_obj_remove_flag(material_image_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(startup_label_, LV_OBJ_FLAG_HIDDEN);
    gif_controller_->Start();
    current_emotion_ = requested;
    ESP_LOGI(kTag, "Eye emotion: %s (%s, %u bytes)", requested, asset_name.c_str(),
             static_cast<unsigned>(size));
}

void OneGMaterialEyeDisplay::SetEmotion(const char* emotion) {
    DisplayLockGuard lock(this);
    LoadEmotion(emotion);
}

void OneGMaterialEyeDisplay::SetStatus(const char* status) {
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

void OneGMaterialEyeDisplay::StatusTimeoutCb(lv_timer_t* timer) {
    auto* self = static_cast<OneGMaterialEyeDisplay*>(lv_timer_get_user_data(timer));
    if (self->status_timeout_timer_ != timer) return;
    self->status_timeout_timer_ = nullptr;
    self->status_expired_ = true;
    one_g::CancelFaceStatusSound(self->status_sound_token_);
    self->UpdateStatusVisibility();
}

void OneGMaterialEyeDisplay::UpdateStatusVisibility() {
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

void OneGMaterialEyeDisplay::SetChatTextEnabled(bool enabled) {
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
        if (overlay_box_) {
            lv_obj_add_flag(overlay_box_, LV_OBJ_FLAG_HIDDEN);
        }
        if (overlay_label_) {
            lv_label_set_text(overlay_label_, "");
        }
        UpdateStatusVisibility();
    }
    Settings settings("material_eye", true);
    settings.SetBool("chat_text", enabled);
}

bool OneGMaterialEyeDisplay::IsChatTextEnabled() {
    DisplayLockGuard lock(this);
    return chat_text_enabled_;
}

void OneGMaterialEyeDisplay::SetChatMessage(const char* role, const char* content) {
    DisplayLockGuard lock(this);
    if (!overlay_box_ || !overlay_label_) {
        return;
    }

    const bool is_activation = role && std::strcmp(role, "activation") == 0;
    const bool is_persistent = is_activation ||
                               (role && std::strcmp(role, "wifi_config") == 0);
    if (!content || content[0] == '\0') {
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
        lv_obj_add_flag(overlay_box_, LV_OBJ_FLAG_HIDDEN);
        UpdateStatusVisibility();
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

    lv_label_set_text(overlay_label_, content);
    lv_obj_update_layout(overlay_box_);
    lv_obj_remove_flag(overlay_box_, LV_OBJ_FLAG_HIDDEN);
    UpdateStatusVisibility();

    if (is_persistent) {
        return;
    }

    if (message_timeout_timer_) {
        lv_timer_reset(message_timeout_timer_);
        lv_timer_resume(message_timeout_timer_);
        lv_timer_set_repeat_count(message_timeout_timer_, 1);
    } else {
        message_timeout_timer_ = lv_timer_create(MessageTimeoutCb,
                                                  kMessageDisplayMs, this);
        lv_timer_set_repeat_count(message_timeout_timer_, 1);
    }
}

void OneGMaterialEyeDisplay::ShowNotification(const char* notification, int duration_ms) {
    DisplayLockGuard lock(this);
    if (persistent_message_active_) {
        return;
    }
    if (!notification_box_ || !notification_label_ || !notification || !notification[0]) {
        return;
    }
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

void OneGMaterialEyeDisplay::NotificationTimeoutCb(lv_timer_t* timer) {
    auto* self = static_cast<OneGMaterialEyeDisplay*>(lv_timer_get_user_data(timer));
    if (self->notification_box_) {
        lv_obj_add_flag(self->notification_box_, LV_OBJ_FLAG_HIDDEN);
    }
    self->notification_timeout_timer_ = nullptr;
    self->UpdateStatusVisibility();
}

void OneGMaterialEyeDisplay::MessageTimeoutCb(lv_timer_t* timer) {
    auto* self = static_cast<OneGMaterialEyeDisplay*>(lv_timer_get_user_data(timer));
    if (self->overlay_box_) {
        lv_obj_add_flag(self->overlay_box_, LV_OBJ_FLAG_HIDDEN);
    }
    self->message_timeout_timer_ = nullptr;
    self->UpdateStatusVisibility();
}

void OneGMaterialEyeDisplay::SetTheme(Theme* theme) {
    SpiLcdDisplay::SetTheme(theme);
    DisplayLockGuard lock(this);
    if (overlay_label_ && theme) {
        auto* lvgl_theme = static_cast<LvglTheme*>(theme);
        auto* text_font = lvgl_theme->text_font()->font();
        if (text_font) {
            lv_obj_set_style_text_font(overlay_label_, text_font, 0);
            lv_obj_set_style_text_font(face_status_label_, text_font, 0);
        }
    }
    if (container_) {
        lv_obj_add_flag(container_, LV_OBJ_FLAG_HIDDEN);
    }
    UpdateStatusVisibility();
}
