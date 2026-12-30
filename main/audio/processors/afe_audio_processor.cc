#include "afe_audio_processor.h"
#include "afe_sr_config.h"
#include <esp_log.h>

#define PROCESSOR_RUNNING 0x01

#define TAG "AfeAudioProcessor"

#ifdef CONFIG_USE_DEVICE_AEC
namespace {
#ifdef CONFIG_ONE_G_VOICE_INTERRUPT_SENSITIVITY
constexpr int kPlaybackInputGainNumerator = CONFIG_ONE_G_VOICE_INTERRUPT_SENSITIVITY;
constexpr int kPlaybackInputGainDenominator = 100;
static_assert(kPlaybackInputGainNumerator >= 1 && kPlaybackInputGainNumerator <= 100,
    "Voice interruption sensitivity must be between 1 and 100");
#else
// Preserve the existing playback attenuation on other boards.
constexpr int kPlaybackInputGainNumerator = 3;
constexpr int kPlaybackInputGainDenominator = 8;
#endif
}
#endif

AfeAudioProcessor::AfeAudioProcessor()
    : afe_data_(nullptr) {
    event_group_ = xEventGroupCreate();
}

void AfeAudioProcessor::Initialize(AudioCodec* codec, int frame_duration_ms, srmodel_list_t* models_list) {
    codec_ = codec;
    frame_samples_ = frame_duration_ms * 16000 / 1000;

    // Pre-allocate output buffer capacity
    output_buffer_.reserve(frame_samples_);

    int ref_num = codec_->input_reference() ? 1 : 0;
    const bool mixed = codec_->input_microphones_mixed();
    const int mic_num = mixed ? 1 : codec_->input_channels() - ref_num;
    const bool multi_mic = mic_num > 1;

    std::string input_format;
    for (int i = 0; i < codec_->input_channels() - ref_num; i++) {
        input_format.push_back(mixed && i > 0 ? 'N' : 'M');
    }
    for (int i = 0; i < ref_num; i++) {
        input_format.push_back('R');
    }

    srmodel_list_t *models;
    if (models_list == nullptr) {
        models = esp_srmodel_init("model");
    } else {
        models = models_list;
    }

    char* ns_model_name = esp_srmodel_filter(models, ESP_NSNET_PREFIX, NULL);
    char* vad_model_name = esp_srmodel_filter(models, ESP_VADN_PREFIX, NULL);
    
    // VC selects only the first microphone. SR supports array enhancement
    // and combines both microphones into the mono stream sent to the server.
    auto* afe_config = multi_mic
        ? CreateSrConfigWithoutWakeNet(input_format.c_str())
        : afe_config_init(input_format.c_str(), nullptr, AFE_TYPE_VC, AFE_MODE_HIGH_PERF);
    if (!afe_config) {
        ESP_LOGE(TAG, "Failed to configure voice AFE for %s", input_format.c_str());
        return;
    }
    afe_config->aec_mode = multi_mic ? AEC_MODE_SR_HIGH_PERF : AEC_MODE_VOIP_HIGH_PERF;
    afe_config->aec_filter_length = 8; // 更长的滤波器，改善高音量非线性回声消除
    afe_config->se_init = multi_mic;
    afe_config->fixed_first_channel = false;
    afe_config->vad_mode = VAD_MODE_0;
    afe_config->vad_min_noise_ms = 100;
    if (vad_model_name != nullptr) {
        afe_config->vad_model_name = vad_model_name;
    }

    // BSS takes priority over NS in the multi-microphone SR pipeline.
    if (!multi_mic && ns_model_name != nullptr) {
        afe_config->ns_init = true;
        afe_config->ns_model_name = ns_model_name;
        afe_config->afe_ns_mode = AFE_NS_MODE_NET;
    } else {
        afe_config->ns_init = false;
    }

    afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

#ifdef CONFIG_USE_DEVICE_AEC
    afe_config->aec_init = codec_->input_reference();
    ESP_LOGI(TAG, "Playback microphone gain: %d/%d (lower = less sensitive voice interruption)",
        kPlaybackInputGainNumerator, kPlaybackInputGainDenominator);
    afe_config->vad_init = false;
    // 启用AGC，对AEC处理后的信号进行自动增益控制
    // 低压缩增益 + 保守目标电平，避免放大残留回声
    afe_config->agc_init = true;
    afe_config->agc_mode = AFE_AGC_MODE_WEBRTC;
    afe_config->agc_compression_gain_db = 3;   // 最大3dB增益，最小化残留回声放大
    afe_config->agc_target_level_dbfs = 9;     // 目标-9dBFS，保守输出电平
#else
    afe_config->aec_init = false;
    afe_config->vad_init = true;
    afe_config->agc_init = false;
#endif

    afe_config = afe_config_check(afe_config);
    ESP_LOGI(TAG, "AFE type=%s, input_format=%s, mic_num=%d, ref_num=%d, se_init=%d, aec_init=%d, wakenet_init=%d",
        afe_config->afe_type == AFE_TYPE_SR ? "SR" : "VC", input_format.c_str(),
        afe_config->pcm_config.mic_num, afe_config->pcm_config.ref_num,
        afe_config->se_init, afe_config->aec_init, afe_config->wakenet_init);
    afe_iface_ = const_cast<esp_afe_sr_iface_t*>(esp_afe_handle_from_config(afe_config));
    if (afe_iface_) afe_data_ = afe_iface_->create_from_config(afe_config);
    afe_config_free(afe_config);
    if (!afe_data_) {
        ESP_LOGE(TAG, "Failed to create voice AFE");
        return;
    }
    
    xTaskCreate([](void* arg) {
        auto this_ = (AfeAudioProcessor*)arg;
        this_->AudioProcessorTask();
        vTaskDelete(NULL);
    }, "audio_communication", 4096, this, 9, NULL);
}

AfeAudioProcessor::~AfeAudioProcessor() {
    if (afe_data_ != nullptr) {
        afe_iface_->destroy(afe_data_);
    }
    vEventGroupDelete(event_group_);
}

size_t AfeAudioProcessor::GetFeedSize() {
    if (afe_data_ == nullptr) {
        return 0;
    }
    return afe_iface_->get_feed_chunksize(afe_data_);
}

void AfeAudioProcessor::Feed(std::vector<int16_t>&& data) {
    if (afe_data_ == nullptr) {
        return;
    }
    afe_iface_->feed(afe_data_, data.data());
}

void AfeAudioProcessor::Start() {
    xEventGroupSetBits(event_group_, PROCESSOR_RUNNING);
}

void AfeAudioProcessor::Stop() {
    xEventGroupClearBits(event_group_, PROCESSOR_RUNNING);
    if (afe_data_ != nullptr) {
        afe_iface_->reset_buffer(afe_data_);
    }
}

bool AfeAudioProcessor::IsRunning() {
    return xEventGroupGetBits(event_group_) & PROCESSOR_RUNNING;
}

void AfeAudioProcessor::OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) {
    output_callback_ = callback;
}

void AfeAudioProcessor::OnVadStateChange(std::function<void(bool speaking)> callback) {
    vad_state_change_callback_ = callback;
}

void AfeAudioProcessor::AudioProcessorTask() {
    auto fetch_size = afe_iface_->get_fetch_chunksize(afe_data_);
    auto feed_size = afe_iface_->get_feed_chunksize(afe_data_);
    ESP_LOGI(TAG, "Audio communication task started, feed size: %d fetch size: %d",
        feed_size, fetch_size);

    while (true) {
        xEventGroupWaitBits(event_group_, PROCESSOR_RUNNING, pdFALSE, pdTRUE, portMAX_DELAY);

        auto res = afe_iface_->fetch_with_delay(afe_data_, portMAX_DELAY);
        if ((xEventGroupGetBits(event_group_) & PROCESSOR_RUNNING) == 0) {
            continue;
        }
        if (res == nullptr || res->ret_value == ESP_FAIL) {
            if (res != nullptr) {
                ESP_LOGI(TAG, "Error code: %d", res->ret_value);
            }
            continue;
        }

        // VAD state change
        if (vad_state_change_callback_) {
            if (res->vad_state == VAD_SPEECH && !is_speaking_) {
                is_speaking_ = true;
                vad_state_change_callback_(true);
            } else if (res->vad_state == VAD_SILENCE && is_speaking_) {
                is_speaking_ = false;
                vad_state_change_callback_(false);
            }
        }

        if (output_callback_) {
            size_t samples = res->data_size / sizeof(int16_t);

#ifdef CONFIG_USE_DEVICE_AEC
            // 播放期间及结束后约200ms的尾音窗口，衰减AEC后的上行信号。
            // 灵敏度越低，残留回声越不容易被服务端判为语音打断。
            if (codec_->IsOutputActive()) {
                for (size_t i = 0; i < samples; i++) {
                    res->data[i] = static_cast<int16_t>(
                        static_cast<int32_t>(res->data[i]) * kPlaybackInputGainNumerator /
                        kPlaybackInputGainDenominator);
                }
            }
#endif

            // Add data to buffer
            output_buffer_.insert(output_buffer_.end(), res->data, res->data + samples);
            
            // Output complete frames when buffer has enough data
            while (output_buffer_.size() >= frame_samples_) {
                if (output_buffer_.size() == frame_samples_) {
                    // If buffer size equals frame size, move the entire buffer
                    output_callback_(std::move(output_buffer_));
                    output_buffer_.clear();
                    output_buffer_.reserve(frame_samples_);
                } else {
                    // If buffer size exceeds frame size, copy one frame and remove it
                    output_callback_(std::vector<int16_t>(output_buffer_.begin(), output_buffer_.begin() + frame_samples_));
                    output_buffer_.erase(output_buffer_.begin(), output_buffer_.begin() + frame_samples_);
                }
            }
        }
    }
}

void AfeAudioProcessor::EnableDeviceAec(bool enable) {
    if (enable) {
#if CONFIG_USE_DEVICE_AEC
        afe_iface_->disable_vad(afe_data_);
        afe_iface_->enable_aec(afe_data_);
#else
        ESP_LOGE(TAG, "Device AEC is not supported");
#endif
    } else {
        afe_iface_->disable_aec(afe_data_);
        afe_iface_->enable_vad(afe_data_);
    }
}
