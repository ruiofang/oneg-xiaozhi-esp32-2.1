#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <stddef.h>
#include <string.h>

#include "esp_jpeg_common.h"
#include "esp_jpeg_enc.h"
#if CONFIG_XIAOZHI_ENABLE_HARDWARE_JPEG_ENCODER
#include "driver/jpeg_encode.h"
#endif
#include "image_to_jpeg.h"

#define TAG "image_to_jpeg"

static bool validate_input_buffer(const uint8_t* src, size_t src_len, uint16_t width, uint16_t height,
                                  v4l2_pix_fmt_t format) {
    if (src == nullptr || width == 0 || height == 0) {
        ESP_LOGE(TAG, "invalid JPEG input: src=%p width=%u height=%u", src, width, height);
        return false;
    }

    size_t bytes_per_pixel = 0;
    switch (format) {
        case V4L2_PIX_FMT_GREY:
            bytes_per_pixel = 1;
            break;
        case V4L2_PIX_FMT_RGB565:
        case V4L2_PIX_FMT_YUYV:
        case V4L2_PIX_FMT_UYVY:
        case V4L2_PIX_FMT_YUV422P:
            bytes_per_pixel = 2;
            break;
        case V4L2_PIX_FMT_RGB24:
            bytes_per_pixel = 3;
            break;
        default:
            // Compressed/unknown formats are validated by their encoder.
            return true;
    }

    const size_t required = static_cast<size_t>(width) * static_cast<size_t>(height) * bytes_per_pixel;
    if (src_len < required) {
        ESP_LOGE(TAG, "short JPEG input: len=%u required=%u format=0x%08x",
                 (unsigned)src_len, (unsigned)required, (unsigned)format);
        return false;
    }
    return true;
}

static void* malloc_psram(size_t size) {
    void* p = malloc(size);
    if (p)
        return p;
#if (CONFIG_SPIRAM_SUPPORT && (CONFIG_SPIRAM_USE_CAPS_ALLOC || CONFIG_SPIRAM_USE_MALLOC))
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return NULL;
#endif
}

static __always_inline uint8_t expand_5_to_8(uint8_t v) {
    return (uint8_t)((v << 3) | (v >> 2));
}

static __always_inline uint8_t expand_6_to_8(uint8_t v) {
    return (uint8_t)((v << 2) | (v >> 4));
}

static void rgb565_to_rgb888(const uint8_t* src, uint8_t* dst, size_t pixels) {
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t lo = src[0];
        const uint8_t hi = src[1];
        dst[0] = expand_5_to_8(hi >> 3);
        dst[1] = expand_6_to_8(((hi & 0x07) << 3) | (lo >> 5));
        dst[2] = expand_5_to_8(lo & 0x1F);
        src += 2;
        dst += 3;
    }
}

static uint8_t* convert_input_to_encoder_buf(const uint8_t* src, uint16_t width, uint16_t height, v4l2_pix_fmt_t format,
                                             jpeg_pixel_format_t* out_fmt, int* out_size) {
    // 直接支持的格式：GRAY、RGB888、YCbYCr(YUYV)
    if (format == V4L2_PIX_FMT_GREY) {
        int sz = (int)width * (int)height;
        uint8_t* buf = (uint8_t*)jpeg_calloc_align(sz, 16);
        if (!buf)
            return NULL;
        memcpy(buf, src, sz);
        if (out_fmt)
            *out_fmt = JPEG_PIXEL_FORMAT_GRAY;
        if (out_size)
            *out_size = sz;
        return buf;
    }

    // V4L2 YUYV (Y Cb Y Cr) 可直接作为 JPEG_PIXEL_FORMAT_YCbYCr 输入
    if (format == V4L2_PIX_FMT_YUYV) {
        int sz = (int)width * (int)height * 2;
        uint8_t* buf = (uint8_t*)jpeg_calloc_align(sz, 16);
        if (!buf)
            return NULL;
        memcpy(buf, src, sz);
        if (out_fmt)
            *out_fmt = JPEG_PIXEL_FORMAT_YCbYCr;
        if (out_size)
            *out_size = sz;
        return buf;
    }

    // V4L2 UYVY (Cb Y Cr Y) -> 重排为 YUYV 再作为 YCbYCr 输入
    if (format == V4L2_PIX_FMT_UYVY) {
        int sz = (int)width * (int)height * 2;
        const uint8_t* s = src;
        uint8_t* buf = (uint8_t*)jpeg_calloc_align(sz, 16);
        if (!buf)
            return NULL;
        uint8_t* d = buf;
        for (int i = 0; i < sz; i += 4) {
            // src: Cb, Y0, Cr, Y1 -> dst: Y0, Cb, Y1, Cr
            d[0] = s[1];
            d[1] = s[0];
            d[2] = s[3];
            d[3] = s[2];
            s += 4;
            d += 4;
        }
        if (out_fmt)
            *out_fmt = JPEG_PIXEL_FORMAT_YCbYCr;
        if (out_size)
            *out_size = sz;
        return buf;
    }

    // V4L2 YUV422P (YUV422 Planar) -> 重排为 YUYV (YCbYCr)
    if (format == V4L2_PIX_FMT_YUV422P) {
        int sz = (int)width * (int)height * 2;
        const uint8_t* y_plane = src;
        const uint8_t* u_plane = y_plane + (int)width * (int)height;
        const uint8_t* v_plane = u_plane + ((int)width / 2) * (int)height;
        uint8_t* buf = (uint8_t*)jpeg_calloc_align(sz, 16);
        if (!buf)
            return NULL;
        uint8_t* dst = buf;
        for (int y = 0; y < height; y++) {
            const uint8_t* y_row = y_plane + y * (int)width;
            const uint8_t* u_row = u_plane + y * ((int)width / 2);
            const uint8_t* v_row = v_plane + y * ((int)width / 2);
            for (int x = 0; x < width; x += 2) {
                uint8_t y0 = y_row[x + 0];
                uint8_t y1 = y_row[x + 1];
                uint8_t cb = u_row[x / 2];
                uint8_t cr = v_row[x / 2];
                dst[0] = y0;
                dst[1] = cb;
                dst[2] = y1;
                dst[3] = cr;
                dst += 4;
            }
        }
        if (out_fmt)
            *out_fmt = JPEG_PIXEL_FORMAT_YCbYCr;
        if (out_size)
            *out_size = sz;
        return buf;
    }

    // 其余格式转换为 RGB888
    int rgb_size = (int)width * (int)height * 3;
    uint8_t* rgb = (uint8_t*)jpeg_calloc_align(rgb_size, 16);
    if (!rgb)
        return NULL;

    if (format == V4L2_PIX_FMT_RGB24) {
        // V4L2_RGB24 即 RGB888
        memcpy(rgb, src, rgb_size);
    } else if (format == V4L2_PIX_FMT_RGB565) {
        rgb565_to_rgb888(src, rgb, static_cast<size_t>(width) * height);
    } else {
        // 其他未覆盖格式，清零
        memset(rgb, 0, rgb_size);
    }

    if (out_fmt)
        *out_fmt = JPEG_PIXEL_FORMAT_RGB888;
    if (out_size)
        *out_size = rgb_size;
    return rgb;
}

#if CONFIG_XIAOZHI_ENABLE_HARDWARE_JPEG_ENCODER
static jpeg_encoder_handle_t s_hw_jpeg_handle = NULL;

static bool hw_jpeg_ensure_inited(void) {
    if (s_hw_jpeg_handle) {
        return true;
    }
    jpeg_encode_engine_cfg_t eng_cfg = {
        .intr_priority = 0,
        .timeout_ms = 100,
    };
    esp_err_t er = jpeg_new_encoder_engine(&eng_cfg, &s_hw_jpeg_handle);
    if (er != ESP_OK) {
        ESP_LOGE(TAG, "jpeg_new_encoder_engine failed: %d", (int)er);
        s_hw_jpeg_handle = NULL;
        return false;
    }
    return true;
}

static uint8_t* convert_input_to_hw_encoder_buf(const uint8_t* src, uint16_t width, uint16_t height, v4l2_pix_fmt_t format,
                                                jpeg_enc_input_format_t* out_fmt, int* out_size) {
    if (format == V4L2_PIX_FMT_GREY) {
        int sz = (int)width * (int)height;
        uint8_t* buf = (uint8_t*)malloc_psram(sz);
        if (!buf)
            return NULL;
        memcpy(buf, src, sz);
        if (out_fmt)
            *out_fmt = JPEG_ENCODE_IN_FORMAT_GRAY;
        if (out_size)
            *out_size = sz;
        return buf;
    }

    if (format == V4L2_PIX_FMT_RGB24) {
        int sz = (int)width * (int)height * 3;
        uint8_t* buf = (uint8_t*)malloc_psram(sz);
        if (!buf) {
            ESP_LOGE(TAG, "malloc_psram failed");
            return NULL;
        }
        memcpy(buf, src, sz);
        if (out_fmt)
            *out_fmt = JPEG_ENCODE_IN_FORMAT_RGB888;
        if (out_size)
            *out_size = sz;
        return buf;
    }

    if (format == V4L2_PIX_FMT_RGB565) {
        int sz = (int)width * (int)height * 2;
        uint8_t* buf = (uint8_t*)malloc_psram(sz);
        if (!buf)
            return NULL;
        memcpy(buf, src, sz);
        if (out_fmt)
            *out_fmt = JPEG_ENCODE_IN_FORMAT_RGB565;
        if (out_size)
            *out_size = sz;
        return buf;
    }

    if (format == V4L2_PIX_FMT_YUYV) {
        // 硬件需要 | Y1 V Y0 U | 的“大端”格式，因此需要 bswap16
        int sz = (int)width * (int)height * 2;
        uint16_t* buf = (uint16_t*)malloc_psram(sz);
        if (!buf)
            return NULL;
        const uint16_t* bsrc = (const uint16_t*)src;
        for (int i = 0; i < sz / 2; i++) {
            buf[i] = __builtin_bswap16(bsrc[i]);
        }
        if (out_fmt)
            *out_fmt = JPEG_ENCODE_IN_FORMAT_YUV422;
        if (out_size)
            *out_size = sz;
        return (uint8_t*)buf;
    }

    return NULL;
}

static bool encode_with_hw_jpeg(const uint8_t* src, size_t src_len, uint16_t width, uint16_t height,
                                v4l2_pix_fmt_t format, uint8_t quality, uint8_t** jpg_out, size_t* jpg_out_len) {
    if (!validate_input_buffer(src, src_len, width, height, format)) {
        return false;
    }

    if (quality < 1)
        quality = 1;
    if (quality > 100)
        quality = 100;

    jpeg_enc_input_format_t enc_src_type = JPEG_ENCODE_IN_FORMAT_RGB888;
    int enc_in_size = 0;
    uint8_t* enc_in = convert_input_to_hw_encoder_buf(src, width, height, format, &enc_src_type, &enc_in_size);
    if (!enc_in) {
        ESP_LOGW(TAG, "hw jpeg: unsupported format, fallback to sw");
        return false;
    }

    if (!hw_jpeg_ensure_inited()) {
        free(enc_in);
        return false;
    }

    jpeg_encode_cfg_t enc_cfg = {0};
    enc_cfg.width = width;
    enc_cfg.height = height;
    enc_cfg.src_type = enc_src_type;
    enc_cfg.image_quality = quality;
    enc_cfg.sub_sample = (enc_src_type == JPEG_ENCODE_IN_FORMAT_GRAY) ? JPEG_DOWN_SAMPLING_GRAY : JPEG_DOWN_SAMPLING_YUV422;

    size_t out_cap = (size_t)width * (size_t)height * 3 / 2 + 64 * 1024;
    if (out_cap < 128 * 1024)
        out_cap = 128 * 1024;
    jpeg_encode_memory_alloc_cfg_t jpeg_enc_output_mem_cfg = { .buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER };
    size_t out_cap_aligned = 0;
    uint8_t* outbuf = (uint8_t*)jpeg_alloc_encoder_mem(out_cap, &jpeg_enc_output_mem_cfg, &out_cap_aligned);
    if (!outbuf) {
        free(enc_in);
        ESP_LOGE(TAG, "alloc out buffer failed");
        return false;
    }

    uint32_t out_len = 0;
    esp_err_t er = jpeg_encoder_process(s_hw_jpeg_handle, &enc_cfg, enc_in, (uint32_t)enc_in_size, outbuf, (uint32_t)out_cap_aligned, &out_len);
    free(enc_in);

    if (er != ESP_OK) {
        free(outbuf);
        ESP_LOGE(TAG, "jpeg_encoder_process failed: %d", (int)er);
        return false;
    }

    if (jpg_out && jpg_out_len) {
        *jpg_out = outbuf;
        *jpg_out_len = (size_t)out_len;
        return true;
    }

    free(outbuf);
    return true;
}
#endif // CONFIG_XIAOZHI_ENABLE_HARDWARE_JPEG_ENCODER

static bool encode_with_esp_new_jpeg(const uint8_t* src, size_t src_len, uint16_t width, uint16_t height,
                                     v4l2_pix_fmt_t format, uint8_t quality, uint8_t** jpg_out, size_t* jpg_out_len) {
    if (!validate_input_buffer(src, src_len, width, height, format)) {
        return false;
    }

    if (quality < 1)
        quality = 1;
    if (quality > 100)
        quality = 100;

    jpeg_pixel_format_t enc_src_type = JPEG_PIXEL_FORMAT_RGB888;
    int enc_in_size = 0;
    // Block mode consumes complete MCU rows. Use 4:2:2 (8 rows) so the
    // native GC2145 height of 600 is exact, without a partial 4:2:0 MCU row.
    // Retain the whole-image path for non-MCU-aligned screenshot dimensions.
    const bool rgb565_blocks = format == V4L2_PIX_FMT_RGB565 && width % 16 == 0 && height % 8 == 0;
    uint8_t* enc_in = nullptr;
    if (!rgb565_blocks) {
        enc_in = convert_input_to_encoder_buf(src, width, height, format, &enc_src_type, &enc_in_size);
        if (!enc_in) {
            ESP_LOGE(TAG, "alloc/convert input failed");
            return false;
        }
    }

    jpeg_enc_config_t cfg = DEFAULT_JPEG_ENC_CONFIG();
    cfg.width = width;
    cfg.height = height;
    cfg.src_type = enc_src_type;
    cfg.subsampling = (enc_src_type == JPEG_PIXEL_FORMAT_GRAY) ? JPEG_SUBSAMPLE_GRAY :
                      (rgb565_blocks ? JPEG_SUBSAMPLE_422 : JPEG_SUBSAMPLE_420);
    cfg.quality = quality;
    cfg.rotate = JPEG_ROTATE_0D;
    cfg.task_enable = false;

    jpeg_enc_handle_t h = NULL;
    jpeg_error_t ret = jpeg_enc_open(&cfg, &h);
    if (ret != JPEG_ERR_OK) {
        if (enc_in) {
            jpeg_free_align(enc_in);
        }
        ESP_LOGE(TAG, "jpeg_enc_open failed: %d", (int)ret);
        return false;
    }

    if (rgb565_blocks) {
        enc_in_size = jpeg_enc_get_block_size(h);
        const size_t row_bytes = static_cast<size_t>(width) * 3;
        const size_t image_bytes = row_bytes * height;
        if (enc_in_size <= 0 || static_cast<size_t>(enc_in_size) % row_bytes != 0 ||
            image_bytes % static_cast<size_t>(enc_in_size) != 0) {
            ESP_LOGE(TAG, "invalid RGB565 JPEG block size: %d", enc_in_size);
            jpeg_enc_close(h);
            return false;
        }
        enc_in = static_cast<uint8_t*>(jpeg_calloc_align(enc_in_size, 16));
        if (!enc_in) {
            ESP_LOGE(TAG, "alloc RGB565 JPEG block failed: %d bytes", enc_in_size);
            jpeg_enc_close(h);
            return false;
        }
        ESP_LOGI(TAG, "RGB565 JPEG block input: %ux%u, scratch=%d bytes, subsampling=422",
                 width, height, enc_in_size);
    }

    // 估算输出缓冲区：宽高的 1.5 倍 + 64KB
    size_t out_cap = (size_t)width * (size_t)height * 3 / 2 + 64 * 1024;
    if (out_cap < 128 * 1024)
        out_cap = 128 * 1024;
    uint8_t* outbuf = (uint8_t*)malloc_psram(out_cap);
    if (!outbuf) {
        jpeg_enc_close(h);
        jpeg_free_align(enc_in);
        ESP_LOGE(TAG, "alloc out buffer failed");
        return false;
    }

    int out_len = 0;
    if (rgb565_blocks) {
        const size_t block_pixels = static_cast<size_t>(enc_in_size) / 3;
        const size_t image_pixels = static_cast<size_t>(width) * height;
        for (size_t offset = 0; offset < image_pixels; offset += block_pixels) {
            rgb565_to_rgb888(src + offset * 2, enc_in, block_pixels);
            ret = jpeg_enc_process_with_block(h, enc_in, enc_in_size, outbuf, (int)out_cap, &out_len);
            const bool last = offset + block_pixels == image_pixels;
            if (ret < JPEG_ERR_OK || (last ? ret != JPEG_ERR_OK : static_cast<int>(ret) != enc_in_size)) {
                ESP_LOGE(TAG, "RGB565 JPEG block failed: pixel=%u ret=%d", (unsigned)offset, (int)ret);
                ret = JPEG_ERR_FAIL;
                break;
            }
        }
    } else {
        ret = jpeg_enc_process(h, enc_in, enc_in_size, outbuf, (int)out_cap, &out_len);
    }
    jpeg_enc_close(h);
    jpeg_free_align(enc_in);

    if (ret != JPEG_ERR_OK || out_len <= 0 || static_cast<size_t>(out_len) > out_cap) {
        free(outbuf);
        ESP_LOGE(TAG, "jpeg_enc_process failed: %d, output=%d", (int)ret, out_len);
        return false;
    }

    if (jpg_out && jpg_out_len) {
        *jpg_out = outbuf;
        *jpg_out_len = (size_t)out_len;
        return true;
    }

    free(outbuf);
    return true;
}

bool image_to_jpeg(uint8_t* src, size_t src_len, uint16_t width, uint16_t height, v4l2_pix_fmt_t format,
                   uint8_t quality, uint8_t** out, size_t* out_len) {
#if CONFIG_XIAOZHI_ENABLE_HARDWARE_JPEG_ENCODER
    if (encode_with_hw_jpeg(src, src_len, width, height, format, quality, out, out_len)) {
        return true;
    }
    // Fallback to esp_new_jpeg
#endif
    return encode_with_esp_new_jpeg(src, src_len, width, height, format, quality, out, out_len);
}

bool image_to_jpeg_cb(uint8_t* src, size_t src_len, uint16_t width, uint16_t height, v4l2_pix_fmt_t format,
                      uint8_t quality, jpg_out_cb cb, void* arg) {
    if (!cb) {
        return false;
    }
    uint8_t* jpeg = nullptr;
    size_t jpeg_len = 0;
    if (!image_to_jpeg(src, src_len, width, height, format, quality, &jpeg, &jpeg_len)) {
        return false;
    }

    // The codec retains a complete output buffer. Bound each transport copy
    // instead of duplicating that entire JPEG in the upload queue.
    constexpr size_t chunk_size = 4096;
    for (size_t offset = 0; offset < jpeg_len;) {
        const size_t remaining = jpeg_len - offset;
        const size_t len = remaining < chunk_size ? remaining : chunk_size;
        if (cb(arg, offset, jpeg + offset, len) != len) {
            ESP_LOGE(TAG, "JPEG output callback failed at offset=%u", (unsigned)offset);
            free(jpeg);
            return false;
        }
        offset += len;
    }
    free(jpeg);
    cb(arg, jpeg_len, nullptr, 0);
    return true;
}
