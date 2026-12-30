#include "one_g_foil.h"
#include "one_g_servo_config.h"
#include "config.h"
#include <driver/touch_sens.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>

namespace {
touch_sensor_handle_t controller = nullptr;
touch_channel_handle_t pad = nullptr;
portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
one_g_foil::Detector detector;
int threshold = 0;
}

bool one_g_foil::Start(int per_mille) {
    if (pad) return true;
    static_assert(VOLUME_UP_BUTTON_GPIO == GPIO_NUM_1);  // GPIO1 = TOUCH1
    touch_sensor_sample_config_t sample =
        TOUCH_SENSOR_V2_DEFAULT_SAMPLE_CONFIG(500, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_2V2);
    touch_sensor_config_t config = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(1, &sample);
    config.meas_interval_us = 10000;
    config.max_meas_time_us = 5000;
    touch_channel_config_t channel = {};
    channel.active_thresh[0] = 2000;
    channel.charge_speed = TOUCH_CHARGE_SPEED_7;
    channel.init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT;
    touch_sensor_filter_config_t filter = TOUCH_SENSOR_DEFAULT_FILTER_CONFIG();
    esp_err_t err = touch_sensor_new_controller(&config, &controller);
    if (err == ESP_OK) err = touch_sensor_new_channel(controller, 1, &channel, &pad);
    if (err == ESP_OK) err = touch_sensor_config_filter(controller, &filter);
    if (err == ESP_OK) err = touch_sensor_enable(controller);
    if (err == ESP_OK) {
        err = touch_sensor_start_continuous_scanning(controller);
        if (err == ESP_OK) {
            threshold = per_mille;
            return true;
        }
        touch_sensor_disable(controller);
    }
    ESP_LOGW("OneGFoil", "TOUCH1 unavailable: %s", esp_err_to_name(err));
    if (pad) touch_sensor_del_channel(pad);
    if (controller) touch_sensor_del_controller(controller);
    pad = nullptr;
    controller = nullptr;
    return false;
}

bool one_g_foil::Poll() {
    if (!pad) return false;
    uint32_t count = 0;
    if (touch_channel_read_data(pad, TOUCH_CHAN_DATA_TYPE_SMOOTH, &count) != ESP_OK) count = 0;
    portENTER_CRITICAL(&guard);
    const bool pressed = detector.Sample(count, threshold);
    portEXIT_CRITICAL(&guard);
    return pressed;
}

cJSON* one_g_servo::ReadFoilStatus() {
    if (!pad) throw BoardError("IO1 触摸未启动，请先保存并重启，检查 IO1 电路。");
    portENTER_CRITICAL(&guard);
    const auto status = detector;
    portEXIT_CRITICAL(&guard);
    auto* reply = cJSON_CreateObject();
    if (!reply || !cJSON_AddBoolToObject(reply, "ok", true) ||
        !cJSON_AddBoolToObject(reply, "ready", status.warmup >= 25) ||
        !cJSON_AddBoolToObject(reply, "down", status.down) ||
        !cJSON_AddNumberToObject(reply, "count", status.value) ||
        !cJSON_AddNumberToObject(reply, "baseline", status.baseline) ||
        !cJSON_AddNumberToObject(reply, "presses", status.presses)) {
        cJSON_Delete(reply);
        throw std::bad_alloc();
    }
    return reply;
}
