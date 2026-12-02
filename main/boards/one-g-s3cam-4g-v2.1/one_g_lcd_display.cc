#include "one_g_lcd_display.h"

#include <algorithm>
#include <cmath>

LV_FONT_DECLARE(one_g_boot_prompt_font);

int OneGLcdDisplay::PhotoPreviewScale(int image_width, int image_height, int screen_width, int screen_height) {
    constexpr int original_scale = LV_SCALE_NONE;
    int scale = std::min({original_scale, screen_width * original_scale / image_width,
                         screen_height * original_scale / image_height});
#if defined(CONFIG_DISPLAY_USE_GC9D01) || defined(CONFIG_DISPLAY_USE_GC9A01)
    // Fit all four corners inside the visible circle.
    const double diagonal = std::hypot(image_width, image_height);
    const int diameter = std::min(screen_width, screen_height);
    scale = std::min(scale, static_cast<int>(diameter * original_scale / diagonal));
#endif
    return std::max(1, scale);
}

OneGLcdDisplay::~OneGLcdDisplay() {
    DisplayLockGuard lock(this);
    if (photo_overlay_) {
        HidePhotoPreview();
        lv_timer_delete(photo_timer_);
        lv_obj_delete(photo_overlay_);
    }
    if (boot_prompt_) {
        lv_obj_delete(boot_prompt_);
    }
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
