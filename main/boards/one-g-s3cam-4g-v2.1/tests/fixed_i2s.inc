// Build the actual board adapter with a strict IDF channel double. Only
// channel creation may allocate. Reconfiguring a channel is a compile error.
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <cstring>
using esp_err_t = int;
#include <esp_err.h>
#define ESP_ERROR_CHECK(x) assert((x) == ESP_OK)
#define ESP_RETURN_ON_ERROR(x, ...) do { if ((x) != ESP_OK) return ESP_FAIL; } while (0)
#define ESP_LOGW(...)
#define I2S_DMA_BUFFER_MAX_SIZE 4092
struct Channel { unsigned active_slot; bool running = false; };
using i2s_chan_handle_t = Channel*;
#include "sizes.h"
static Channel tx{1}, rx{3};
static bool sealed = false;
static int deleted = 0;
constexpr unsigned I2S_SLOT_MODE_MONO = 1, I2S_STD_SLOT_LEFT = 1, I2S_SLOT_BIT_WIDTH_32BIT = 32;
struct i2s_chan_config_t {};
struct i2s_std_config_t {
    struct { unsigned slot_mode = 2, slot_mask = 3, slot_bit_width = 0, ws_width = 16; } slot_cfg;
};
struct i2s_tdm_config_t { struct { unsigned total_slot = 0; } slot_cfg; };
static int i2s_new_channel(const i2s_chan_config_t*, Channel** out, Channel** in) {
    assert(!sealed);
    *out = &tx;
    *in = &rx;
    return 0;
}
static int i2s_channel_init_std_mode(Channel* c, const i2s_std_config_t* config) {
    auto& s = config->slot_cfg;
    assert(!sealed && c == &tx && s.slot_mode == 1 && s.slot_mask == 1);
    assert(s.slot_bit_width == 32 && s.ws_width == 32);
    return 0;
}
static int i2s_channel_init_tdm_mode(Channel* c, const i2s_tdm_config_t* config) {
    assert(!sealed && c == &rx && config->slot_cfg.total_slot == 4);
    return 0;
}
static int i2s_channel_enable(Channel* c) {
    assert(!c->running && (c == &tx || tx.running));
    c->running = true;
    return 0;
}
static int i2s_channel_disable(Channel* c) {
    assert(c->running && (c == &rx || !rx.running));
    c->running = false;
    return 0;
}
static int i2s_del_channel(Channel* c) { assert(!c->running); ++deleted; return 0; }
static int i2s_channel_read(Channel* c, void* data, size_t n, size_t* done, unsigned) {
    assert(c == &rx && rx.running && tx.running);
    memset(data, 0x5a, n);
    *done = n;
    return 0;
}
static int i2s_channel_write(Channel* c, const void* data, size_t n, size_t* done, unsigned) {
    assert(c == &tx && tx.running && *static_cast<const uint8_t*>(data) == 0x5a);
    *done = n;
    return 0;
}
#include "one_g_fixed_i2s.h"
#include <esp_codec_dev.h>

// ES8311 provides hardware volume. The software volume fallback is unused.
extern "C" const audio_codec_vol_if_t* audio_codec_new_sw_vol() { assert(false); }
extern "C" int audio_codec_delete_vol_if(const audio_codec_vol_if_t*) { assert(false); }

int main() {
    constexpr unsigned frames = AUDIO_CODEC_DMA_FRAME_NUM, buffers = AUDIO_CODEC_DMA_DESC_NUM;
    Channel old_stereo{2};
    // esp_codec_dev used the 4-channel RX frame on the idle 2-slot transmitter.
    assert(i2s_get_buf_size(&old_stereo, 32, frames) * buffers == 11520);
    assert(i2s_get_buf_size(&tx, 16, frames) * buffers == 2880);
    assert(i2s_get_buf_size(&rx, 16, frames) * buffers == 8640);
    {
        one_g::FixedI2s bus;
        i2s_std_config_t out;
        i2s_tdm_config_t in;
        bus.Init({}, out, in);
        sealed = true;
        const audio_codec_data_if_t* io = &bus;
        assert(!io->set_fmt);
        constexpr auto mic = ESP_CODEC_DEV_TYPE_IN, speaker = ESP_CODEC_DEV_TYPE_OUT;
        audio_codec_if_t chip{};
        chip.set_vol = [](const audio_codec_if_t*, float) { return 0; };
        chip.set_fs = [](const audio_codec_if_t*, esp_codec_dev_sample_info_t* fs) {
            assert(fs->bits_per_sample == 16 && fs->sample_rate == 24000);
            assert((fs->channel == 4 && fs->channel_mask == 7) ||
                   (fs->channel == 1 && fs->channel_mask == 0));
            return 0;
        };
        esp_codec_dev_cfg_t cfg{mic, &chip, io};
        auto adc = esp_codec_dev_new(&cfg);
        cfg.dev_type = speaker;
        auto dac = esp_codec_dev_new(&cfg);
        auto toggle = [&](esp_codec_dev_type_t type, bool on) {
            auto device = type == mic ? adc : dac;
            esp_codec_dev_sample_info_t in_fs{16, 4, 7, 24000, 0}, out_fs{16, 1, 0, 24000, 0};
            auto err = on ? esp_codec_dev_open(device, type == mic ? &in_fs : &out_fs)
                          : esp_codec_dev_close(device);
            assert(err == ESP_CODEC_DEV_OK);
        };
        toggle(mic, true);
        toggle(speaker, true);
        for (int i = 0; i < 1000; ++i) {
            // Startup -> 15 s network wait -> audio power timer -> wake word.
            toggle(mic, false);
            assert(tx.running && !rx.running);
            toggle(speaker, false);
            assert(!tx.running && !rx.running);
            toggle(mic, true);
            uint8_t data[6]{};
            assert(esp_codec_dev_read(adc, data, sizeof(data)) == 0);
            toggle(speaker, true);
            assert(esp_codec_dev_write(dac, data, 2) == 0);
            toggle(speaker, false);
            assert(tx.running && rx.running);
            toggle(mic, false);
            assert(!tx.running && !rx.running);
            toggle(speaker, true);
            assert(tx.running && !rx.running);
            toggle(mic, true);
        }
        esp_codec_dev_delete(dac);
        esp_codec_dev_delete(adc);
    }
    assert(deleted == 2 && !tx.running && !rx.running);
}
