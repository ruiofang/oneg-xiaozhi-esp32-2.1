#include "esp32_camera.h"
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <unistd.h>
#include "board.h"
#include "display.h"
#include "esp_imgfx_color_convert.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "jpg/image_to_jpeg.h"
#include "linux/videodev2.h"
#include "lvgl_display.h"
#include "mcp_server.h"
#include "system_info.h"

#ifdef CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1
#include "esp_private/esp_cam_dvp.h"
#include "esp_cam_sensor.h"
#include "esp_video_ioctl.h"

// ONE-G V2.1 uses the detected sensor for DVP compatibility settings in both
// automatic and fixed-model builds.
extern "C" esp_cam_sensor_device_t *esp_video_get_dvp_video_device_sensor(void);
#endif

#ifdef CONFIG_XIAOZHI_ENABLE_CAMERA_DEBUG_MODE
#undef LOG_LOCAL_LEVEL
#define LOG_LOCAL_LEVEL MAX(CONFIG_LOG_DEFAULT_LEVEL, ESP_LOG_DEBUG)
#endif  // CONFIG_XIAOZHI_ENABLE_CAMERA_DEBUG_MODE

#if defined(CONFIG_XIAOZHI_ENABLE_ROTATE_CAMERA_IMAGE) || defined(CONFIG_ONE_G_CAMERA_ROTATION_90) || \
    defined(CONFIG_ONE_G_CAMERA_ROTATION_180) || defined(CONFIG_ONE_G_CAMERA_ROTATION_270)
#define ESP32_CAMERA_ROTATE_IMAGE
#ifdef CONFIG_IDF_TARGET_ESP32P4
#include "driver/ppa.h"
#if defined(CONFIG_XIAOZHI_CAMERA_IMAGE_ROTATION_ANGLE_90)
#define IMAGE_ROTATION_ANGLE (PPA_SRM_ROTATION_ANGLE_270)
#elif defined(CONFIG_XIAOZHI_CAMERA_IMAGE_ROTATION_ANGLE_270)
#define IMAGE_ROTATION_ANGLE (PPA_SRM_ROTATION_ANGLE_90)
#else
#error "CONFIG_XIAOZHI_CAMERA_IMAGE_ROTATION_ANGLE is not set"
#endif  // angle
#else   // target
#include "esp_imgfx_rotate.h"
#if defined(CONFIG_ONE_G_CAMERA_ROTATION_180)
#define IMAGE_ROTATION_ANGLE (180)
#elif defined(CONFIG_XIAOZHI_CAMERA_IMAGE_ROTATION_ANGLE_90) || defined(CONFIG_ONE_G_CAMERA_ROTATION_90)
#define IMAGE_ROTATION_ANGLE (90)
#elif defined(CONFIG_XIAOZHI_CAMERA_IMAGE_ROTATION_ANGLE_270) || defined(CONFIG_ONE_G_CAMERA_ROTATION_270)
#define IMAGE_ROTATION_ANGLE (270)
#else
#error "CONFIG_XIAOZHI_CAMERA_IMAGE_ROTATION_ANGLE is not set"
#endif  // angle
#endif  // target
#endif  // ESP32_CAMERA_ROTATE_IMAGE

#include <errno.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <cstdio>
#include <cstring>

#define TAG "Esp32Camera"

static bool ConvertToRgb565(uint8_t* source, uint32_t source_size, v4l2_pix_fmt_t format,
                            uint8_t* output, int16_t width, int16_t height) {
    esp_imgfx_color_convert_cfg_t config = {
        .in_res = {.width = width, .height = height},
        .in_pixel_fmt = static_cast<esp_imgfx_pixel_fmt_t>(format),
        .out_pixel_fmt = ESP_IMGFX_PIXEL_FMT_RGB565_LE,
        .color_space_std = ESP_IMGFX_COLOR_SPACE_STD_BT601,
    };
    esp_imgfx_color_convert_handle_t converter = nullptr;
    auto result = esp_imgfx_color_convert_open(&config, &converter);
    if (result != ESP_IMGFX_ERR_OK || converter == nullptr) {
        ESP_LOGE(TAG, "Cannot open RGB565 converter: %d", result);
        return false;
    }
    esp_imgfx_data_t input = {.data = source, .data_len = source_size};
    esp_imgfx_data_t converted = {.data = output, .data_len = static_cast<uint32_t>(width * height * 2)};
    result = esp_imgfx_color_convert_process(converter, &input, &converted);
    esp_imgfx_color_convert_close(converter);
    if (result != ESP_IMGFX_ERR_OK) {
        ESP_LOGE(TAG, "RGB565 conversion failed: %d", result);
    }
    return result == ESP_IMGFX_ERR_OK;
}

#if defined(CONFIG_CAMERA_SENSOR_SWAP_PIXEL_BYTE_ORDER) || defined(CONFIG_XIAOZHI_ENABLE_CAMERA_ENDIANNESS_SWAP)
#warning \
    "CAMERA_SENSOR_SWAP_PIXEL_BYTE_ORDER or CONFIG_XIAOZHI_ENABLE_CAMERA_ENDIANNESS_SWAP is enabled, which may cause image corruption in YUV422 format!"
#endif

#if CONFIG_XIAOZHI_ENABLE_CAMERA_DEBUG_MODE
#define CAM_PRINT_FOURCC(pixelformat)       \
    char fourcc[5];                         \
    fourcc[0] = pixelformat & 0xFF;         \
    fourcc[1] = (pixelformat >> 8) & 0xFF;  \
    fourcc[2] = (pixelformat >> 16) & 0xFF; \
    fourcc[3] = (pixelformat >> 24) & 0xFF; \
    fourcc[4] = '\0';                       \
    ESP_LOGD(TAG, "FOURCC: '%c%c%c%c'", fourcc[0], fourcc[1], fourcc[2], fourcc[3]);

// for compatibility with old esp_video version
#ifndef MAP_FAILED
#define MAP_FAILED nullptr
#endif

__attribute__((weak)) esp_err_t esp_video_deinit(void) {
    return ESP_ERR_NOT_SUPPORTED;
}
// end of for compatibility with old esp_video version

static void log_available_video_devices() {
    for (int i = 0; i < 50; i++) {
        char path[16];
        snprintf(path, sizeof(path), "/dev/video%d", i);
        int fd = open(path, O_RDONLY);
        if (fd >= 0) {
            ESP_LOGD(TAG, "found video device: %s", path);
            close(fd);
        }
    }
}
#else
#define CAM_PRINT_FOURCC(pixelformat) (void)0;
#endif  // CONFIG_XIAOZHI_ENABLE_CAMERA_DEBUG_MODE

#ifdef CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1
static esp_err_t ApplyOv2640YuyvOrder(esp_cam_sensor_device_t *sensor) {
    // YUYV requires BOTH IMAGE_MODE[0]=0 and CTRL0.VFIRST[4]=0.
    // OV2640 datasheet table 12: DA[0]=0 with C2[4]=1 is YVYU.
    // Keep AWB and its gain application enabled in automatic WB mode;
    // preserve LENC, gamma, exposure controls and all unrelated bits.
    esp_cam_sensor_reg_val_t bank = {.regaddr = 0xff, .value = 0x00};
    esp_err_t ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_S_REG, &bank);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "OV2640 DSP bank select failed: %s", esp_err_to_name(ret));
        return ret;
    }
    const struct { uint32_t address; uint32_t clear_bits; uint32_t set_bits; } settings[] = {
        {0xda, 0x01, 0x00}, // High byte first.
        {0xc2, 0x10, 0x00}, // U before V.
        {0xc3, 0x00, 0x0c}, // AWB + AWB gain enabled.
        {0xc7, 0x40, 0x00}, // Automatic, not a fixed WB preset.
    };
    uint32_t before_values[4] = {}, after_values[4] = {};
    for (size_t i = 0; i < 4; ++i) {
        esp_cam_sensor_reg_val_t before = {.regaddr = settings[i].address, .value = 0};
        ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_G_REG, &before);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "OV2640 color register 0x%02x read failed: %s",
                     (unsigned)before.regaddr, esp_err_to_name(ret));
            return ret;
        }
        esp_cam_sensor_reg_val_t expected = {
            .regaddr = settings[i].address,
            .value = (before.value & ~settings[i].clear_bits) | settings[i].set_bits,
        };
        esp_cam_sensor_reg_val_t actual = {.regaddr = expected.regaddr, .value = 0};
        ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_S_REG, &expected);
        if (ret == ESP_OK) {
            ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_G_REG, &actual);
        }
        if (ret != ESP_OK || actual.value != expected.value) {
            ESP_LOGE(TAG, "OV2640 color register 0x%02x verify failed: got=0x%02x expected=0x%02x err=%s",
                     (unsigned)expected.regaddr, (unsigned)actual.value, (unsigned)expected.value,
                     esp_err_to_name(ret));
            return ret != ESP_OK ? ret : ESP_FAIL;
        }
        before_values[i] = before.value;
        after_values[i] = actual.value;
    }
    ESP_LOGI(TAG, "OV2640 YUYV/auto WB verified: DA=%02x->%02x C2=%02x->%02x C3=%02x->%02x C7=%02x->%02x",
             (unsigned)before_values[0], (unsigned)after_values[0],
             (unsigned)before_values[1], (unsigned)after_values[1],
             (unsigned)before_values[2], (unsigned)after_values[2],
             (unsigned)before_values[3], (unsigned)after_values[3]);
    return ESP_OK;
}

static esp_err_t VerifyGc2145ReferenceColor(esp_cam_sensor_device_t *sensor) {
    // The project build hook replaces the SVGA AWB/CC blocks before the
    // driver programs its reset/init table. Do not replay an AWB LUT here:
    // an overlay would leave entries from the old calibration behind.
    const struct { uint32_t page; uint32_t address; uint32_t value; } checks[] = {
        {1, 0x63, 0x00}, {1, 0x67, 0xb2}, {1, 0x68, 0xac},
        {1, 0x73, 0x00}, {1, 0x74, 0x00}, {1, 0x7f, 0x08},
        {2, 0xc1, 0x50}, {2, 0xc2, 0xf9}, {2, 0xcd, 0x45}, {2, 0xcf, 0x00},
    };
    esp_err_t ret = ESP_OK;
    uint32_t current_page = 0xff;
    for (const auto &check : checks) {
        if (current_page != check.page) {
            esp_cam_sensor_reg_val_t page = {.regaddr = 0xfe, .value = check.page};
            ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_S_REG, &page);
            if (ret != ESP_OK) {
                break;
            }
            current_page = check.page;
        }
        esp_cam_sensor_reg_val_t actual = {.regaddr = check.address, .value = 0};
        ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_G_REG, &actual);
        if (ret != ESP_OK || actual.value != check.value) {
            ESP_LOGE(TAG, "GC2145 reference color mismatch: page=%u reg=%02x got=%02x expected=%02x err=%s",
                     (unsigned)check.page, (unsigned)check.address, (unsigned)actual.value,
                     (unsigned)check.value, esp_err_to_name(ret));
            if (ret == ESP_OK) {
                ret = ESP_FAIL;
            }
            break;
        }
    }
    esp_cam_sensor_reg_val_t page = {.regaddr = 0xfe, .value = 0x00};
    const esp_err_t restore = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_S_REG, &page);
    if (ret != ESP_OK || restore != ESP_OK) {
        return ret != ESP_OK ? ret : restore;
    }
    ESP_LOGI(TAG, "GC2145 reference AWB/CC verified: RGB565 800x600, native timing preserved");
    return ESP_OK;
}

static esp_err_t ApplyGc2145ReferenceClock(esp_cam_sensor_device_t *sensor) {
    // Match the FINAL clock setting in docs/webserver_camera's GC2145
    // initialization table (not its earlier FA=0x00 entry). FA[7:4] is the
    // divider and FA[3:0] is clock duty. Apply after set_format(), before
    // STREAMON; changing only the software image size cannot lower PCLK.
    esp_cam_sensor_reg_val_t page = {.regaddr = 0xfe, .value = 0x00};
    esp_cam_sensor_reg_val_t before = {.regaddr = 0xfa, .value = 0};
    esp_cam_sensor_reg_val_t divider = {.regaddr = 0xfa, .value = 0x10};
    esp_cam_sensor_reg_val_t actual = {.regaddr = 0xfa, .value = 0};
    esp_err_t ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_S_REG, &page);
    if (ret == ESP_OK) {
        ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_G_REG, &before);
    }
    if (ret == ESP_OK) {
        ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_S_REG, &divider);
    }
    if (ret == ESP_OK) {
        ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_G_REG, &actual);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "GC2145 reference clock configuration failed: %s", esp_err_to_name(ret));
        return ret;
    }
    if (actual.value != divider.value) {
        ESP_LOGE(TAG, "GC2145 clock divider readback failed: FA=0x%02x expected=0x10",
                 (unsigned)actual.value);
        return ESP_FAIL;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_LOGI(TAG, "GC2145 webserver reference clock: FA=0x%02x -> 0x10 (verified)",
             (unsigned)before.value);
    return ESP_OK;
}

static constexpr uint32_t kOv5640ReferenceXclkHz = 20000000;

static esp_err_t ApplyOv5640ReferenceTiming(esp_cam_sensor_device_t *sensor) {
    // docs/webserver_camera's OV5640 raw SVGA path uses
    // set_pll(false, 10, 1, 2, false, 1, true, 2). With 20 MHz XCLK,
    // its calc_sysclk() gives a 10 MHz PCLK (the component table gives
    // 28 MHz at 24 MHz XCLK). Keep the complete PLL/divider combination.
    // Apply after the last set_format(), while the sensor is in standby.
    const esp_cam_sensor_reg_val_t settings[] = {
        {.regaddr = 0x3039, .value = 0x00}, // PLL enabled
        {.regaddr = 0x3034, .value = 0x1a}, // 10-bit internal mode
        {.regaddr = 0x3035, .value = 0x11}, // system divider 1
        {.regaddr = 0x3036, .value = 0x0a}, // PLL multiplier 10
        {.regaddr = 0x3037, .value = 0x02}, // pre-divider 2, root divider 1
        {.regaddr = 0x3108, .value = 0x16}, // PCLK root divider 2
        {.regaddr = 0x3824, .value = 0x02}, // manual PCLK divider 2
        {.regaddr = 0x460c, .value = 0x22}, // enable manual PCLK divider
        {.regaddr = 0x3103, .value = 0x13}, // system clock from PLL
        {.regaddr = 0x4740, .value = 0x21}, // reference VSYNC polarity
        // OV5640 datasheet: 0x30 is YUYV; 0x31 is YVYU, despite the
        // esp_cam_sensor 1.5.2 table's comment claiming it is YUYV.
        {.regaddr = 0x4300, .value = 0x30},
        {.regaddr = 0x501f, .value = 0x00}, // ISP YUV output
    };
    for (auto setting : settings) {
        esp_err_t ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_S_REG, &setting);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "OV5640 reference timing write 0x%04x failed: %s",
                     (unsigned)setting.regaddr, esp_err_to_name(ret));
            return ret;
        }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    for (const auto &setting : settings) {
        esp_cam_sensor_reg_val_t actual = {.regaddr = setting.regaddr, .value = 0};
        esp_err_t ret = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_G_REG, &actual);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "OV5640 reference timing read 0x%04x failed: %s",
                     (unsigned)setting.regaddr, esp_err_to_name(ret));
            return ret;
        }
        if (actual.value != setting.value) {
            ESP_LOGE(TAG, "OV5640 register 0x%04x mismatch: got=0x%02x expected=0x%02x",
                     (unsigned)setting.regaddr, (unsigned)actual.value, (unsigned)setting.value);
            return ESP_FAIL;
        }
    }
    ESP_LOGI(TAG, "OV5640 webserver timing verified: XCLK=20 MHz, PCLK=10 MHz (calculated), VSYNC=0x21, YUYV=0x30");
    return ESP_OK;
}
#endif

Esp32Camera::Esp32Camera(const esp_video_init_config_t& config) {
    if (esp_video_init(&config) != ESP_OK) {
        ESP_LOGE(TAG, "esp_video_init failed");
        return;
    }

#ifdef CONFIG_XIAOZHI_ENABLE_CAMERA_DEBUG_MODE
    esp_log_level_set(TAG, ESP_LOG_DEBUG);
#endif  // CONFIG_XIAOZHI_ENABLE_CAMERA_DEBUG_MODE

    const char* video_device_name = nullptr;

    if (false) { /* 用于构建 else if */
    }
#if CONFIG_ESP_VIDEO_ENABLE_MIPI_CSI_VIDEO_DEVICE
    else if (config.csi != nullptr) {
        video_device_name = ESP_VIDEO_MIPI_CSI_DEVICE_NAME;
    }
#endif
#if CONFIG_ESP_VIDEO_ENABLE_DVP_VIDEO_DEVICE
    else if (config.dvp != nullptr) {
        video_device_name = ESP_VIDEO_DVP_DEVICE_NAME;
    }
#endif
#if CONFIG_ESP_VIDEO_ENABLE_HW_JPEG_VIDEO_DEVICE
    else if (config.jpeg != nullptr) {
        video_device_name = ESP_VIDEO_JPEG_DEVICE_NAME;
    }
#endif
#if CONFIG_ESP_VIDEO_ENABLE_SPI_VIDEO_DEVICE
    else if (config.spi != nullptr) {
        video_device_name = ESP_VIDEO_SPI_DEVICE_NAME;
    }
#endif
#if CONFIG_ESP_VIDEO_ENABLE_USB_UVC_VIDEO_DEVICE
    else if (config.usb_uvc != nullptr) {
        video_device_name = ESP_VIDEO_USB_UVC_DEVICE_NAME(config.usb_uvc->uvc.uvc_dev_num);
    }
#endif

    if (video_device_name == nullptr) {
        ESP_LOGE(TAG, "no video device is enabled");
        return;
    }

    // 某些版本/启动时序下，设备节点创建会有延迟：循环等待并尝试期望节点+回退节点
    int open_errno = 0;
    for (int retry = 0; retry < 50 && video_fd_ < 0; ++retry) {  // 最多约1.5s
        int fd = open(video_device_name, O_RDWR);
        if (fd >= 0) {
            video_fd_ = fd;
            break;
        }
        open_errno = errno;

        for (int i = 0; i <= 4 && video_fd_ < 0; ++i) {
            char path[16];
            snprintf(path, sizeof(path), "/dev/video%d", i);
            fd = open(path, O_RDWR);
            if (fd >= 0) {
                ESP_LOGW(TAG, "fallback opened %s (expected %s)", path, video_device_name);
                video_fd_ = fd;
                break;
            }
            open_errno = errno;
        }

        if (video_fd_ < 0) {
            vTaskDelay(pdMS_TO_TICKS(30));
        }
    }

    if (video_fd_ < 0) {
        ESP_LOGE(TAG, "open %s failed finally, errno=%d(%s)", video_device_name, open_errno, strerror(open_errno));
#if CONFIG_XIAOZHI_ENABLE_CAMERA_DEBUG_MODE
        log_available_video_devices();
#endif  // CONFIG_XIAOZHI_ENABLE_CAMERA_DEBUG_MODE
        return;
    }

    struct v4l2_capability cap = {};
    if (ioctl(video_fd_, VIDIOC_QUERYCAP, &cap) != 0) {
        ESP_LOGE(TAG, "VIDIOC_QUERYCAP failed, errno=%d(%s)", errno, strerror(errno));
        close(video_fd_);
        video_fd_ = -1;
        return;
    }

    ESP_LOGD(
        TAG,
        "VIDIOC_QUERYCAP: driver=%s, card=%s, bus_info=%s, version=0x%08lx, capabilities=0x%08lx, device_caps=0x%08lx",
        cap.driver, cap.card, cap.bus_info, cap.version, cap.capabilities, cap.device_caps);

#ifdef CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1
    if (config.dvp != nullptr) {
        // esp_video 1.3.1 uses the board's probe clock for every sensor.
        // Select the working clock before STREAMON. OV5640 raw SVGA uses
        // the board's 20 MHz reference profile instead of the 24 MHz table.
        esp_cam_sensor_format_t sensor_format = {};
        if (ioctl(video_fd_, VIDIOC_G_SENSOR_FMT, &sensor_format) != 0) {
            ESP_LOGE(TAG, "VIDIOC_G_SENSOR_FMT failed, errno=%d(%s)", errno, strerror(errno));
            close(video_fd_);
            video_fd_ = -1;
            return;
        }
        auto *sensor = esp_video_get_dvp_video_device_sensor();
        if (sensor != nullptr) {
            const char *sensor_name = sensor->name != nullptr ? sensor->name : "<unknown>";
            ESP_LOGI(TAG, "Detected DVP sensor: %s, PID=0x%04x", sensor_name, sensor->id.pid);
            sensor_rgb565_byte_swap_ = strcmp(sensor_name, "GC2145") == 0;
            if (sensor_rgb565_byte_swap_) {
                ESP_LOGI(TAG, "GC2145 DVP RGB565 byte swap enabled");
            }
        }
        const bool use_ov5640_reference_timing = sensor != nullptr && sensor->name != nullptr &&
            strcmp(sensor->name, "OV5640") == 0 &&
            sensor_format.format == ESP_CAM_SENSOR_PIXFORMAT_YUV422 &&
            sensor_format.width == 800 && sensor_format.height == 600;
        const uint32_t working_xclk = use_ov5640_reference_timing ? kOv5640ReferenceXclkHz :
            (sensor_format.xclk > 0 ? sensor_format.xclk : config.dvp->xclk_freq);
        if (working_xclk != config.dvp->xclk_freq) {
            esp_err_t ret = esp_cam_ctlr_dvp_output_clock(0, CAM_CLK_SRC_DEFAULT, working_xclk);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "Failed to set sensor XCLK to %lu Hz: %s",
                         (unsigned long)working_xclk, esp_err_to_name(ret));
                close(video_fd_);
                video_fd_ = -1;
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(20));

            // esp_video configures the sensor while probing with the board's
            // initial clock. Reapply the detected mode after changing XCLK so
            // sensors whose PLL/timing depends on XCLK are programmed with
            // the correct input frequency. Apply reference overrides below.
            if (sensor == nullptr) {
                ESP_LOGE(TAG, "Cannot reapply DVP sensor format after XCLK change: sensor is null");
                close(video_fd_);
                video_fd_ = -1;
                return;
            }
            ret = esp_cam_sensor_set_format(sensor, nullptr);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "Failed to reapply sensor format after XCLK change: %s", esp_err_to_name(ret));
                close(video_fd_);
                video_fd_ = -1;
                return;
            }
        }

        if (sensor != nullptr && sensor->name != nullptr && strcmp(sensor->name, "GC2145") == 0) {
            if (ApplyGc2145ReferenceClock(sensor) != ESP_OK) {
                close(video_fd_);
                video_fd_ = -1;
                return;
            }
            if (sensor_format.format == ESP_CAM_SENSOR_PIXFORMAT_RGB565 &&
                sensor_format.width == 800 && sensor_format.height == 600 &&
                VerifyGc2145ReferenceColor(sensor) != ESP_OK) {
                close(video_fd_);
                video_fd_ = -1;
                return;
            }
        }

        if (use_ov5640_reference_timing && ApplyOv5640ReferenceTiming(sensor) != ESP_OK) {
            close(video_fd_);
            video_fd_ = -1;
            return;
        }

        // Apply after the final sensor format initialization and before
        // STREAMON. VIDIOC_S_FMT below only validates the DVP buffer format.
        if (sensor != nullptr && sensor->name != nullptr && strcmp(sensor->name, "OV2640") == 0 &&
            sensor_format.format == ESP_CAM_SENSOR_PIXFORMAT_YUV422) {
            if (ApplyOv2640YuyvOrder(sensor) != ESP_OK) {
                close(video_fd_);
                video_fd_ = -1;
                return;
            }
        }
        ESP_LOGI(TAG, "Detected DVP format: %s, working XCLK=%lu Hz",
                 sensor_format.name, (unsigned long)working_xclk);
    }
#endif

    struct v4l2_format format = {};
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(video_fd_, VIDIOC_G_FMT, &format) != 0) {
        ESP_LOGE(TAG, "VIDIOC_G_FMT failed, errno=%d(%s)", errno, strerror(errno));
        close(video_fd_);
        video_fd_ = -1;
        return;
    }
    ESP_LOGD(TAG, "VIDIOC_G_FMT: pixelformat=0x%08lx, width=%ld, height=%ld", format.fmt.pix.pixelformat,
             format.fmt.pix.width, format.fmt.pix.height);
    CAM_PRINT_FOURCC(format.fmt.pix.pixelformat);

    struct v4l2_format setformat = {};
    setformat.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    setformat.fmt.pix.width = format.fmt.pix.width;
    setformat.fmt.pix.height = format.fmt.pix.height;

    struct v4l2_fmtdesc fmtdesc = {};
    fmtdesc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmtdesc.index = 0;
    uint32_t best_fmt = 0;
    int best_rank = 1 << 30;  // large number

    // 注: 当前版本 esp_video 中 YUV422P 实际输出为 YUYV。
#if defined(ESP32_CAMERA_ROTATE_IMAGE) && defined(CONFIG_SOC_PPA_SUPPORTED)
    auto get_rank = [](uint32_t fmt) -> int {
        switch (fmt) {
            case V4L2_PIX_FMT_RGB24:
                return 0;
            case V4L2_PIX_FMT_RGB565:
            case V4L2_PIX_FMT_RGB565X:
                return 1;
            case V4L2_PIX_FMT_YUV420:
#ifdef CONFIG_XIAOZHI_ENABLE_HARDWARE_JPEG_ENCODER
                return 2;
#else
                // 软件 JPEG 编码器不支持 YUV420 格式
                [[fallthrough]];
#endif  // CONFIG_XIAOZHI_ENABLE_HARDWARE_JPEG_ENCODER
            case V4L2_PIX_FMT_GREY:
            case V4L2_PIX_FMT_YUV422P:
            default:
                return 1 << 29;  // unsupported
        }
    };
#else
    auto get_rank = [](uint32_t fmt) -> int {
        switch (fmt) {
            case V4L2_PIX_FMT_YUV422P:
                return 0;
            case V4L2_PIX_FMT_RGB565:
            case V4L2_PIX_FMT_RGB565X:
                return 1;
            case V4L2_PIX_FMT_RGB24:
                return 2;
#ifdef CONFIG_XIAOZHI_ENABLE_HARDWARE_JPEG_ENCODER
            case V4L2_PIX_FMT_YUV420:
                return 3;
#endif  // CONFIG_XIAOZHI_ENABLE_HARDWARE_JPEG_ENCODER
            case V4L2_PIX_FMT_GREY:
                return 4;
            default:
                return 1 << 29;  // unsupported
        }
    };
#endif
    while (ioctl(video_fd_, VIDIOC_ENUM_FMT, &fmtdesc) == 0) {
        ESP_LOGD(TAG, "VIDIOC_ENUM_FMT: pixelformat=0x%08lx, description=%s", fmtdesc.pixelformat, fmtdesc.description);
        CAM_PRINT_FOURCC(fmtdesc.pixelformat);
        int rank = get_rank(fmtdesc.pixelformat);
        if (rank < best_rank) {
            best_rank = rank;
            best_fmt = fmtdesc.pixelformat;
        }
        fmtdesc.index++;
    }
    if (best_rank < (1 << 29)) {
        setformat.fmt.pix.pixelformat = best_fmt;
        sensor_format_ = best_fmt;
    }

    if (!setformat.fmt.pix.pixelformat) {
        ESP_LOGE(TAG, "no supported pixel format found");
        close(video_fd_);
        video_fd_ = -1;
        sensor_format_ = 0;
        return;
    }

    ESP_LOGD(TAG, "selected pixel format: 0x%08lx", setformat.fmt.pix.pixelformat);

    if (ioctl(video_fd_, VIDIOC_S_FMT, &setformat) != 0) {
        ESP_LOGE(TAG, "VIDIOC_S_FMT failed, errno=%d(%s)", errno, strerror(errno));
        close(video_fd_);
        video_fd_ = -1;
        sensor_format_ = 0;
        return;
    }

#if defined(ESP32_CAMERA_ROTATE_IMAGE) && !defined(CONFIG_ONE_G_CAMERA_ROTATION_180)
    frame_.width = setformat.fmt.pix.height;
    frame_.height = setformat.fmt.pix.width;
#else
    frame_.width = setformat.fmt.pix.width;
    frame_.height = setformat.fmt.pix.height;
#endif
    sensor_frame_width_ = setformat.fmt.pix.width;
    sensor_frame_height_ = setformat.fmt.pix.height;
    ESP_LOGI(TAG, "Camera native frame: sensor=%ux%u output=%ux%u (no scaling)",
             sensor_frame_width_, sensor_frame_height_, frame_.width, frame_.height);

    // 申请缓冲并mmap
    struct v4l2_requestbuffers req = {};
    req.count = strcmp(video_device_name, ESP_VIDEO_MIPI_CSI_DEVICE_NAME) == 0 ? 2 : 1;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(video_fd_, VIDIOC_REQBUFS, &req) != 0) {
        ESP_LOGE(TAG, "VIDIOC_REQBUFS failed");
        close(video_fd_);
        video_fd_ = -1;
        sensor_format_ = 0;
        return;
    }
    mmap_buffers_.resize(req.count);
    for (uint32_t i = 0; i < req.count; i++) {
        struct v4l2_buffer buf = {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (ioctl(video_fd_, VIDIOC_QUERYBUF, &buf) != 0) {
            ESP_LOGE(TAG, "VIDIOC_QUERYBUF failed");
            close(video_fd_);
            video_fd_ = -1;
            sensor_format_ = 0;
            return;
        }
        void* start = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, video_fd_, buf.m.offset);
        if (start == MAP_FAILED) {
            ESP_LOGE(TAG, "mmap failed");
            close(video_fd_);
            video_fd_ = -1;
            sensor_format_ = 0;
            return;
        }
        mmap_buffers_[i].start = start;
        mmap_buffers_[i].length = buf.length;

        if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
            ESP_LOGE(TAG, "VIDIOC_QBUF failed");
            close(video_fd_);
            video_fd_ = -1;
            sensor_format_ = 0;
            return;
        }
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(video_fd_, VIDIOC_STREAMON, &type) != 0) {
        ESP_LOGE(TAG, "VIDIOC_STREAMON failed");
        close(video_fd_);
        video_fd_ = -1;
        sensor_format_ = 0;
        return;
    }

#ifdef CONFIG_ESP_VIDEO_ENABLE_ISP_VIDEO_DEVICE
    // 当启用 ISP 时，ISP 需要一些照片来初始化参数，因此开启后后台拍摄5s照片并丢弃
    xTaskCreate(
        [](void* arg) {
            Esp32Camera* self = static_cast<Esp32Camera*>(arg);
            uint16_t capture_count = 0;
            TickType_t start = xTaskGetTickCount();
            TickType_t duration = 5000 / portTICK_PERIOD_MS;  // 5s
            while ((xTaskGetTickCount() - start) < duration) {
                struct v4l2_buffer buf = {};
                buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                buf.memory = V4L2_MEMORY_MMAP;
                if (ioctl(self->video_fd_, VIDIOC_DQBUF, &buf) != 0) {
                    ESP_LOGE(TAG, "VIDIOC_DQBUF failed during init");
                    vTaskDelay(10 / portTICK_PERIOD_MS);
                    continue;
                }
                if (ioctl(self->video_fd_, VIDIOC_QBUF, &buf) != 0) {
                    ESP_LOGE(TAG, "VIDIOC_QBUF failed during init");
                }
                capture_count++;
            }
            ESP_LOGI(TAG, "Camera init success, captured %d frames in %dms", capture_count,
                     (xTaskGetTickCount() - start) * portTICK_PERIOD_MS);
            self->streaming_on_ = true;
            vTaskDelete(NULL);
        },
        "CameraInitTask", 4096, this, 5, nullptr);
#else
    ESP_LOGI(TAG, "Camera init success");
    streaming_on_ = true;
#endif  // CONFIG_ESP_VIDEO_ENABLE_ISP_VIDEO_DEVICE
}

Esp32Camera::~Esp32Camera() {
    if (streaming_on_ && video_fd_ >= 0) {
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ioctl(video_fd_, VIDIOC_STREAMOFF, &type);
    }
    for (auto& b : mmap_buffers_) {
        if (b.start && b.length) {
            munmap(b.start, b.length);
        }
    }
    if (video_fd_ >= 0) {
        close(video_fd_);
        video_fd_ = -1;
    }
    sensor_format_ = 0;
    esp_video_deinit();
    // PowerManagedCamera destroys this instance after each photo. The frame
    // copy is separate from the MMAP buffers and the LVGL preview copy.
    heap_caps_free(frame_.data);
    frame_.data = nullptr;
    frame_.len = 0;
}

void Esp32Camera::SetExplainUrl(const std::string& url, const std::string& token) {
    explain_url_ = url;
    explain_token_ = token;
}

bool Esp32Camera::Capture() {
    if (encoder_thread_.joinable()) {
        encoder_thread_.join();
    }

    if (!streaming_on_ || video_fd_ < 0) {
        return false;
    }

    // Bound encoder reads by the raw image extent. IDF 5.5.2 reports the
    // configured size for non-JPEG DVP, so a matching bytesused value alone
    // cannot prove that DMA received an intact image.
    const size_t source_width = sensor_frame_width_ ? sensor_frame_width_ : frame_.width;
    const size_t source_height = sensor_frame_height_ ? sensor_frame_height_ : frame_.height;
    size_t expected_frame_len = 0;
    switch (sensor_format_) {
        case V4L2_PIX_FMT_RGB565:
        case V4L2_PIX_FMT_RGB565X:
        case V4L2_PIX_FMT_YUYV:
        case V4L2_PIX_FMT_YUV422P:
            expected_frame_len = source_width * source_height * 2;
            break;
        case V4L2_PIX_FMT_RGB24:
            expected_frame_len = source_width * source_height * 3;
            break;
        case V4L2_PIX_FMT_GREY:
            expected_frame_len = source_width * source_height;
            break;
        default:
            break;  // JPEG/other compressed formats use bytesused.
    }

    for (int i = 0; i < 3; i++) {
        struct v4l2_buffer buf = {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        if (ioctl(video_fd_, VIDIOC_DQBUF, &buf) != 0) {
            ESP_LOGE(TAG, "VIDIOC_DQBUF failed");
            return false;
        }
        // Requeue warm-up frames immediately. Without this, the single DVP
        // MMAP buffer is unavailable while the first two frames are dropped,
        // so the driver falls back to its internal backup buffer.
        if (i < 2) {
            if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
                ESP_LOGE(TAG, "VIDIOC_QBUF failed while discarding warm-up frame");
                return false;
            }
            continue;
        }
        if (i == 2) {
            if (expected_frame_len && buf.bytesused < expected_frame_len) {
                ESP_LOGE(TAG, "short camera frame: bytesused=%lu expected=%lu flags=0x%lx",
                         (unsigned long)buf.bytesused, (unsigned long)expected_frame_len,
                         (unsigned long)buf.flags);
                ioctl(video_fd_, VIDIOC_QBUF, &buf);
                return false;
            }
            // 保存帧副本到PSRAM
            if (frame_.data) {
                heap_caps_free(frame_.data);
                frame_.data = nullptr;
                frame_.format = 0;
            }
            frame_.len = expected_frame_len ? expected_frame_len : buf.bytesused;
            frame_.data = (uint8_t*)heap_caps_malloc(frame_.len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!frame_.data) {
                ESP_LOGE(TAG, "alloc frame copy failed");
                if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
                    ESP_LOGE(TAG, "Cleanup: VIDIOC_QBUF failed");
                }
                return false;
            }

            ESP_LOGW(TAG, "mmap_buffers_[buf.index].length = %d, sensor_width = %u, sensor_height = %u",
                     mmap_buffers_[buf.index].length, sensor_frame_width_, sensor_frame_height_);
            ESP_LOG_BUFFER_HEXDUMP(TAG, mmap_buffers_[buf.index].start, MIN(mmap_buffers_[buf.index].length, 256),
                                   ESP_LOG_DEBUG);

            switch (sensor_format_) {
                case V4L2_PIX_FMT_RGB565:
                case V4L2_PIX_FMT_RGB24:
                case V4L2_PIX_FMT_YUYV:
                case V4L2_PIX_FMT_YUV420:
                case V4L2_PIX_FMT_GREY:
#ifdef CONFIG_XIAOZHI_ENABLE_CAMERA_ENDIANNESS_SWAP
                {
                    auto src16 = (uint16_t*)mmap_buffers_[buf.index].start;
                    auto dst16 = (uint16_t*)frame_.data;
                    size_t count = frame_.len / 2;
                    for (size_t i = 0; i < count; i++) {
                        dst16[i] = __builtin_bswap16(src16[i]);
                    }
                }
#elif defined(CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1)
                    if (sensor_format_ == V4L2_PIX_FMT_RGB565 && sensor_rgb565_byte_swap_) {
                        const auto *src = static_cast<const uint8_t *>(mmap_buffers_[buf.index].start);
                        auto *dst = static_cast<uint8_t *>(frame_.data);
                        for (size_t i = 0; i + 1 < frame_.len; i += 2) {
                            dst[i] = src[i + 1];
                            dst[i + 1] = src[i];
                        }
                    } else {
                        memcpy(frame_.data, mmap_buffers_[buf.index].start,
                               MIN((size_t)buf.bytesused, frame_.len));
                    }
#else
                    memcpy(frame_.data, mmap_buffers_[buf.index].start,
                           MIN((size_t)buf.bytesused, frame_.len));
#endif  // CONFIG_XIAOZHI_ENABLE_CAMERA_ENDIANNESS_SWAP
                    frame_.format = sensor_format_;
                    break;
                case V4L2_PIX_FMT_YUV422P: {
                    // 这个格式是 422 YUYV，不是 planer
                    frame_.format = V4L2_PIX_FMT_YUYV;
#ifdef CONFIG_XIAOZHI_ENABLE_CAMERA_ENDIANNESS_SWAP
                    {
                        auto src16 = (uint16_t*)mmap_buffers_[buf.index].start;
                        auto dst16 = (uint16_t*)frame_.data;
                        size_t count = frame_.len / 2;
                        for (size_t i = 0; i < count; i++) {
                            dst16[i] = __builtin_bswap16(src16[i]);
                        }
                    }
#else
                    memcpy(frame_.data, mmap_buffers_[buf.index].start,
                           MIN((size_t)buf.bytesused, frame_.len));
#endif  // CONFIG_XIAOZHI_ENABLE_CAMERA_ENDIANNESS_SWAP
                    break;
                }
                case V4L2_PIX_FMT_RGB565X: {
                    // 大端序的 RGB565 需要转换为小端序
                    // 目前 esp_video 的大小端都会返回格式为 RGB565，不会返回格式为 RGB565X，此 case 用于未来版本兼容
                    auto src16 = (uint16_t*)mmap_buffers_[buf.index].start;
                    auto dst16 = (uint16_t*)frame_.data;
                    size_t pixel_count = frame_.len / 2;
                    for (size_t i = 0; i < pixel_count; i++) {
                        dst16[i] = __builtin_bswap16(src16[i]);
                    }
                    frame_.format = V4L2_PIX_FMT_RGB565;
                    break;
                }
                default:
                    ESP_LOGE(TAG, "unsupported sensor format: 0x%08x", sensor_format_);
                    if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
                        ESP_LOGE(TAG, "Cleanup: VIDIOC_QBUF failed");
                    }
                    return false;
            }

#ifdef ESP32_CAMERA_ROTATE_IMAGE
#ifndef CONFIG_SOC_PPA_SUPPORTED
            using PixelBuffer = std::unique_ptr<uint8_t, decltype(&heap_caps_free)>;
            PixelBuffer rotated(static_cast<uint8_t*>(heap_caps_aligned_alloc(
                                    64, frame_.len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
                                heap_caps_free);
            if (!rotated) {
                ESP_LOGE(TAG, "Failed to allocate memory for rotate image");
                ioctl(video_fd_, VIDIOC_QBUF, &buf);
                return false;
            }

            // YUYV pairs share chroma horizontally. Rotate RGB565 pixels so that
            // turning the frame cannot split a pair or exchange U and V.
            if (frame_.format == V4L2_PIX_FMT_YUYV) {
                if (!ConvertToRgb565(frame_.data, frame_.len, frame_.format, rotated.get(),
                                     sensor_frame_width_, sensor_frame_height_)) {
                    ioctl(video_fd_, VIDIOC_QBUF, &buf);
                    return false;
                }
                auto source = rotated.release();
                rotated.reset(frame_.data);
                frame_.data = source;
                frame_.format = V4L2_PIX_FMT_RGB565;
            }

            esp_imgfx_rotate_cfg_t rotate_cfg = {
                .in_res = {.width = static_cast<int16_t>(sensor_frame_width_),
                           .height = static_cast<int16_t>(sensor_frame_height_)},
                .degree = IMAGE_ROTATION_ANGLE,
            };
            switch (frame_.format) {
                case V4L2_PIX_FMT_RGB565:
                    rotate_cfg.in_pixel_fmt = ESP_IMGFX_PIXEL_FMT_RGB565_LE;
                    break;
                case V4L2_PIX_FMT_GREY:
                    rotate_cfg.in_pixel_fmt = ESP_IMGFX_PIXEL_FMT_Y;
                    break;
                case V4L2_PIX_FMT_RGB24:
                    rotate_cfg.in_pixel_fmt = ESP_IMGFX_PIXEL_FMT_RGB888;
                    break;
                default:
                    ESP_LOGE(TAG, "Unsupported rotation format: 0x%08lx", frame_.format);
                    ioctl(video_fd_, VIDIOC_QBUF, &buf);
                    return false;
            }
            esp_imgfx_rotate_handle_t rotator = nullptr;
            auto result = esp_imgfx_rotate_open(&rotate_cfg, &rotator);
            if (result != ESP_IMGFX_ERR_OK || rotator == nullptr) {
                ESP_LOGE(TAG, "Cannot open image rotator: %d", result);
                ioctl(video_fd_, VIDIOC_QBUF, &buf);
                return false;
            }

            esp_imgfx_data_t input = {.data = frame_.data, .data_len = frame_.len};
            esp_imgfx_data_t output = {.data = rotated.get(), .data_len = frame_.len};
            result = esp_imgfx_rotate_process(rotator, &input, &output);
            esp_imgfx_rotate_close(rotator);
            if (result != ESP_IMGFX_ERR_OK) {
                ESP_LOGE(TAG, "Image rotation failed: %d", result);
                ioctl(video_fd_, VIDIOC_QBUF, &buf);
                return false;
            }

            heap_caps_free(frame_.data);
            frame_.data = rotated.release();
#else   // CONFIG_SOC_PPA_SUPPORTED
            uint8_t* rotate_src = nullptr;

            ppa_srm_color_mode_t ppa_color_mode;
            switch (frame_.format) {
                case V4L2_PIX_FMT_RGB565:
                    rotate_src = (uint8_t*)frame_.data;
                    ppa_color_mode = PPA_SRM_COLOR_MODE_RGB565;
                    break;
                case V4L2_PIX_FMT_RGB24:
                    rotate_src = (uint8_t*)frame_.data;
                    ppa_color_mode = PPA_SRM_COLOR_MODE_RGB888;
                    break;
                case V4L2_PIX_FMT_YUYV: {
                    ESP_LOGW(TAG, "YUYV format is not supported for PPA rotation, using software conversion to RGB888");
                    rotate_src = (uint8_t*)heap_caps_malloc(frame_.width * frame_.height * 3,
                                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    if (rotate_src == nullptr) {
                        ESP_LOGE(TAG, "Failed to allocate memory for rotate image");
                        if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
                            ESP_LOGE(TAG, "Cleanup: VIDIOC_QBUF failed");
                        }
                        return false;
                    }
                    esp_imgfx_color_convert_cfg_t convert_cfg = {
                        .in_res = {.width = static_cast<int16_t>(frame_.width),
                                   .height = static_cast<int16_t>(frame_.height)},
                        .in_pixel_fmt = ESP_IMGFX_PIXEL_FMT_YUYV,
                        .out_pixel_fmt = ESP_IMGFX_PIXEL_FMT_RGB888,
                    };
                    esp_imgfx_color_convert_handle_t convert_handle = nullptr;
                    esp_imgfx_err_t err = esp_imgfx_color_convert_open(&convert_cfg, &convert_handle);
                    if (err != ESP_IMGFX_ERR_OK || convert_handle == nullptr) {
                        ESP_LOGE(TAG, "esp_imgfx_color_convert_open failed");
                        heap_caps_free(rotate_src);
                        rotate_src = nullptr;
                        if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
                            ESP_LOGE(TAG, "Cleanup: VIDIOC_QBUF failed");
                        }
                        return false;
                    }
                    esp_imgfx_data_t convert_input_data = {
                        .data = frame_.data,
                        .data_len = frame_.len,
                    };
                    esp_imgfx_data_t convert_output_data = {
                        .data = rotate_src,
                        .data_len = static_cast<uint32_t>(frame_.width * frame_.height * 3),
                    };
                    err = esp_imgfx_color_convert_process(convert_handle, &convert_input_data, &convert_output_data);
                    if (err != ESP_IMGFX_ERR_OK) {
                        ESP_LOGE(TAG, "esp_imgfx_color_convert_process failed");
                        heap_caps_free(rotate_src);
                        rotate_src = nullptr;
                        esp_imgfx_color_convert_close(convert_handle);
                        convert_handle = nullptr;
                        if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
                            ESP_LOGE(TAG, "Cleanup: VIDIOC_QBUF failed");
                        }
                        return false;
                    }
                    esp_imgfx_color_convert_close(convert_handle);
                    convert_handle = nullptr;
                    ppa_color_mode = PPA_SRM_COLOR_MODE_RGB888;
                    heap_caps_free(frame_.data);
                    frame_.data = rotate_src;
                    frame_.len = frame_.width * frame_.height * 3;
                    break;
                }
                default:
                    ESP_LOGE(TAG, "unsupported sensor format for PPA rotation: 0x%08x", sensor_format_);
                    if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
                        ESP_LOGE(TAG, "Cleanup: VIDIOC_QBUF failed");
                    }
                    return false;
            }

            uint8_t* rotate_dst = (uint8_t*)heap_caps_malloc(
                frame_.width * frame_.height * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT | MALLOC_CAP_CACHE_ALIGNED);
            if (rotate_dst == nullptr) {
                ESP_LOGE(TAG, "Failed to allocate memory for rotate image");
                if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
                    ESP_LOGE(TAG, "Cleanup: VIDIOC_QBUF failed");
                }
                return false;
            }

            ppa_client_handle_t ppa_client = nullptr;
            ppa_client_config_t client_cfg = {
                .oper_type = PPA_OPERATION_SRM,
                .max_pending_trans_num = 1,
            };
            esp_err_t err = ppa_register_client(&client_cfg, &ppa_client);
            if (err != ESP_OK || ppa_client == nullptr) {
                ESP_LOGE(TAG, "ppa_register_client failed: %d", (int)err);
                heap_caps_free(rotate_dst);
                rotate_dst = nullptr;
                if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
                    ESP_LOGE(TAG, "Cleanup: VIDIOC_QBUF failed");
                }
                return false;
            }

            ppa_srm_rotation_angle_t ppa_angle = IMAGE_ROTATION_ANGLE;

            ppa_srm_oper_config_t srm_cfg = {};
            srm_cfg.in.buffer = (void*)rotate_src;
            srm_cfg.in.pic_w = sensor_frame_width_;
            srm_cfg.in.pic_h = sensor_frame_height_;
            srm_cfg.in.block_w = sensor_frame_width_;
            srm_cfg.in.block_h = sensor_frame_height_;
            srm_cfg.in.block_offset_x = 0;
            srm_cfg.in.block_offset_y = 0;
            srm_cfg.in.srm_cm = ppa_color_mode;

            srm_cfg.out.buffer = (void*)rotate_dst;
            srm_cfg.out.buffer_size = frame_.len;
            srm_cfg.out.pic_w = frame_.width;
            srm_cfg.out.pic_h = frame_.height;
            srm_cfg.out.block_offset_x = 0;
            srm_cfg.out.block_offset_y = 0;
            srm_cfg.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;

            // 等比例缩放 1.0
            srm_cfg.scale_x = 1.0f;
            srm_cfg.scale_y = 1.0f;
            srm_cfg.rotation_angle = ppa_angle;
            srm_cfg.mode = PPA_TRANS_MODE_BLOCKING;
            srm_cfg.user_data = nullptr;

            err = ppa_do_scale_rotate_mirror(ppa_client, &srm_cfg);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "ppa_do_scale_rotate_mirror failed: %d", (int)err);
                heap_caps_free(rotate_dst);
                rotate_dst = nullptr;
                (void)ppa_unregister_client(ppa_client);
                if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
                    ESP_LOGE(TAG, "Cleanup: VIDIOC_QBUF failed");
                }
                return false;
            }

            (void)ppa_unregister_client(ppa_client);

            frame_.data = rotate_dst;
            frame_.len = frame_.width * frame_.height * 2;
            frame_.format = V4L2_PIX_FMT_RGB565;
            heap_caps_free(rotate_src);
            rotate_src = nullptr;
#endif  // CONFIG_SOC_PPA_SUPPORTED
#endif  // ESP32_CAMERA_ROTATE_IMAGE
        }

        if (ioctl(video_fd_, VIDIOC_QBUF, &buf) != 0) {
            ESP_LOGE(TAG, "VIDIOC_QBUF failed");
        }
    }

    const bool preview_ok = ShowPreview();
#if CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1
    if (!preview_ok) {
        ESP_LOGW(TAG, "Photo captured, but its LCD preview could not be prepared");
    }
    return true;
#else
    return preview_ok;
#endif
}

bool Esp32Camera::ShowPreview() {
    auto display = dynamic_cast<LvglDisplay*>(Board::GetInstance().GetDisplay());
    if (!display) {
        return true;
    }
    const uint16_t width = frame_.width;
    const uint16_t height = frame_.height;
    const size_t stride = width * 2;
    const size_t size = stride * height;
    if (!frame_.data || size == 0) {
        ESP_LOGE(TAG, "No frame data for preview");
        return false;
    }

    using PixelBuffer = std::unique_ptr<uint8_t, decltype(&heap_caps_free)>;
    PixelBuffer pixels(static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
                       heap_caps_free);
    if (!pixels) {
        ESP_LOGE(TAG, "Failed to allocate memory for preview image");
        return false;
    }

    switch (frame_.format) {
        case V4L2_PIX_FMT_YUYV:
        case V4L2_PIX_FMT_YUV420:
        case V4L2_PIX_FMT_RGB24:
            if (!ConvertToRgb565(frame_.data, frame_.len, frame_.format, pixels.get(), width, height)) {
                return false;
            }
            break;
        case V4L2_PIX_FMT_RGB565:
            if (frame_.len < size) {
                ESP_LOGE(TAG, "Short RGB565 frame for preview");
                return false;
            }
            memcpy(pixels.get(), frame_.data, size);
            break;
        default:
            ESP_LOGE(TAG, "Unsupported preview format: 0x%08lx", frame_.format);
            return false;
    }
    auto image = std::make_unique<LvglAllocatedImage>(pixels.get(), size, width, height, stride,
                                                      LV_COLOR_FORMAT_RGB565);
    pixels.release();
    display->SetPreviewImage(std::move(image));
    return true;
}

bool Esp32Camera::SetHMirror(bool enabled) {
    if (video_fd_ < 0)
        return false;
    struct v4l2_ext_controls ctrls = {};
    struct v4l2_ext_control ctrl = {};
    ctrl.id = V4L2_CID_HFLIP;
    ctrl.value = enabled ? 1 : 0;
    ctrls.ctrl_class = V4L2_CTRL_CLASS_USER;
    ctrls.count = 1;
    ctrls.controls = &ctrl;
    if (ioctl(video_fd_, VIDIOC_S_EXT_CTRLS, &ctrls) != 0) {
        ESP_LOGE(TAG, "set HFLIP failed");
        return false;
    }
    return true;
}

bool Esp32Camera::SetVFlip(bool enabled) {
    if (video_fd_ < 0)
        return false;
    struct v4l2_ext_controls ctrls = {};
    struct v4l2_ext_control ctrl = {};
    ctrl.id = V4L2_CID_VFLIP;
    ctrl.value = enabled ? 1 : 0;
    ctrls.ctrl_class = V4L2_CTRL_CLASS_USER;
    ctrls.count = 1;
    ctrls.controls = &ctrl;
    if (ioctl(video_fd_, VIDIOC_S_EXT_CTRLS, &ctrls) != 0) {
        ESP_LOGE(TAG, "set VFLIP failed");
        return false;
    }
    return true;
}

/**
 * @brief 将摄像头捕获的图像发送到远程服务器进行AI分析和解释
 *
 * 该函数将当前摄像头缓冲区中的图像编码为JPEG格式，并通过HTTP POST请求
 * 以multipart/form-data的形式发送到指定的解释服务器。服务器将根据提供的
 * 问题对图像进行AI分析并返回结果。
 *
 * 实现特点：
 * - 使用独立线程编码JPEG，与主线程分离
 * - 采用分块传输编码(chunked transfer encoding)优化内存使用
 * - 通过队列机制实现编码线程和发送线程的数据同步
 * - 支持设备ID、客户端ID和认证令牌的HTTP头部配置
 *
 * @param question 要向AI提出的关于图像的问题，将作为表单字段发送
 * @return std::string 服务器返回的JSON格式响应字符串
 *         成功时包含AI分析结果，失败时包含错误信息
 *         格式示例：{"success": true, "result": "分析结果"}
 *                  {"success": false, "message": "错误信息"}
 *
 * @note 调用此函数前必须先调用SetExplainUrl()设置服务器URL
 * @note 函数会等待之前的编码线程完成后再开始新的处理
 * @warning 如果摄像头缓冲区为空或网络连接失败，将返回错误信息
 */
std::string Esp32Camera::Explain(const std::string& question) {
    if (explain_url_.empty()) {
        throw std::runtime_error("Image explain URL or token is not set");
    }
    if (frame_.data == nullptr || frame_.len == 0 || frame_.width == 0 || frame_.height == 0) {
        ESP_LOGE(TAG, "cannot explain an empty camera frame: data=%p len=%u size=%ux%u",
                 frame_.data, (unsigned)frame_.len, frame_.width, frame_.height);
        throw std::runtime_error("Camera frame is empty");
    }

    ESP_LOGI(TAG, "JPEG input: format=0x%08x size=%ux%u len=%u, free internal=%u PSRAM=%u",
             frame_.format, frame_.width, frame_.height, (unsigned)frame_.len,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    // Bound the number of JPEG chunks waiting for the transport.
    QueueHandle_t jpeg_queue = xQueueCreate(40, sizeof(JpegChunk));
    if (jpeg_queue == nullptr) {
        ESP_LOGE(TAG, "Failed to create JPEG queue");
        throw std::runtime_error("Failed to create JPEG queue");
    }

    // Construct the transport before starting the encoder. Large RGB565/YUV
    // frames (GC2145/OV5640) make the encoder allocate PSRAM and internal
    // bookkeeping; creating Ml307Http afterwards can fail while its C++
    // condition_variable is allocating a FreeRTOS mutex.
    auto network = Board::GetInstance().GetNetwork();
    auto http = network->CreateHttp(3);
    if (!http) {
        vQueueDelete(jpeg_queue);
        throw std::runtime_error("Failed to create HTTP client");
    }

    // 构造multipart/form-data请求体
    std::string boundary = "----ESP32_CAMERA_BOUNDARY";

    // 配置HTTP客户端，使用分块传输编码
    http->SetHeader("Device-Id", SystemInfo::GetMacAddress().c_str());
    http->SetHeader("Client-Id", Board::GetInstance().GetUuid().c_str());
    if (!explain_token_.empty()) {
        http->SetHeader("Authorization", "Bearer " + explain_token_);
    }
    http->SetHeader("Content-Type", "multipart/form-data; boundary=" + boundary);
    http->SetHeader("Transfer-Encoding", "chunked");
    if (!http->Open("POST", explain_url_)) {
        ESP_LOGE(TAG, "Failed to connect to explain URL");
        vQueueDelete(jpeg_queue);
        throw std::runtime_error("Failed to connect to explain URL");
    }

    // Some transports count HTTP chunk framing in the return value, while
    // ML307 returns only payload bytes. Both must write at least the payload.
    auto write_body = [&http](const char* data, size_t len) {
        const int written = http->Write(data, len);
        return written >= 0 && static_cast<size_t>(written) >= len;
    };

    {
        // 第一块：question字段
        std::string question_field;
        question_field += "--" + boundary + "\r\n";
        question_field += "Content-Disposition: form-data; name=\"question\"\r\n";
        question_field += "\r\n";
        question_field += question + "\r\n";
        if (!write_body(question_field.c_str(), question_field.size())) {
            http->Close();
            vQueueDelete(jpeg_queue);
            throw std::runtime_error("Failed to upload photo question");
        }
    }
    {
        // 第二块：文件字段头部
        std::string file_header;
        file_header += "--" + boundary + "\r\n";
        file_header += "Content-Disposition: form-data; name=\"file\"; filename=\"camera.jpg\"\r\n";
        file_header += "Content-Type: image/jpeg\r\n";
        file_header += "\r\n";
        if (!write_body(file_header.c_str(), file_header.size())) {
            http->Close();
            vQueueDelete(jpeg_queue);
            throw std::runtime_error("Failed to upload photo header");
        }
    }

    // Start JPEG encoding only after the modem transport and multipart
    // headers are ready. This avoids constructing Ml307Http or opening the
    // modem while the large OV5640/GC2145 conversion buffers are live.
    bool encoding_succeeded = false;
    encoder_thread_ = std::thread([this, jpeg_queue, &encoding_succeeded]() {
        uint16_t w = frame_.width ? frame_.width : 320;
        uint16_t h = frame_.height ? frame_.height : 240;
        v4l2_pix_fmt_t enc_fmt = frame_.format;
        encoding_succeeded = image_to_jpeg_cb(
            frame_.data, frame_.len, w, h, enc_fmt, 80,
            [](void* arg, size_t index, const void* data, size_t len) -> size_t {
                auto jpeg_queue = (QueueHandle_t)arg;
                if (data == nullptr || len == 0) {
                    return 0;
                }
                JpegChunk chunk = {.data = (uint8_t*)heap_caps_aligned_alloc(16, len, MALLOC_CAP_SPIRAM), .len = len};
                if (chunk.data == nullptr) {
                    ESP_LOGE(TAG, "alloc JPEG chunk failed: len=%u free PSRAM=%u",
                             (unsigned)len, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
                    return 0;
                }
                memcpy(chunk.data, data, len);
                if (xQueueSend(jpeg_queue, &chunk, portMAX_DELAY) != pdPASS) {
                    heap_caps_free(chunk.data);
                    return 0;
                }
                return len;
            },
            jpeg_queue);
        if (!encoding_succeeded) {
            ESP_LOGE(TAG, "camera frame JPEG encoding failed");
        }
        // Only the producer sends the terminal marker, after encoding has
        // returned. Callback failure must not masquerade as a complete JPEG.
        JpegChunk end = {.data = nullptr, .len = 0};
        xQueueSend(jpeg_queue, &end, portMAX_DELAY);
    });

    // 第三块：JPEG数据
    size_t total_sent = 0;
    bool upload_failed = false;
    while (true) {
        JpegChunk chunk;
        if (xQueueReceive(jpeg_queue, &chunk, portMAX_DELAY) != pdPASS) {
            ESP_LOGE(TAG, "Failed to receive JPEG chunk");
            upload_failed = true;
            continue;
        }
        if (chunk.data == nullptr) {
            break;  // The last chunk
        }
        if (!upload_failed) {
            if (write_body((const char*)chunk.data, chunk.len)) {
                total_sent += chunk.len;
            } else {
                ESP_LOGE(TAG, "Failed to write JPEG chunk: len=%u", (unsigned)chunk.len);
                upload_failed = true;
            }
        }
        // Keep draining after a transport failure so the encoder can finish
        // even when its bounded queue would otherwise be full during join().
        heap_caps_free(chunk.data);
    }
    // Wait for the encoder thread to finish
    encoder_thread_.join();
    // 清理队列
    vQueueDelete(jpeg_queue);

    // join() synchronizes the encoder result before it is read here. Abort
    // incomplete requests without sending a multipart footer or querying an
    // HTTP error that would hide the actual local encoding failure.
    if (!encoding_succeeded) {
        http->Close();
        throw std::runtime_error("Camera JPEG encoding failed");
    }
    if (upload_failed || total_sent == 0) {
        http->Close();
        throw std::runtime_error("Failed to upload photo data");
    }

    {
        // 第四块：multipart尾部
        std::string multipart_footer;
        multipart_footer += "\r\n--" + boundary + "--\r\n";
        if (!write_body(multipart_footer.c_str(), multipart_footer.size())) {
            http->Close();
            throw std::runtime_error("Failed to finish photo upload");
        }
    }
    // 结束块
    if (!write_body("", 0)) {
        http->Close();
        throw std::runtime_error("Failed to finish photo upload");
    }

    const int status_code = http->GetStatusCode();
    if (status_code != 200) {
        ESP_LOGE(TAG, "Failed to upload photo, status code: %d", status_code);
        http->Close();
        throw std::runtime_error("Failed to upload photo");
    }

    std::string result = http->ReadAll();
    http->Close();

    // Get remain task stack size
    size_t remain_stack_size = uxTaskGetStackHighWaterMark(nullptr);
    ESP_LOGI(TAG, "Explain image size=%d bytes, compressed size=%d, remain stack size=%d, question=%s\n%s",
             (int)frame_.len, (int)total_sent, (int)remain_stack_size, question.c_str(), result.c_str());
    return result;
}
