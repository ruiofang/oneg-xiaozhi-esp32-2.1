#pragma once

#include "display/lcd_display.h"

class OneGLcdDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;
    ~OneGLcdDisplay() override;

    void SetPreviewImage(std::unique_ptr<LvglImage> image) override;
    virtual void SetBootPrompt(const char* text);

    void SetRoundPanel(bool round) { round_panel_ = round; }
    int PhotoPreviewScale(int image_width, int image_height, int screen_width, int screen_height) const;

private:
    void HidePhotoPreview();

    bool round_panel_ = false;
    lv_obj_t* photo_overlay_ = nullptr;
    lv_obj_t* photo_image_ = nullptr;
    lv_timer_t* photo_timer_ = nullptr;
    lv_obj_t* boot_prompt_ = nullptr;
};
