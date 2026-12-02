#pragma once
inline void jpeg_test_log(const char*, const char*, ...) {}
#define ESP_LOGE(tag, ...) jpeg_test_log(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) jpeg_test_log(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) jpeg_test_log(tag, __VA_ARGS__)
