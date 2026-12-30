#pragma once

#include <esp_afe_config.h>

// ESP-SR 2.2.2 enables and checks WakeNet inside afe_config_init(AFE_TYPE_SR).
// Keep SR array processing and let callers finish configuring the front end
// before the first afe_config_check().
inline afe_config_t* CreateSrConfigWithoutWakeNet(const char* input_format) {
    auto* config = afe_config_alloc();
    if (!config) return nullptr;
    *config = {};
    if (!afe_parse_input_format(input_format, &config->pcm_config)) {
        afe_config_free(config);
        return nullptr;
    }

    // Match the ESP32-S3 high-performance SR defaults used by both paths.
    config->afe_type = AFE_TYPE_SR;
    config->afe_mode = AFE_MODE_HIGH_PERF;
    config->afe_perferred_core = 0;
    config->afe_perferred_priority = 5;
    config->afe_ringbuf_size = 50;
    config->afe_linear_gain = 1.0f;
    config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    config->wakenet_init = false;
    config->aec_init = config->pcm_config.ref_num > 0;
    config->aec_mode = AEC_MODE_SR_HIGH_PERF;
    config->aec_filter_length = 4;
    config->se_init = config->pcm_config.mic_num > 1;
    config->vad_min_speech_ms = 128;
    config->vad_min_noise_ms = 1000;
    config->vad_delay_ms = 128;
    return config;
}
