#pragma once

#include "display/lcd_display.h"

class OneGLcdDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;
    ~OneGLcdDisplay() override;

    void SetPreviewImage(std::unique_ptr<LvglImage> image) override;
    virtual void SetBootPrompt(const char* text);
    virtual void ShowWifiAddress(const char* address);

    void SetRoundPanel(bool round) { round_panel_ = round; }
    int PhotoPreviewScale(int image_width, int image_height, int screen_width, int screen_height) const;

protected:
    static constexpr uint32_t kWifiAddressMs = 15000;
    const lv_font_t* WifiAddressFont() const;
    // Activation codes and provisioning instructions take priority over the IP.
    bool persistent_message_active_ = false;

private:
    void HidePhotoPreview();
    void ClearWifiAddress();

    bool round_panel_ = false;
    lv_obj_t* wifi_address_ = nullptr;
    lv_timer_t* wifi_timer_ = nullptr;
    uint32_t wifi_shown_at_ = 0;
    lv_obj_t* photo_overlay_ = nullptr;
    lv_obj_t* photo_image_ = nullptr;
    lv_timer_t* photo_timer_ = nullptr;
    lv_obj_t* boot_prompt_ = nullptr;
};
