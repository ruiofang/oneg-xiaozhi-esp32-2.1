#ifndef ONE_G_MATERIAL_EYE_DISPLAY_H
#define ONE_G_MATERIAL_EYE_DISPLAY_H

#include "one_g_lcd_display.h"

#include <atomic>
#include <memory>
#include <string>

// 从 assets 分区加载并播放 GIF 表情。
class OneGMaterialEyeDisplay : public OneGLcdDisplay {
public:
    OneGMaterialEyeDisplay(esp_lcd_panel_io_handle_t panel_io,
                           esp_lcd_panel_handle_t panel,
                           int width, int height, int offset_x, int offset_y,
                           bool mirror_x, bool mirror_y, bool swap_xy,
                           const char* asset_prefix,
                           int source_size);
    ~OneGMaterialEyeDisplay();

    void SetStatus(const char* status) override;
    bool HasStatusSounds() const override { return true; }
    void SetEmotion(const char* emotion) override;
    void SetChatMessage(const char* role, const char* content) override;
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    void SetTheme(Theme* theme) override;
    void SetChatTextEnabled(bool enabled);
    bool IsChatTextEnabled();
    void SetChargingStatus(bool connected, bool charging, int level);

private:
    void CreateUi();
    void UpdateStatusVisibility();
    std::string ResolveAssetName(const char* emotion) const;
    void LoadEmotion(const char* emotion);
    static void StatusTimeoutCb(lv_timer_t* timer);
    static void MessageTimeoutCb(lv_timer_t* timer);
    static void NotificationTimeoutCb(lv_timer_t* timer);

    lv_obj_t* material_image_ = nullptr;
    lv_obj_t* startup_label_ = nullptr;
    void* gif_data_ = nullptr;
    lv_obj_t* face_status_box_ = nullptr;
    lv_obj_t* face_status_label_ = nullptr;
    lv_timer_t* status_timeout_timer_ = nullptr;
    std::shared_ptr<std::atomic<bool>> status_sound_token_;
    bool status_started_ = false;
    bool status_expired_ = false;
    lv_obj_t* overlay_box_ = nullptr;
    lv_obj_t* overlay_label_ = nullptr;
    lv_timer_t* message_timeout_timer_ = nullptr;
    lv_obj_t* notification_box_ = nullptr;
    lv_obj_t* notification_label_ = nullptr;
    lv_timer_t* notification_timeout_timer_ = nullptr;
    lv_obj_t* charging_box_ = nullptr;
    lv_obj_t* charging_label_ = nullptr;
    std::string charging_text_;
    std::string current_emotion_;
    std::string asset_prefix_;
    int source_size_ = 160;
    bool chat_text_enabled_ = true;
    bool persistent_message_active_ = false;
    bool activation_message_active_ = false;
};

// 哪吒人物表情，复用素材 GIF 显示、字幕和表情切换链路。
class OneGNezhaDisplay : public OneGMaterialEyeDisplay {
public:
    OneGNezhaDisplay(esp_lcd_panel_io_handle_t panel_io,
                     esp_lcd_panel_handle_t panel,
                     int width, int height, int offset_x, int offset_y,
                     bool mirror_x, bool mirror_y, bool swap_xy)
        : OneGMaterialEyeDisplay(panel_io, panel, width, height,
                                 offset_x, offset_y, mirror_x, mirror_y, swap_xy,
                                 "nezha_face_", 240) {}
};

// ONE-G 标志 240x240 静态单帧表情，复用 GIF 显示、字幕、充电提示和启动显示。
class OneGLogoDisplay : public OneGMaterialEyeDisplay {
public:
    OneGLogoDisplay(esp_lcd_panel_io_handle_t panel_io,
                    esp_lcd_panel_handle_t panel,
                    int width, int height, int offset_x, int offset_y,
                    bool mirror_x, bool mirror_y, bool swap_xy)
        : OneGMaterialEyeDisplay(panel_io, panel, width, height,
                                 offset_x, offset_y, mirror_x, mirror_y, swap_xy,
                                 "one_g_face_", 240) {}
};

#endif  // ONE_G_MATERIAL_EYE_DISPLAY_H
