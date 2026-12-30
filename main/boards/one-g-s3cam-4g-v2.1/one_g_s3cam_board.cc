#include "config.h"
#include "wifi_board.h"
#ifdef CONFIG_USE_CUSTOM_WAKE_WORD
#include "one_g_wake_word_config.h"
#endif
#include "one_g_servo.h"
#include "one_g_servo_config.h"
#include "one_g_control.h"
#include "dual_network_board.h"
#include "one_g_hardware_config.h"
#include "one_g_lcd_config.h"
#include "codecs/box_audio_codec.h"
#include "one_g_lcd_display.h"
#include "application.h"
#include "button.h"
#include "i2c_device.h"
#include "one_g_camera.h"
#ifdef CONFIG_ONE_G_ANIMATED_FACE
    #ifdef CONFIG_ONE_G_EYE_BITMAP
        #include "one_g_bitmap_eye_display.h"
    #elif defined(CONFIG_ONE_G_EYE_NEZHA) || defined(CONFIG_ONE_G_EYE_LOGO) || defined(CONFIG_ONE_G_EYE_CAT_GIF)
        #include "one_g_material_eye_display.h"
    #else
        #include "one_g_eye_display.h"
    #endif
#endif

#include <esp_log.h>
#include <esp_lcd_panel_vendor.h>
#include "esp_lcd_gc9d01n.h"
#include <esp_lcd_gc9a01.h>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <ssid_manager.h>
#include <esp_lvgl_port.h>
#include <lvgl.h>
#include <algorithm>
#include <atomic>
#include <string>

#include "axp173.h"
#include "led/single_led.h"
#include "power_save_timer.h"
#include "settings.h"
#include "assets/lang_config.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "mcp_tools.h"

// 全局pmic指针定义，供功放/电源等全局控制使用
Axp173* g_pmic_ptr = nullptr;

// 前向声明
class OneGS3CamBoard;

// 全局事件队列
static QueueHandle_t axp173_evt_queue = nullptr;

// ISR回调
static void IRAM_ATTR axp173_irq_isr_handler(void* arg) {
    uint32_t gpio_num = (uint32_t)arg;
    xQueueSendFromISR(axp173_evt_queue, &gpio_num, NULL);
}

// 任务处理函数声明（实现放到类定义后）
static void axp173_irq_task(void* arg);

#define TAG "OneGS3CamBoard"

static_assert(CONFIG_ONE_G_BOOT_WIFI_CONFIG_HOLD_SEC < CONFIG_ONE_G_BOOT_FACTORY_RESET_HOLD_SEC,
              "BOOT Wi-Fi configuration hold time must be shorter than the factory reset hold time");
static constexpr int64_t kBootWifiHoldUs = CONFIG_ONE_G_BOOT_WIFI_CONFIG_HOLD_SEC * 1000000LL;
static constexpr int64_t kBootResetHoldUs = CONFIG_ONE_G_BOOT_FACTORY_RESET_HOLD_SEC * 1000000LL;
// The button driver truncates to whole scan periods.
static constexpr int kBootLongPressMs =
    (kBootWifiHoldUs / 1000 + CONFIG_BUTTON_PERIOD_TIME_MS - 1) /
    CONFIG_BUTTON_PERIOD_TIME_MS * CONFIG_BUTTON_PERIOD_TIME_MS;

LV_FONT_DECLARE(font_puhui_basic_20_4);
LV_FONT_DECLARE(font_awesome_20_4);

class Pmic : public Axp173 {
public:
    Pmic(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : Axp173(i2c_bus, addr)
    {
        // ===== 第1步：先设置各路输出电压（在使能输出之前） =====
        WriteReg(0x26, (3300 - 700) / 25); // REG 26H: DC-DC1输出电压设置 3.3V
        WriteReg(0x27, (3300 - 700) / 25); // REG 27H: LDO4输出电压设置 3.3V（语音芯片）
        WriteReg(0x28, 0b10101111);        // REG 28H: LDO2输出电压2.8V(相机) / LDO3输出电压3.3V(语音芯片)

        // 回读验证DC-DC1电压寄存器是否写入成功
        uint8_t reg26 = Axp173::ReadReg(0x26);
        ESP_LOGI(TAG, "DC-DC1电压寄存器(0x26) 回读=0x%02X, 期望=0x%02X", reg26, (uint8_t)((3300 - 700) / 25));
        if (reg26 != (uint8_t)((3300 - 700) / 25)) {
            ESP_LOGW(TAG, "DC-DC1电压寄存器写入不匹配！重试写入...");
            WriteReg(0x26, (3300 - 700) / 25);
            vTaskDelay(pdMS_TO_TICKS(5));
            reg26 = Axp173::ReadReg(0x26);
            ESP_LOGI(TAG, "DC-DC1电压寄存器(0x26) 第二次回读=0x%02X", reg26);
        }

        vTaskDelay(pdMS_TO_TICKS(10));     // 等待电压设置锁存稳定

        // ===== 第2步：使能电源输出 =====
        WriteReg(0x12, 0b00001111);        // REG 12H: 电源输出控制 7保留/6EXTEN关闭/5保留/4 DC-DC2关闭/3 LDO3开启(语音3.3V)/2 LDO2开启(相机2.8V)/1 LDO4开启(语音3.3V)/0 DC-DC1开启

        vTaskDelay(pdMS_TO_TICKS(50));     // 等待DC-DC1输出爬升并稳定（50ms）

        // ===== 第3步：再次确认DC-DC1电压（防止使能后被复位） =====
        reg26 = Axp173::ReadReg(0x26);
        if (reg26 != (uint8_t)((3300 - 700) / 25)) {
            ESP_LOGW(TAG, "使能后DC-DC1电压被复位(0x%02X)，重新设置！", reg26);
            WriteReg(0x26, (3300 - 700) / 25);
        }

        // ===== 第4步：其余配置 =====
        WriteReg(0x33, 0b11001000);        // REG 33H: 充电使能，4.2V，780mA（最接近800mA的档位），10%终止电流
        WriteReg(0x36, 0b01101100);        // REG 36H: PEK按键参数设置短按开机，长按4s关机
        WriteReg(0x10, 0b00000000);        // REG 10H: EXTEN 默认关闭，由EnableOutput控制
        //写一遍默认值避免遇到定制芯片
        WriteReg(0x30, 0b01001000);        // REG 30H: VBUS-IPSOUT通路管理
        WriteReg(0x31, 0b00000001);        // REG 31H: VOFF关机电压设置2.7V
        WriteReg(0x32, 0b01000000);        // REG 32H: 关机设置、电池检测以及CHGLED管脚控制
        WriteReg(0x3A, 0x68);              // REG 3AH: APS 低电级别1
        WriteReg(0x3B, 0x5F);              // REG 3BH: APS 低电级别2
        WriteReg(0x84, 0b00110100);        // REG 84H: ADC采样速率设置，TS管脚控制 
        WriteReg(0x8A, 0b00000000);        // REG 8AH: 定时器控制  
        WriteReg(0x8B, 0b00000000);        // REG 8BH: VBUS管脚监测SRP功能控制
        WriteReg(0x8F, 0b00000100);        // REG 8FH: 过温关机等功能设置0b00000100开启
        WriteReg(0x40, 0b11011110);        // REG 40H: IRQ使能1
        WriteReg(0x41, 0b11111111);        // REG 41H: IRQ使能2
        WriteReg(0x42, 0b10111011);        // REG 42H: IRQ使能3
        WriteReg(0x43, 0b11110011);        // REG 43H: IRQ使能4

        // 打印最终电源状态
        ESP_LOGI(TAG, "AXP173电源配置完成 - DC-DC1=0x%02X, LDO4(REG27)=0x%02X, LDO2/LDO3(REG28)=0x%02X, REG12=0x%02X",
                 Axp173::ReadReg(0x26), Axp173::ReadReg(0x27), Axp173::ReadReg(0x28), Axp173::ReadReg(0x12));
    }

    // 公开读取reg46的方法
    uint8_t ReadIrqReg46() { return Axp173::ReadReg(0x46); }

    // 确保相机电源LDO2=2.8V保持开启。相机1.2V由LDO2后的板级降压产生，
    // LDO3/LDO4是语音芯片3.3V电源，不能在相机下电时关闭。
    void EnableCameraLDOs() {
        uint8_t val = Axp173::ReadReg(0x12);
        val |= (1 << 2); // bit2：开启LDO2(2.8V，相机电源)
        WriteReg(0x12, val);
        vTaskDelay(pdMS_TO_TICKS(20)); // 等待相机电源稳定
        ESP_LOGI(TAG, "相机电源已确认: LDO2(2.8V), LDO3/LDO4(3.3V)保持开启, REG12=0x%02X", Axp173::ReadReg(0x12));
    }

    // 相机下电时保持LDO2/LDO3/LDO4开启：LDO2为相机2.8V电源，LDO3/LDO4为语音芯片3.3V电源。
    // LDO2不能关闭，因为相机SCCB(GPIO2/3)与音频编解码器、AXP173共享I2C总线；
    // 传感器失电可能通过ESD保护二极管钳位总线，导致所有I2C设备通信失败。
    void DisableCameraLDOs() {
        uint8_t val = Axp173::ReadReg(0x12);
        val |= (1 << 3) | (1 << 2) | (1 << 1); // 保持LDO3/LDO2/LDO4开启
        WriteReg(0x12, val);
        ESP_LOGI(TAG, "相机下电，保持LDO2(2.8V)+LDO3/LDO4(3.3V), REG12=0x%02X", Axp173::ReadReg(0x12));
    }
};

class CustomAudioCodec : public BoxAudioCodec {
public:
    CustomAudioCodec(i2c_master_bus_handle_t i2c_bus) 
        : BoxAudioCodec(i2c_bus, 
                        AUDIO_INPUT_SAMPLE_RATE, 
                        AUDIO_OUTPUT_SAMPLE_RATE,
                        AUDIO_I2S_GPIO_MCLK, 
                        AUDIO_I2S_GPIO_BCLK, 
                        AUDIO_I2S_GPIO_WS, 
                        AUDIO_I2S_GPIO_DOUT, 
                        AUDIO_I2S_GPIO_DIN,
                        GPIO_NUM_NC, // 实际功放由AXP173 EXTEN控制
                        AUDIO_CODEC_ES8311_ADDR, 
                        AUDIO_CODEC_ES7210_ADDR, 
                        AUDIO_INPUT_REFERENCE,
                        2) {
        // 麦克风增益设置（默认30dB），AGC会在AFE处理后补偿正常语音电平
        input_gain_ = 30.0f;
        // NVS中音量可能为0，强制设置合理默认值
        if (output_volume_ <= 10) {
            output_volume_ = 50;
            ESP_LOGW(TAG, "音量过低(%d)，重置为默认值50", output_volume_);
        }
        ESP_LOGI(TAG, "CustomAudioCodec初始化完成 - ES8311 addr=0x%02X, ES7210 addr=0x%02X, volume=%d", 
                 AUDIO_CODEC_ES8311_ADDR, AUDIO_CODEC_ES7210_ADDR, output_volume_);
        ESP_LOGI(TAG, "I2S引脚: MCLK=%d, BCLK=%d, WS=%d, DOUT=%d, DIN=%d",
                 AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS,
                 AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN);
    }

    virtual void EnableOutput(bool enable) override {
        ESP_LOGI(TAG, "EnableOutput(%s)", enable ? "ON" : "OFF");
        BoxAudioCodec::EnableOutput(enable);
        if (g_pmic_ptr) {
            g_pmic_ptr->SetExten(enable ? 1 : 0);
        }
    }
};

class OneGS3CamBoard : public DualNetworkBoard
{
private:
    i2c_master_bus_handle_t i2c_bus_;
    Pmic* pmic_ = nullptr;
    Button boot_button_;
    Button volume_up_button_;
    const one_g_hardware::Config& hardware_ = one_g_hardware::ActiveConfig();
    enum class RemoteService { None, Lan, Bluetooth };
    RemoteService remote_service_ = RemoteService::None;
    const one_g_hardware::LcdProfile lcd_ = one_g_hardware::ProfileFor(hardware_.panel, hardware_.rotation);
    OneGLcdDisplay* display_;
    enum class BootAction { None, WifiConfig, FactoryReset };
    esp_timer_handle_t boot_hold_timer_ = nullptr;
    int64_t boot_pressed_us_ = -1;
    std::atomic<bool> boot_reboot_pending_{false};
    PowerSaveTimer* power_save_timer_;
    PowerManagedCamera* camera_ = nullptr;

    // 电池供电时定时自动关机，节省电量
    void InitializePowerSaveTimer() {
        // 从持久化存储读取设置
        Settings settings("powersave", true);
        bool enabled = settings.GetBool("enabled", true);
        int sleep_timeout = settings.GetInt("sleep_to", 600);  // 休眠时间（秒）
        int shutdown_timeout = settings.GetInt("shut_to", -1);  // 关机时间（秒）

        // 参数：CPU频率(MHz), 休眠时间(秒), 关机时间(秒)
        power_save_timer_ = new PowerSaveTimer(120, sleep_timeout, shutdown_timeout);
        power_save_timer_->OnEnterSleepMode([this]() {
            ESP_LOGI(TAG, "节能休眠");
            auto display = GetDisplay();
            display->SetChatMessage("system", "");
            display->SetEmotion("sleepy");
            GetBacklight()->SetBrightness(0);
            auto single_led = static_cast<SingleLed*>(GetLed());
            if (single_led) {
                single_led->SetSleepMode(true); // 使用专门的呼吸灯模式
            }
        });
        power_save_timer_->OnExitSleepMode([this]() {
            auto display = GetDisplay();
            display->SetChatMessage("system", "");
            display->SetEmotion("neutral");
            GetBacklight()->RestoreBrightness();
            auto single_led = static_cast<SingleLed*>(GetLed());
            if (single_led) {
                single_led->OnStateChanged(); // 重新设置LED状态
            }
        });
        power_save_timer_->OnShutdownRequest([this]() {
            ESP_LOGI(TAG, "节能关机");
            pmic_->DisableCameraLDOs(); // 保持共享电源轨，随后由AXP173执行整机软关机
            pmic_->PowerOff();
        });
        // 设置节能定时器启用状态
        power_save_timer_->SetEnabled(enabled);
    }

    // I2C初始化
    void InitializeI2c() {
        // Initialize I2C peripheral
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = (i2c_port_t)1,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void InitializeAxp173()
    {
        ESP_LOGI(TAG, "Init AXP173");
        pmic_ = new Pmic(i2c_bus_, 0x34);
        g_pmic_ptr = pmic_;
        // 新增：打印AXP173中断状态寄存器
        pmic_->PrintIrqStatusRegs();
    }
    // SPI初始化（用于显示屏）
    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_MOSI_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_CLK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = lcd_.width * lcd_.height * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }
    void UpdateBootHoldPrompt() {
        // The button and hold timer callbacks share the ESP timer task.
        if (boot_pressed_us_ < 0) {
            return;
        }
        const int64_t elapsed = esp_timer_get_time() - boot_pressed_us_;
        power_save_timer_->WakeUp();
        if (elapsed >= kBootResetHoldUs) {
            display_->SetBootPrompt("现在松手进入\n恢复出厂设置");
        } else {
            const int64_t remaining = kBootResetHoldUs - (esp_timer_get_time() - boot_pressed_us_);
            ESP_ERROR_CHECK(esp_timer_start_once(boot_hold_timer_, std::max<int64_t>(1, remaining)));
            display_->SetBootPrompt("现在松手进入\n配网模式");
        }
    }

    void RunBootAction(BootAction action) {
        const bool factory_reset = action == BootAction::FactoryReset;
        if (factory_reset) {
            ESP_LOGW(TAG, "BOOT released: restoring factory settings");
            display_->SetBootPrompt("正在恢复\n出厂设置");
            const bool servo_reset = hardware_.use_modem
                ? one_g_servo::ResetDollConfig() == ESP_OK : RestoreOneGServoDefaults();
            if (!servo_reset || one_g_hardware::ResetConfig() != ESP_OK) {
                display_->SetBootPrompt("配置重置失败");
                vTaskDelay(pdMS_TO_TICKS(1800));
                display_->SetBootPrompt(nullptr);
                boot_reboot_pending_ = false;
                return;
            }
#ifdef CONFIG_USE_CUSTOM_WAKE_WORD
            const auto wake_reset = one_g_wake::ClearOverride(true);
            if (wake_reset != ESP_OK) {
                ESP_LOGE(TAG, "Cannot reset wake word configuration: %s", esp_err_to_name(wake_reset));
            }
#endif
            SsidManager::GetInstance().Clear();
        } else {
            ESP_LOGI(TAG, "BOOT released: entering Wi-Fi configuration");
            display_->SetBootPrompt("正在进入\n配网模式");
            if (!hardware_.use_modem) {
                CenterActiveOneGDollMotion();
            }
        }
        {
            Settings wifi("wifi", true);
            if (factory_reset) {
                wifi.EraseKey("ota_url");
                wifi.EraseKey("ota_auto");
                wifi.EraseKey("max_tx_power");
            }
            wifi.SetInt("force_ap", 1);
        }
        vTaskDelay(pdMS_TO_TICKS(factory_reset ? 3000 : 1000));
        esp_restart();
    }

    void InitializeBootHold() {
        const esp_timer_create_args_t boot_timer_args = {
            .callback = [](void* arg) {
                static_cast<OneGS3CamBoard*>(arg)->UpdateBootHoldPrompt();
            },
            .arg = this,
            .name = "boot_hold",
        };
        ESP_ERROR_CHECK(esp_timer_create(&boot_timer_args, &boot_hold_timer_));
        boot_button_.OnPressDown([this]() {
            if (!boot_reboot_pending_) {
                boot_pressed_us_ = esp_timer_get_time();
                ESP_ERROR_CHECK(esp_timer_start_once(boot_hold_timer_, kBootWifiHoldUs));
            }
        });
        boot_button_.OnPressUp([this]() {
            if (boot_pressed_us_ < 0) {
                return;
            }
            esp_timer_stop(boot_hold_timer_);
            const int64_t elapsed = esp_timer_get_time() - boot_pressed_us_;
            boot_pressed_us_ = -1;
            // The prompt timer may still be queued when the button is released.
            const BootAction action = elapsed >= kBootResetHoldUs ? BootAction::FactoryReset :
                                      elapsed >= kBootWifiHoldUs ? BootAction::WifiConfig : BootAction::None;
            if (action != BootAction::None) {
                boot_reboot_pending_ = true;
                Application::GetInstance().Schedule([this, action]() { RunBootAction(action); });
            }
        });
    }

    // 按钮初始化
    void InitializeButtons() {
        InitializeBootHold();
        // BOOT 在启动时配置网络，运行时降低音量。
        boot_button_.OnClick([this]() {
            if (boot_reboot_pending_) {
                return;
            }
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                if (hardware_.use_modem) {
                    SwitchNetworkType();
                } else {
                    boot_reboot_pending_ = true;
                    app.Schedule([this]() { RunBootAction(BootAction::WifiConfig); });
                }
                return;
            }
            power_save_timer_->WakeUp();
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() - 10;
            if (volume < 0) {
                volume = 0;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });

#if CONFIG_USE_DEVICE_AEC
        boot_button_.OnDoubleClick([this]() {
            auto& app = Application::GetInstance();
            if (!boot_reboot_pending_ && app.GetDeviceState() == kDeviceStateIdle) {
                app.SetAecMode(app.GetAecMode() == kAecOff ? kAecOnDeviceSide : kAecOff);
            }
        });
#endif

        // 右按钮音量+
        volume_up_button_.OnClick([this]() {
            power_save_timer_->WakeUp();
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() + 10;
            if (volume > 100) {
                volume = 100;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });
        
        // 长按右按钮静音
        volume_up_button_.OnLongPress([this]() {
            power_save_timer_->WakeUp();
            GetAudioCodec()->SetOutputVolume(0);
            GetDisplay()->ShowNotification(Lang::Strings::MUTED); 
        });
        // 唤醒/打断对话由AXP173 PEK短按中断处理。
    }

    // 显示屏初始化（通用SPI IO + panel创建）
    void InitializeDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = 0;
        io_config.pclk_hz = lcd_.clock_hz;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        ESP_LOGD(TAG, "Install LCD driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.rgb_ele_order = lcd_.bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;

        ESP_LOGI(TAG, "LCD panel %u, %dx%d, dual_screen=%d", static_cast<unsigned>(hardware_.panel),
                 lcd_.width, lcd_.height, hardware_.dual_screen);
        switch (hardware_.panel) {
            case one_g_hardware::Panel::Gc9d01:
                ESP_ERROR_CHECK(esp_lcd_new_panel_gc9d01n(panel_io, &panel_config, &panel));
                break;
            case one_g_hardware::Panel::Gc9a01:
                ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(panel_io, &panel_config, &panel));
                break;
            default:
                ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));
                break;
        }

        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, lcd_.invert_colors);
        esp_lcd_panel_swap_xy(panel, lcd_.swap_xy);
        esp_lcd_panel_mirror(panel, lcd_.mirror_x, lcd_.mirror_y);

#ifdef CONFIG_ONE_G_ANIMATED_FACE
#ifdef CONFIG_ONE_G_EYE_BITMAP
        display_ = new OneGBitmapEyeDisplay(panel_io, panel,
                                    lcd_.width, lcd_.height, lcd_.offset_x, lcd_.offset_y, lcd_.mirror_x, lcd_.mirror_y, lcd_.swap_xy);
#elif defined(CONFIG_ONE_G_EYE_NEZHA)
        display_ = new OneGNezhaDisplay(panel_io, panel,
                                    lcd_.width, lcd_.height, lcd_.offset_x, lcd_.offset_y, lcd_.mirror_x, lcd_.mirror_y, lcd_.swap_xy);
#elif defined(CONFIG_ONE_G_EYE_LOGO)
        display_ = new OneGLogoDisplay(panel_io, panel,
                                    lcd_.width, lcd_.height, lcd_.offset_x, lcd_.offset_y, lcd_.mirror_x, lcd_.mirror_y, lcd_.swap_xy);
#elif defined(CONFIG_ONE_G_EYE_CAT_GIF)
        display_ = new OneGMaterialEyeDisplay(panel_io, panel,
                                    lcd_.width, lcd_.height, lcd_.offset_x, lcd_.offset_y, lcd_.mirror_x, lcd_.mirror_y, lcd_.swap_xy,
                                    one_g_hardware::CatEyeAssetPrefix(hardware_.dual_screen), 160);
#else
        display_ = new OneGEyeDisplay(panel_io, panel,
                                    lcd_.width, lcd_.height, lcd_.offset_x, lcd_.offset_y, lcd_.mirror_x, lcd_.mirror_y, lcd_.swap_xy,
                                    hardware_.dual_screen);
#endif
#else
        display_ = new OneGLcdDisplay(panel_io, panel,
                                    lcd_.width, lcd_.height, lcd_.offset_x, lcd_.offset_y, lcd_.mirror_x, lcd_.mirror_y, lcd_.swap_xy);
#endif
        display_->SetRoundPanel(lcd_.round);
    }

    void InitializeCamera() {
        static esp_cam_ctlr_dvp_pin_config_t dvp_pin_config = {
            .data_width = CAM_CTLR_DATA_WIDTH_8,
            .data_io = {
                [0] = CAMERA_PIN_D0,
                [1] = CAMERA_PIN_D1,
                [2] = CAMERA_PIN_D2,
                [3] = CAMERA_PIN_D3,
                [4] = CAMERA_PIN_D4,
                [5] = CAMERA_PIN_D5,
                [6] = CAMERA_PIN_D6,
                [7] = CAMERA_PIN_D7,
            },
            .vsync_io = CAMERA_PIN_VSYNC,
            .de_io = CAMERA_PIN_HREF,
            .pclk_io = CAMERA_PIN_PCLK,
            .xclk_io = CAMERA_PIN_XCLK,
        };

        esp_video_init_sccb_config_t sccb_config = {
            .init_sccb = false,  // 不初始化新的 SCCB，使用现有的 I2C 总线
            .i2c_handle = i2c_bus_,  // 使用现有的 I2C 总线句柄
            .freq = 100000,
        };

        camera_ = new PowerManagedCamera(i2c_bus_, dvp_pin_config, CAMERA_PIN_RESET, CAMERA_PIN_PWDN, XCLK_FREQ_HZ, sccb_config.freq);
        // 注册相机电源回调：使用时确认LDO2供电，空闲时保持共享I2C和语音电源稳定
        camera_->SetPowerCallbacks(
            [this]() {
                ESP_LOGI(TAG, "相机上电");
                pmic_->EnableCameraLDOs();
            },
            [this]() {
                ESP_LOGI(TAG, "相机下电");
                pmic_->DisableCameraLDOs();
            }
        );
    }

public:
    void StartNetwork() override {
        if (!hardware_.use_modem) StartOneGInputs();
        DualNetworkBoard::StartNetwork();
        // EnterWifiConfigMode owns the original AP server and never returns.
        if (!hardware_.use_modem) EnableOneGInputActions();
        switch (remote_service_) {
            case RemoteService::Lan: one_g_control::StartLan(); break;
            case RemoteService::Bluetooth: one_g_control::StartBluetooth(); break;
            case RemoteService::None: break;
        }
    }

    // 构造函数
    OneGS3CamBoard() :
                           DualNetworkBoard(ONE_G_UART1_TX_PIN, ONE_G_UART1_RX_PIN, GPIO_NUM_NC,
                                            1, true, one_g_hardware::ActiveConfig().use_modem),
                           boot_button_(BOOT_BUTTON_GPIO, false, kBootLongPressMs),
                           volume_up_button_(!one_g_hardware::ActiveConfig().use_modem &&
                                             one_g_servo::GetDollConfig().foil.enabled
                                             ? GPIO_NUM_NC : VOLUME_UP_BUTTON_GPIO) {
        // Decide once per boot. Keep the portal independent of saved remote
        // settings, including while it briefly tests credentials in AP+STA mode.
        if (!hardware_.use_modem && Settings("wifi").GetInt("force_ap") != 1 &&
            !SsidManager::GetInstance().GetSsidList().empty()) {
            const auto remote = one_g_servo::GetRemoteConfig();
            if (remote.pin) remote_service_ = remote.bluetooth ? RemoteService::Bluetooth : RemoteService::Lan;
        }
        if (remote_service_ != RemoteService::Bluetooth) one_g_control::ReleaseBluetoothMemory();
        InitializeI2c();
        InitializeAxp173();
        InitializePowerSaveTimer();
        InitializeSpi();
        InitializeDisplay();
        InitializeButtons();
        InitializeCamera();
        RegisterOneGS3CamMcpTools(*this);
        if (!hardware_.use_modem) {
            RegisterOneGServoMcpTools();
        }
        GetBacklight()->RestoreBrightness();

        // 新增：初始化AXP173 IRQ GPIO
        gpio_config_t io_conf = {};
        io_conf.intr_type = GPIO_INTR_NEGEDGE;
        io_conf.mode = GPIO_MODE_INPUT;
        io_conf.pin_bit_mask = (1ULL << AXP173_IRQ_GPIO);
        io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        gpio_config(&io_conf);

        axp173_evt_queue = xQueueCreate(2, sizeof(uint32_t));
        gpio_install_isr_service(0);
        gpio_isr_handler_add((gpio_num_t)AXP173_IRQ_GPIO, axp173_irq_isr_handler, (void*)AXP173_IRQ_GPIO);

        // 创建中断处理任务
        xTaskCreate(axp173_irq_task, "axp173_irq_task", 4096, this, 10, NULL);
    }

    ~OneGS3CamBoard() override {
        esp_timer_stop(boot_hold_timer_);
        esp_timer_delete(boot_hold_timer_);
        delete camera_;
    }

    // 获取音频编码器
    virtual AudioCodec* GetAudioCodec() override {
        static AudioCodec* audio_codec = nullptr;
        if (!audio_codec) {
            // 等待音频编解码器上电稳定后再初始化，避免刚上电立即访问I2C导致NACK
            vTaskDelay(pdMS_TO_TICKS(200));
            audio_codec = new CustomAudioCodec(i2c_bus_);
        }
        return audio_codec;
    }

    // 获取LED
    virtual Led* GetLed() override {
        static SingleLed led(BUILTIN_LED_GPIO);
        return &led;
    }

    // 获取显示屏
    virtual Display* GetDisplay() override {
        return display_;
    }
    // 获取背光控制
    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }
    // 获取摄像头
    virtual Camera* GetCamera() override {
        return camera_;
    }

    // 获取pmic指针
    Pmic* GetPmic() { return pmic_; }

    // 获取PowerSaveTimer指针
    virtual PowerSaveTimer* GetPowerSaveTimer() override
    {
        return power_save_timer_;
    }
    // 更新电量与控制休眠
    virtual bool GetBatteryLevel(int &level, bool& charging, bool& discharging) override {
        //static bool last_discharging = false;
        charging = pmic_->IsCharging(); // 判断是否正在充电
        discharging = pmic_->IsDischarging(); // 判断是否正在放电
        if (discharging == false && power_save_timer_->IsEnabled())
        {
            //power_save_timer_->SetEnabled(discharging);
            power_save_timer_->WakeUp();
            //ESP_LOGI(TAG, "未处于放电状态且节能定时器启用，阻止休眠");
            //last_discharging = discharging;
        }

        level = pmic_->GetBatteryLevel();
#if defined(CONFIG_ONE_G_ANIMATED_FACE) && (defined(CONFIG_ONE_G_EYE_NEZHA) || defined(CONFIG_ONE_G_EYE_LOGO) || defined(CONFIG_ONE_G_EYE_CAT_GIF))
        // 复用每秒的电池状态刷新，不新增轮询任务；USB 拔出后隐藏浮层。
        static_cast<OneGMaterialEyeDisplay*>(display_)->SetChargingStatus(
            pmic_->IsVbusPresent(), charging, level);
#elif defined(CONFIG_ONE_G_ANIMATED_FACE) && defined(CONFIG_ONE_G_EYE_VECTOR)
        static_cast<OneGEyeDisplay*>(display_)->SetChargingStatus(
            pmic_->IsVbusPresent(), charging, level);
#endif
        //ESP_LOGI(TAG, "Battery: level=%d%%, charging=%d, discharging=%d, timer_enabled=%d", level, charging, discharging, power_save_timer_->IsEnabled());
        return true;
    }

    virtual void SetPowerSaveMode(bool enabled) override {
        if (!enabled) {
            power_save_timer_->WakeUp();
        }
        if (!one_g_control::LanPowerSave(enabled)) DualNetworkBoard::SetPowerSaveMode(enabled);
        //ESP_LOGI(TAG, "WakeUp WifiBoard: enabled=%d", enabled);
    }

    // Provide a board-level soft power off hook used by centralized MCP tools
    virtual void SoftPowerOff() override {
        if (pmic_) {
            pmic_->DisableCameraLDOs(); // 保持共享电源轨，随后由AXP173执行整机软关机
            pmic_->PowerOff();
        }
    }
};

// 任务处理函数实现（放到完整类定义后）
static void axp173_irq_task(void* arg) {
    OneGS3CamBoard* board = (OneGS3CamBoard*)arg;
    uint32_t io_num;
    while (true) {
        if (xQueueReceive(axp173_evt_queue, &io_num, portMAX_DELAY)) {
            //ESP_LOGI(TAG, "AXP173 IRQ GPIO中断触发，读取寄存器...");
            if (board && board->GetPmic()) {
                // 读取IRQ寄存器（通过新增的public方法）
                uint8_t reg46 = board->GetPmic()->ReadIrqReg46();
                // 先清除已捕获的中断，避免唤醒/对话处理延迟释放IRQ引脚。
                board->GetPmic()->PrintIrqStatusRegs();
                // IRQ22: PEK短按，唤醒/打断对话，不再调整音量。
                if (reg46 & (1 << 1)) {
                    auto* timer = board->GetPowerSaveTimer();
                    if (timer) {
                        timer->WakeUp();
                    }
                    Application::GetInstance().Schedule([]() {
                        auto& app = Application::GetInstance();
                        if (app.GetDeviceState() != kDeviceStateStarting) {
                            app.ToggleChatState();
                        }
                    });
                }
            }
        }
    }
}

DECLARE_BOARD(OneGS3CamBoard);
