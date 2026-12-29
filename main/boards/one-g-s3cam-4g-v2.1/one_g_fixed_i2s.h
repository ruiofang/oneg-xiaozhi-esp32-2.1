#pragma once

#include <audio_codec_data_if.h>
#include <driver/i2s_std.h>
#include <driver/i2s_tdm.h>
#include <esp_check.h>

namespace one_g {

// ES8311 and ES7210 share BCLK/WS. Both use the same 64-bit wire frame,
// even if only the microphones are on. Keep the working duplex format for
// the life of the board, including the interval between sleep and wake-up.
class FixedI2s final : public audio_codec_data_if_t {
public:
    FixedI2s() : audio_codec_data_if_t{} {
        // No set_fmt hook: esp_codec_dev still programs each analog codec,
        // but must not expand the idle speaker DMA to 32-bit stereo on RX open.
        enable = [](const audio_codec_data_if_t* data, esp_codec_dev_type_t type, bool on) {
            auto& bus = *static_cast<const FixedI2s*>(data);
            return bus.SetActive(type, on) == ESP_OK ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_DRV_ERR;
        };
        read = [](const audio_codec_data_if_t* data, uint8_t* buf, int size) {
            size_t count = 0;
            auto rx = static_cast<const FixedI2s*>(data)->rx_;
            auto err = i2s_channel_read(rx, buf, size, &count, 1000);
            return err == ESP_OK && count == static_cast<size_t>(size) ?
                ESP_CODEC_DEV_OK : ESP_CODEC_DEV_DRV_ERR;
        };
        write = [](const audio_codec_data_if_t* data, uint8_t* buf, int size) {
            size_t count = 0;
            auto tx = static_cast<const FixedI2s*>(data)->tx_;
            auto err = i2s_channel_write(tx, buf, size, &count, 1000);
            return err == ESP_OK && count == static_cast<size_t>(size) ?
                ESP_CODEC_DEV_OK : ESP_CODEC_DEV_DRV_ERR;
        };
    }

    void Init(const i2s_chan_config_t& channels, i2s_std_config_t& out, i2s_tdm_config_t& in) {
        // Match the original simultaneous playback/record format. On the wire
        // 2 x 32 = 4 x 16. In DMA only the left 16-bit PCM sample and the
        // selected TDM slots (MIC1, REF, MIC2) are transferred per frame.
        out.slot_cfg.slot_mode = I2S_SLOT_MODE_MONO;
        out.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
        out.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
        out.slot_cfg.ws_width = 32;
        in.slot_cfg.total_slot = 4;
        ESP_ERROR_CHECK(i2s_new_channel(&channels, &tx_, &rx_));
        ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_, &out));
        ESP_ERROR_CHECK(i2s_channel_init_tdm_mode(rx_, &in));
    }

    ~FixedI2s() {
        SetActive(ESP_CODEC_DEV_TYPE_IN_OUT, false);
        if (rx_) i2s_del_channel(rx_);
        if (tx_) i2s_del_channel(tx_);
    }

private:
    // BoxAudioCodec serializes codec enable/disable. TX is the clock master
    // and must keep running as long as RX is running, even with the PA off.
    esp_err_t SetActive(esp_codec_dev_type_t type, bool on) const {
        const unsigned next = on ? active_ | type : active_ & ~type;
        if (next && !tx_running_) {
            ESP_RETURN_ON_ERROR(i2s_channel_enable(tx_), "OneGI2S", "start TX clock");
            tx_running_ = true;
        }
        if ((next ^ active_) & ESP_CODEC_DEV_TYPE_IN) {
            ESP_RETURN_ON_ERROR(on ? i2s_channel_enable(rx_) : i2s_channel_disable(rx_),
                                "OneGI2S", "switch RX");
        }
        active_ = next;
        if (!next && tx_running_) {
            ESP_RETURN_ON_ERROR(i2s_channel_disable(tx_), "OneGI2S", "stop TX clock");
            tx_running_ = false;
        }
        return ESP_OK;
    }

    i2s_chan_handle_t tx_ = nullptr;
    i2s_chan_handle_t rx_ = nullptr;
    mutable unsigned active_ = 0;
    mutable bool tx_running_ = false;
};
}  // namespace one_g
