#include "custom_wake_word.h"
#include "audio_service.h"
#include "system_info.h"
#include "assets.h"

#if defined(CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1) && defined(CONFIG_USE_CUSTOM_WAKE_WORD)
#include "boards/one-g-s3cam-4g-v2.1/one_g_wake_word_config.h"
#endif

#include <esp_log.h>
#include <esp_mn_iface.h>
#include <esp_mn_models.h>
#include <esp_mn_speech_commands.h>
#include <cJSON.h>
#include <cmath>
#include <algorithm>


#define TAG "CustomWakeWord"


CustomWakeWord::CustomWakeWord()
    : wake_word_pcm_(), wake_word_opus_() {
}

CustomWakeWord::~CustomWakeWord() {
    Stop();
    shutting_down_ = true;
    while (!afe_task_exited_) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (afe_data_) {
        afe_iface_->destroy(afe_data_);
    }
    if (multinet_model_data_ != nullptr && multinet_ != nullptr) {
        multinet_->destroy(multinet_model_data_);
        multinet_model_data_ = nullptr;
    }

    if (wake_word_encode_task_stack_ != nullptr) {
        heap_caps_free(wake_word_encode_task_stack_);
    }

    if (wake_word_encode_task_buffer_ != nullptr) {
        heap_caps_free(wake_word_encode_task_buffer_);
    }

    if (owns_models_ && models_ != nullptr) {
        esp_srmodel_deinit(models_);
    }
}

void CustomWakeWord::ParseWakenetModelConfig() {
    // Read index.json
    auto& assets = Assets::GetInstance();
    void* ptr = nullptr;
    size_t size = 0;
    if (!assets.GetAssetData("index.json", ptr, size)) {
        ESP_LOGE(TAG, "Failed to read index.json");
        return;
    }
    cJSON* root = cJSON_ParseWithLength(static_cast<char*>(ptr), size);
    if (root == nullptr) {
        ESP_LOGE(TAG, "Failed to parse index.json");
        return;
    }
    cJSON* multinet_model = cJSON_GetObjectItem(root, "multinet_model");
    if (cJSON_IsObject(multinet_model)) {
        cJSON* language = cJSON_GetObjectItem(multinet_model, "language");
        cJSON* duration = cJSON_GetObjectItem(multinet_model, "duration");
        cJSON* threshold = cJSON_GetObjectItem(multinet_model, "threshold");
        cJSON* commands = cJSON_GetObjectItem(multinet_model, "commands");
        if (cJSON_IsString(language)) {
            language_ = language->valuestring;
        }
        if (cJSON_IsNumber(duration)) {
            duration_ = duration->valueint;
        }
        if (cJSON_IsNumber(threshold)) {
            threshold_ = threshold->valuedouble;
        }
        if (cJSON_IsArray(commands)) {
            for (int i = 0; i < cJSON_GetArraySize(commands); i++) {
                cJSON* command = cJSON_GetArrayItem(commands, i);
                if (cJSON_IsObject(command)) {
                    cJSON* command_name = cJSON_GetObjectItem(command, "command");
                    cJSON* text = cJSON_GetObjectItem(command, "text");
                    cJSON* action = cJSON_GetObjectItem(command, "action");
                    if (cJSON_IsString(command_name) && cJSON_IsString(text) && cJSON_IsString(action)) {
                        commands_.push_back({command_name->valuestring, text->valuestring, action->valuestring});
                        ESP_LOGI(TAG, "Command: %s, Text: %s, Action: %s", command_name->valuestring, text->valuestring, action->valuestring);
                    }
                }
            }
        }
    }
    cJSON_Delete(root);
}


bool CustomWakeWord::Initialize(AudioCodec* codec, srmodel_list_t* models_list) {
    codec_ = codec;
    commands_.clear();

    if (models_list == nullptr) {
        owns_models_ = true;
        language_ = "cn";
        models_ = esp_srmodel_init("model");
#ifdef CONFIG_CUSTOM_WAKE_WORD
        threshold_ = CONFIG_CUSTOM_WAKE_WORD_THRESHOLD / 100.0f;
        commands_.push_back({CONFIG_CUSTOM_WAKE_WORD, CONFIG_CUSTOM_WAKE_WORD_DISPLAY, "wake"});
#endif
    } else {
        models_ = models_list;
        ParseWakenetModelConfig();
    }

    if (models_ == nullptr || models_->num == -1) {
        ESP_LOGE(TAG, "Failed to initialize wakenet model");
        return false;
    }

    // 初始化 multinet (命令词识别)
    mn_name_ = esp_srmodel_filter(models_, ESP_MN_PREFIX, language_.c_str());
    if (mn_name_ == nullptr) {
        ESP_LOGW(TAG, "Language '%s' multinet not found, falling back to any multinet model", language_.c_str());
        mn_name_ = esp_srmodel_filter(models_, ESP_MN_PREFIX, NULL);
    }
    if (mn_name_ == nullptr) {
        ESP_LOGE(TAG, "Failed to initialize multinet, mn_name is nullptr");
        ESP_LOGI(TAG, "Please refer to https://pcn7cs20v8cr.feishu.cn/wiki/CpQjwQsCJiQSWSkYEvrcxcbVnwh to add custom wake word");
        return false;
    }

    multinet_ = esp_mn_handle_from_name(mn_name_);
    if (!multinet_) {
        return false;
    }
    multinet_model_data_ = multinet_->create(mn_name_, duration_);
    if (!multinet_model_data_) {
        return false;
    }
    multinet_->set_det_threshold(multinet_model_data_, threshold_);
    auto install_commands = [this](bool allow_invalid) {
        esp_mn_commands_clear();
        for (size_t i = 0; i < commands_.size(); ++i) {
            const auto result = esp_mn_commands_add(i + 1, commands_[i].command.c_str());
            if (result != ESP_OK && !allow_invalid) {
                return false;
            }
        }
        return esp_mn_commands_update() == nullptr;
    };

    bool installed_override = false;
#if defined(CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1) && defined(CONFIG_USE_CUSTOM_WAKE_WORD)
    if (const auto saved = one_g_wake::ReadOverride()) {
        auto defaults = commands_;
        const auto wake = std::find_if(commands_.begin(), commands_.end(), [](const Command& item) {
            return item.action == "wake";
        });
        const bool duplicate = std::any_of(commands_.begin(), commands_.end(), [&](const Command& item) {
            return (wake == commands_.end() || &item != &*wake) && item.command == saved->command;
        });
        if (!duplicate) {
            const Command configured{saved->command, saved->text, "wake"};
            if (wake == commands_.end()) {
                commands_.push_back(configured);
            } else {
                *wake = configured;
            }
            installed_override = install_commands(false);
        }
        if (installed_override) {
            ESP_LOGI(TAG, "Using saved wake word: %s", saved->command.c_str());
        } else {
            commands_ = std::move(defaults);
            ESP_LOGW(TAG, "Saved wake word rejected by MultiNet; using the default commands");
            const auto result = one_g_wake::ClearOverride();
            if (result != ESP_OK) {
                ESP_LOGW(TAG, "Cannot clear rejected wake word: %s", esp_err_to_name(result));
            }
        }
    }
#endif
    if (!installed_override) {
        install_commands(true);
    }
    
    multinet_->print_active_speech_commands(multinet_model_data_);
    const int refs = codec_->input_reference() ? 1 : 0;
    const bool mixed = codec_->input_microphones_mixed();
    const int mics = mixed ? 1 : codec_->input_channels() - refs;
    std::string format;
    for (int i = 0; i < codec_->input_channels() - refs; ++i) {
        format += mixed && i > 0 ? 'N' : 'M';
    }
    if (refs) format += 'R';
    auto* config = afe_config_init(format.c_str(), nullptr, AFE_TYPE_SR, AFE_MODE_HIGH_PERF);
    if (!config) return false;
    config->wakenet_init = false;
    config->aec_init = refs > 0;
    config->aec_mode = AEC_MODE_SR_HIGH_PERF;
    config->se_init = mics > 1;
    // ESP-SR warns that WebRTC NS can reduce command recognition accuracy.
    // Keep AEC and (for arrays) BSS; do not distort short custom words with NS.
    config->ns_init = false;
    config->afe_ns_mode = AFE_NS_MODE_WEBRTC;
    config->vad_init = false; // Feed continuously; do not discard short-word onsets.
    config->agc_init = false;
    config->fixed_first_channel = false;
    config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    config = afe_config_check(config);
    ESP_LOGI(TAG, "Custom wake AFE: format=%s, mics=%d, SE=%d, AEC=%d, NS=%d",
        format.c_str(), config->pcm_config.mic_num, config->se_init, config->aec_init, config->ns_init);
    afe_iface_ = const_cast<esp_afe_sr_iface_t*>(esp_afe_handle_from_config(config));
    if (afe_iface_) afe_data_ = afe_iface_->create_from_config(config);
    afe_config_free(config);
    if (!afe_data_) return false;
    recognition_frame_samples_ = multinet_->get_samp_chunksize(multinet_model_data_);
    if (!recognition_frame_samples_) return false;
    recognition_buffer_.reserve(recognition_frame_samples_);
    afe_task_exited_ = false;
    if (xTaskCreate([](void* arg) {
            auto* self = static_cast<CustomWakeWord*>(arg);
            self->AudioDetectionTask();
            self->afe_task_exited_ = true;
            vTaskDelete(nullptr);
        }, "custom_wake_afe", 6144, this, 3, nullptr) != pdPASS) {
        afe_task_exited_ = true;
        return false;
    }
    return true;
}

void CustomWakeWord::OnWakeWordDetected(std::function<void(const std::string& wake_word)> callback) {
    wake_word_detected_callback_ = callback;
}

void CustomWakeWord::Start() {
    std::lock_guard<std::mutex> lock(afe_mutex_);
    if (running_ || !afe_data_) return;
    afe_iface_->reset_buffer(afe_data_);
    multinet_->clean(multinet_model_data_);
    recognition_buffer_.clear();
    ++detection_generation_;
    running_ = true;
}

void CustomWakeWord::Stop() {
    std::lock_guard<std::mutex> lock(afe_mutex_);
    running_ = false;
    ++detection_generation_;
    if (afe_data_) afe_iface_->reset_buffer(afe_data_);
}

void CustomWakeWord::Feed(const std::vector<int16_t>& data) {
    std::lock_guard<std::mutex> lock(afe_mutex_);
    if (!afe_data_ || !running_) return;
    afe_iface_->feed(afe_data_, data.data());
}

void CustomWakeWord::AudioDetectionTask() {
    while (!shutting_down_) {
        if (!running_) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        const auto generation = detection_generation_.load();
        auto* result = afe_iface_->fetch_with_delay(afe_data_, pdMS_TO_TICKS(100));
        std::lock_guard<std::mutex> lock(afe_mutex_);
        if (generation != detection_generation_ || !running_ || !result ||
            result->ret_value == ESP_FAIL || !result->data) continue;
        const size_t count = result->data_size / sizeof(int16_t);
        for (size_t i = 0; i < count && running_; ++i) {
            const int sample = result->data[i];
            diagnostic_energy_ += static_cast<int64_t>(sample) * sample;
            diagnostic_peak_ = std::max(diagnostic_peak_, std::abs(sample));
            diagnostic_clipped_ += std::abs(sample) >= 32760;
            ++diagnostic_samples_;
            recognition_buffer_.push_back(sample);
            if (recognition_buffer_.size() == recognition_frame_samples_) {
                DetectFrame(recognition_buffer_);
                recognition_buffer_.clear();
            }
        }
        if (diagnostic_samples_ >= 16000 * 10) {
            ESP_LOGI(TAG, "MultiNet input (AFE): rms=%.0f peak=%d clipped=%.2f%%",
                std::sqrt(static_cast<double>(diagnostic_energy_) / diagnostic_samples_),
                diagnostic_peak_, 100.0 * diagnostic_clipped_ / diagnostic_samples_);
            diagnostic_energy_ = diagnostic_samples_ = diagnostic_clipped_ = 0;
            diagnostic_peak_ = 0;
        }
    }
}

void CustomWakeWord::DetectFrame(const std::vector<int16_t>& data) {
    if (multinet_model_data_ == nullptr || !running_) {
        return;
    }

    StoreWakeWordData(data);
    const auto mn_state = multinet_->detect(multinet_model_data_, const_cast<int16_t*>(data.data()));
    
    if (mn_state == ESP_MN_STATE_DETECTING) {
        return;
    } else if (mn_state == ESP_MN_STATE_DETECTED) {
        esp_mn_results_t *mn_result = multinet_->get_results(multinet_model_data_);
        if (!mn_result) return;
        for (int i = 0; i < mn_result->num && running_; i++) {
            if (mn_result->command_id[i] < 1 || mn_result->command_id[i] > static_cast<int>(commands_.size())) continue;
            ESP_LOGI(TAG, "Custom wake word detected: command_id=%d, string=%s, prob=%f", 
                    mn_result->command_id[i], mn_result->string, mn_result->prob[i]);
            auto& command = commands_[mn_result->command_id[i] - 1];
            if (command.action == "wake") {
                last_detected_wake_word_ = command.text;
                running_ = false;
                
                if (wake_word_detected_callback_) {
                    wake_word_detected_callback_(last_detected_wake_word_);
                }
            }
        }
        multinet_->clean(multinet_model_data_);
    } else if (mn_state == ESP_MN_STATE_TIMEOUT) {
        ESP_LOGD(TAG, "Command word detection timeout, cleaning state");
        multinet_->clean(multinet_model_data_);
    }
}

size_t CustomWakeWord::GetFeedSize() {
    if (afe_data_ == nullptr) {
        return 0;
    }
    return afe_iface_->get_feed_chunksize(afe_data_);
}

void CustomWakeWord::StoreWakeWordData(const std::vector<int16_t>& data) {
    // store audio data to wake_word_pcm_
    wake_word_pcm_.push_back(data);
    // Bound history to about two seconds using the actual MultiNet frame size.
    const size_t history_frames = (32000 + recognition_frame_samples_ - 1) / recognition_frame_samples_;
    while (wake_word_pcm_.size() > history_frames) {
        wake_word_pcm_.pop_front();
    }
}

void CustomWakeWord::EncodeWakeWordData() {
    const size_t stack_size = 4096 * 7;
    wake_word_opus_.clear();
    if (wake_word_encode_task_stack_ == nullptr) {
        wake_word_encode_task_stack_ = (StackType_t*)heap_caps_malloc(stack_size, MALLOC_CAP_SPIRAM);
        assert(wake_word_encode_task_stack_ != nullptr);
    }
    if (wake_word_encode_task_buffer_ == nullptr) {
        wake_word_encode_task_buffer_ = (StaticTask_t*)heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL);
        assert(wake_word_encode_task_buffer_ != nullptr);
    }

    wake_word_encode_task_ = xTaskCreateStatic([](void* arg) {
        auto this_ = (CustomWakeWord*)arg;
        {
            auto start_time = esp_timer_get_time();
            auto encoder = std::make_unique<OpusEncoderWrapper>(16000, 1, OPUS_FRAME_DURATION_MS);
            encoder->SetComplexity(0); // 0 is the fastest

            int packets = 0;
            for (auto& pcm: this_->wake_word_pcm_) {
                encoder->Encode(std::move(pcm), [this_](std::vector<uint8_t>&& opus) {
                    std::lock_guard<std::mutex> lock(this_->wake_word_mutex_);
                    this_->wake_word_opus_.emplace_back(std::move(opus));
                    this_->wake_word_cv_.notify_all();
                });
                packets++;
            }
            this_->wake_word_pcm_.clear();

            auto end_time = esp_timer_get_time();
            ESP_LOGI(TAG, "Encode wake word opus %d packets in %ld ms", packets, (long)((end_time - start_time) / 1000));

            std::lock_guard<std::mutex> lock(this_->wake_word_mutex_);
            this_->wake_word_opus_.push_back(std::vector<uint8_t>());
            this_->wake_word_cv_.notify_all();
        }
        vTaskDelete(NULL);
    }, "encode_wake_word", stack_size, this, 2, wake_word_encode_task_stack_, wake_word_encode_task_buffer_);
}

bool CustomWakeWord::GetWakeWordOpus(std::vector<uint8_t>& opus) {
    std::unique_lock<std::mutex> lock(wake_word_mutex_);
    wake_word_cv_.wait(lock, [this]() {
        return !wake_word_opus_.empty();
    });
    opus.swap(wake_word_opus_.front());
    wake_word_opus_.pop_front();
    return !opus.empty();
}
