#include "one_g_lcd_display.h"

#include <algorithm>
#include <cmath>
#include <wifi_station.h>

LV_FONT_DECLARE(one_g_boot_prompt_font);
LV_FONT_DECLARE(BUILTIN_TEXT_FONT);

int OneGLcdDisplay::PhotoPreviewScale(int image_width, int image_height, int screen_width, int screen_height) const {
    constexpr int original_scale = LV_SCALE_NONE;
    int scale = std::min({original_scale, screen_width * original_scale / image_width,
                         screen_height * original_scale / image_height});
    if (round_panel_) {
        // Fit all four corners inside the visible circle.
        const double diagonal = std::hypot(image_width, image_height);
        const int diameter = std::min(screen_width, screen_height);
        scale = std::min(scale, static_cast<int>(diameter * original_scale / diagonal));
    }
    return std::max(1, scale);
}

OneGLcdDisplay::~OneGLcdDisplay() {
    DisplayLockGuard lock(this);
    ClearWifiAddress();
    if (photo_overlay_) {
        HidePhotoPreview();
        lv_timer_delete(photo_timer_);
        lv_obj_delete(photo_overlay_);
    }
    if (boot_prompt_) {
        lv_obj_delete(boot_prompt_);
    }
}

const lv_font_t* OneGLcdDisplay::WifiAddressFont() const {
    return std::min(width_, height_) < 200 ? LV_FONT_DEFAULT : &BUILTIN_TEXT_FONT;
}

void OneGLcdDisplay::ClearWifiAddress() {
    if (wifi_timer_) {
        lv_timer_delete(wifi_timer_);
        wifi_timer_ = nullptr;
    }
    if (wifi_address_) {
        lv_obj_delete(wifi_address_);
        wifi_address_ = nullptr;
    }
}

void OneGLcdDisplay::ShowWifiAddress(const char* address) {
    DisplayLockGuard lock(this);
    if (!display_ || persistent_message_active_) return;
    if (!wifi_address_) {
        // Use a separate label. Version and volume notifications share the
        // centre, and BOOT prompts on the system layer always take priority.
        const int side = std::min(width_, height_);
        wifi_address_ = lv_label_create(lv_display_get_screen_active(display_));
        if (!wifi_address_) return;
        lv_obj_remove_style_all(wifi_address_);
        lv_obj_set_size(wifi_address_, width_ - 12, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(wifi_address_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(wifi_address_, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(wifi_address_, 8, 0);
        // Bias the glyphs toward the wider part of a round panel.
        lv_obj_set_style_pad_top(wifi_address_, 14, 0);
        lv_obj_set_style_pad_bottom(wifi_address_, 6, 0);
        lv_obj_set_style_text_color(wifi_address_, lv_color_hex(0xA1EBC8), 0);
        lv_obj_set_style_text_font(wifi_address_, WifiAddressFont(), 0);
        lv_obj_set_style_text_align(wifi_address_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(wifi_address_, LV_ALIGN_TOP_MID, 0, side / 8);
        // Check only while visible. A lost link must not leave a stale IP.
        wifi_timer_ = lv_timer_create([](lv_timer_t* timer) {
            auto* lcd = static_cast<OneGLcdDisplay*>(lv_timer_get_user_data(timer));
            if (lcd->persistent_message_active_ ||
                lv_tick_elaps(lcd->wifi_shown_at_) >= kWifiAddressMs ||
                !WifiStation::GetInstance().IsConnected()) {
                lcd->ClearWifiAddress();
            }
        }, 500, this);
        if (!wifi_timer_) {
            ClearWifiAddress();
            return;
        }
    }
    // Leave room for all 15 digits and dots inside the circular bezel.
    lv_label_set_text_fmt(wifi_address_, "%s%s", round_panel_ || width_ < 200 ? "" : "IP  ", address);
    wifi_shown_at_ = lv_tick_get();
    lv_timer_reset(wifi_timer_);
}

void OneGLcdDisplay::SetBootPrompt(const char* text) {
    DisplayLockGuard lock(this);
    if (!text) {
        if (boot_prompt_) {
            lv_obj_add_flag(boot_prompt_, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    if (!boot_prompt_) {
        boot_prompt_ = lv_label_create(lv_display_get_layer_sys(display_));
        lv_obj_set_width(boot_prompt_, width_);
        lv_obj_set_style_bg_color(boot_prompt_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(boot_prompt_, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_ver(boot_prompt_, 10, 0);
        lv_obj_set_style_text_font(boot_prompt_, &one_g_boot_prompt_font, 0);
        lv_obj_set_style_text_color(boot_prompt_, lv_color_white(), 0);
        lv_obj_set_style_text_align(boot_prompt_, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_label_set_text(boot_prompt_, text);
    lv_obj_center(boot_prompt_);
    lv_obj_remove_flag(boot_prompt_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(boot_prompt_);
}

void OneGLcdDisplay::HidePhotoPreview() {
    if (!photo_overlay_) {
        return;
    }
    lv_timer_pause(photo_timer_);
    lv_obj_add_flag(photo_overlay_, LV_OBJ_FLAG_HIDDEN);
    lv_image_set_src(photo_image_, nullptr);
    if (preview_image_cached_) {
        lv_image_cache_drop(preview_image_cached_->image_dsc());
        preview_image_cached_.reset();
    }
}

void OneGLcdDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    DisplayLockGuard lock(this);
    if (!image) {
        HidePhotoPreview();
        return;
    }
    const auto* photo = image->image_dsc();
    if (!display_ || !photo->header.w || !photo->header.h) {
        return;
    }

    if (!photo_overlay_) {
        photo_overlay_ = lv_obj_create(lv_display_get_layer_top(display_));
        lv_obj_remove_style_all(photo_overlay_);
        lv_obj_set_size(photo_overlay_, lv_pct(100), lv_pct(100));
        lv_obj_remove_flag(photo_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(photo_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(photo_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(photo_overlay_, LV_OPA_COVER, 0);
        photo_image_ = lv_image_create(photo_overlay_);
        lv_obj_center(photo_image_);
        photo_timer_ = lv_timer_create([](lv_timer_t* timer) {
            auto* display = static_cast<OneGLcdDisplay*>(lv_timer_get_user_data(timer));
            display->HidePhotoPreview();
        }, PREVIEW_IMAGE_DURATION_MS, this);
    } else {
        HidePhotoPreview();
    }

    preview_image_cached_ = std::move(image);
    lv_image_set_src(photo_image_, photo);
    lv_image_set_scale(photo_image_, PhotoPreviewScale(photo->header.w, photo->header.h, width_, height_));
    lv_obj_remove_flag(photo_overlay_, LV_OBJ_FLAG_HIDDEN);
    lv_timer_reset(photo_timer_);
    lv_timer_resume(photo_timer_);
}
