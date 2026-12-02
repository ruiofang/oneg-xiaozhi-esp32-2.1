#pragma once

#include <esp_ota_ops.h>

#include <optional>
#include <string_view>

class OtaImageWriter {
public:
    OtaImageWriter(const esp_partition_t* partition, size_t size);
    ~OtaImageWriter();
    OtaImageWriter(const OtaImageWriter&) = delete;
    OtaImageWriter& operator=(const OtaImageWriter&) = delete;

    bool Begin(const char* data, size_t length, std::string_view expected_version, bool require_same_project);
    bool Write(const char* data, size_t length);
    bool Finish();

private:
    const esp_partition_t* partition_;
    size_t size_;
    size_t written_ = 0;
    std::optional<esp_ota_handle_t> handle_;
};
