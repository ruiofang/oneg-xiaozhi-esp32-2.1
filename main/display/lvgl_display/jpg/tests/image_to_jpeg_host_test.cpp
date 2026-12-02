// Host contract tests for the production wrapper; this stub does not encode JPEG.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#include "esp_jpeg_enc.h"
#include "image_to_jpeg.h"

namespace {
constexpr size_t kAvailableMemory = 1387084;  // Free PSRAM in the failing device log.
constexpr size_t kCodecReserve = 64 * 1024;  // Simulated codec overhead, not measured usage.
constexpr size_t kOutputLength = 12345;     // Exercises three full output chunks + a tail.
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
struct State {
    unsigned width = 0, height = 0;
    v4l2_pix_fmt_t format = V4L2_PIX_FMT_RGB565;
    jpeg_pixel_format_t encoder_format = JPEG_PIXEL_FORMAT_RGB888;
    std::vector<uint8_t> source, expected;
    size_t budget = kAvailableMemory, used = 0, peak = 0, max_aligned = 0;
    int open_calls = 0, close_calls = 0, block_calls = 0, frame_calls = 0;
    int fail_block_call = 0, block_size_override = std::numeric_limits<int>::min();
    bool fail_aligned = false, fail_output = false, fail_open = false, fail_frame = false;
    bool premature_block_success = false, incomplete_last_block = false;
    void* codec_memory = nullptr;
    uint8_t* block_output = nullptr;
    int block_output_capacity = 0;
    uint8_t quality = 80;
} state;
std::map<void*, size_t> allocations;
bool expects_blocks() {
    return state.format == V4L2_PIX_FMT_RGB565 && state.width % 16 == 0 && state.height % 8 == 0;
}

void* allocate(size_t size, size_t alignment = 0) {
    if ((alignment && state.fail_aligned) || (!alignment && state.fail_output && size >= 128 * 1024) ||
        size > state.budget - state.used) return nullptr;
    void* ptr = nullptr;
    if (alignment) {
        if (posix_memalign(&ptr, alignment, size) != 0) return nullptr;
        std::memset(ptr, 0, size);
        state.max_aligned = std::max(state.max_aligned, size);
    } else {
        ptr = std::malloc(size);
    }
    if (ptr) {
        allocations.emplace(ptr, size);
        state.used += size;
        state.peak = std::max(state.peak, state.used);
    }
    return ptr;
}
void release(void* ptr) {
    if (!ptr) return;
    auto found = allocations.find(ptr);
    check(found != allocations.end(), "untracked or double free");
    state.used -= found->second;
    allocations.erase(found);
    std::free(ptr);
}
void clean() {
    check(allocations.empty() && state.used == 0, "wrapper leaked a tracked allocation");
    check(state.codec_memory == nullptr, "codec handle was not closed");
}
void prepare(v4l2_pix_fmt_t format, unsigned width = 800, unsigned height = 600) {
    clean();
    state = State{};
    state.width = width;
    state.height = height;
    state.format = format;
    const size_t pixels = size_t(width) * height;
    size_t bytes_per_pixel = format == V4L2_PIX_FMT_GREY ? 1 : format == V4L2_PIX_FMT_RGB24 ? 3 : 2;
    state.source.resize(pixels * bytes_per_pixel);
    for (size_t i = 0; i < state.source.size(); ++i) state.source[i] = uint8_t(i * 29 + i / width + 7);
    if (format == V4L2_PIX_FMT_RGB565) {
        constexpr uint16_t colors[] = {0xf800, 0x07e0, 0x001f, 0xffff, 0x0000, 0x18e3, 0xabcd};
        state.expected.resize(pixels * 3);
        for (size_t i = 0; i < pixels; ++i) {
            const uint16_t color = i < 7 ? colors[i] : uint16_t(i * 313 + i / width * 13);
            state.source[2 * i] = uint8_t(color);
            state.source[2 * i + 1] = uint8_t(color >> 8);
            const unsigned r = (color & 0xf800) >> 11, g = (color & 0x07e0) >> 5, b = color & 0x001f;
            state.expected[3 * i] = uint8_t(r * 8 + r / 4);
            state.expected[3 * i + 1] = uint8_t(g * 4 + g / 16);
            state.expected[3 * i + 2] = uint8_t(b * 8 + b / 4);
        }
    } else if (format == V4L2_PIX_FMT_UYVY) {
        state.encoder_format = JPEG_PIXEL_FORMAT_YCbYCr;
        state.expected.resize(pixels * 2);
        for (size_t i = 0; i < pixels * 2; i += 4) {
            state.expected[i] = state.source[i + 1];
            state.expected[i + 1] = state.source[i];
            state.expected[i + 2] = state.source[i + 3];
            state.expected[i + 3] = state.source[i + 2];
        }
    } else if (format == V4L2_PIX_FMT_YUV422P) {
        state.encoder_format = JPEG_PIXEL_FORMAT_YCbYCr;
        state.expected.resize(pixels * 2);
        for (size_t i = 0; i < pixels; i += 2) {
            state.expected[i * 2] = state.source[i];
            state.expected[i * 2 + 1] = state.source[pixels + i / 2];
            state.expected[i * 2 + 2] = state.source[i + 1];
            state.expected[i * 2 + 3] = state.source[pixels + pixels / 2 + i / 2];
        }
    } else {
        state.encoder_format = format == V4L2_PIX_FMT_GREY ? JPEG_PIXEL_FORMAT_GRAY :
            format == V4L2_PIX_FMT_YUYV ? JPEG_PIXEL_FORMAT_YCbYCr : JPEG_PIXEL_FORMAT_RGB888;
        state.expected = state.source;
    }
}
uint8_t output_byte(size_t index) { return uint8_t(index * 37 + 19); }
void write_output(uint8_t* output, int capacity, int* length) {
    check(capacity >= int(kOutputLength), "output capacity too small for test stream");
    for (size_t i = 0; i < kOutputLength; ++i) output[i] = output_byte(i);
    *length = kOutputLength;
}
struct Sink {
    std::vector<uint8_t> data;
    size_t next_index = 0;
    int data_calls = 0, ends = 0, fail_call = 0;
    int fail_kind = 0;  // 0 = short, 1 = zero, 2 = overreported count.
};
size_t output_callback(void* arg, size_t index, const void* data, size_t length) {
    auto& sink = *static_cast<Sink*>(arg);
    check(index == sink.next_index, "callback index is not a byte offset");
    check(sink.ends == 0, "callback called after end marker");
    if (!data) {
        check(length == 0, "end marker contains data length");
        ++sink.ends;
        return 0;
    }
    check(length > 0 && length <= 4096, "callback chunk must be 1..4096 bytes");
    ++sink.data_calls;
    if (sink.data_calls == sink.fail_call) {
        return sink.fail_kind == 1 ? 0 : sink.fail_kind == 2 ? length + 1 : length - 1;
    }
    const auto* bytes = static_cast<const uint8_t*>(data);
    sink.data.insert(sink.data.end(), bytes, bytes + length);
    sink.next_index += length;
    return length;
}
bool encode(Sink& sink, size_t source_length = std::numeric_limits<size_t>::max()) {
    const auto original_source = state.source;
    const bool result = image_to_jpeg_cb(state.source.data(), source_length == std::numeric_limits<size_t>::max() ?
        state.source.size() : source_length, state.width, state.height, state.format, state.quality,
        output_callback, &sink);
    check(state.source == original_source, "encoding modified the camera source frame");
    return result;
}
void verify_sink(const Sink& sink) {
    check(sink.ends == 1, "successful encoding must emit exactly one end marker");
    check(sink.data.size() == kOutputLength, "output callback lost or duplicated bytes");
    check(sink.data_calls == 4, "expected 4096-byte chunks and one tail chunk");
    for (size_t i = 0; i < sink.data.size(); ++i) check(sink.data[i] == output_byte(i), "output byte changed");
    clean();
}
void expect_failure(Sink& sink) {
    check(!encode(sink), "failure was reported as success");
    check(sink.ends == 0, "failed encoding emitted a success end marker");
    clean();
}
void run(const char* name, void (*test)()) {
    test();
    clean();
    std::printf("PASS %s\n", name);
}
}  // namespace

extern "C" void* jpeg_test_malloc(size_t size) { return allocate(size); }
extern "C" void jpeg_test_free(void* ptr) { release(ptr); }
extern "C" void* heap_caps_malloc(size_t size, unsigned) { return allocate(size); }
extern "C" void* jpeg_calloc_align(size_t size, int aligned) { return allocate(size, aligned); }
extern "C" void jpeg_free_align(void* ptr) { release(ptr); }
extern "C" jpeg_error_t jpeg_enc_open(jpeg_enc_config_t* config, jpeg_enc_handle_t* handle) {
    ++state.open_calls;
    check(config->width == int(state.width) && config->height == int(state.height), "native dimensions changed");
    check(config->src_type == state.encoder_format, "unexpected encoder input format");
    check(config->quality == std::clamp(int(state.quality), 1, 100), "quality not clamped");
    check(config->subsampling == (state.format == V4L2_PIX_FMT_GREY ? JPEG_SUBSAMPLE_GRAY : expects_blocks() ? JPEG_SUBSAMPLE_422 : JPEG_SUBSAMPLE_420),
          "subsampling changed");
    check(!config->task_enable && config->rotate == JPEG_ROTATE_0D, "unexpected codec task/rotation");
    if (state.fail_open) return JPEG_ERR_FAIL;
    state.codec_memory = allocate(kCodecReserve);
    if (!state.codec_memory) return JPEG_ERR_NO_MEM;
    *handle = &state;
    return JPEG_ERR_OK;
}
extern "C" jpeg_error_t jpeg_enc_close(jpeg_enc_handle_t handle) {
    check(handle == &state && state.codec_memory != nullptr, "invalid codec close");
    ++state.close_calls;
    release(state.codec_memory);
    state.codec_memory = nullptr;
    return JPEG_ERR_OK;
}
extern "C" int jpeg_enc_get_block_size(const jpeg_enc_handle_t handle) {
    check(handle == &state, "invalid block-size handle");
    if (state.block_size_override != std::numeric_limits<int>::min()) return state.block_size_override;
    return state.width * 8 * 3;
}
extern "C" jpeg_error_t jpeg_enc_process_with_block(const jpeg_enc_handle_t handle, const uint8_t* input,
        int input_length, uint8_t* output, int capacity, int* output_length) {
    check(handle == &state, "invalid block handle");
    check(expects_blocks(), "unexpected image used the block path");
    check(input_length == int(state.width * 8 * 3), "block length violates codec contract");
    check(reinterpret_cast<uintptr_t>(input) % 16 == 0, "block input is not 16-byte aligned");
    if (state.block_calls == 0) {
        state.block_output = output;
        state.block_output_capacity = capacity;
    }
    check(output == state.block_output && capacity == state.block_output_capacity,
          "codec block calls must share the complete output buffer");
    for (unsigned row = 0; row < 8; ++row) {
        const unsigned source_row = unsigned(state.block_calls) * 8 + row;
        check(source_row < state.height, "block path overran native image height");
        check(std::memcmp(input + size_t(row) * state.width * 3,
            state.expected.data() + size_t(source_row) * state.width * 3, state.width * 3) == 0,
            "RGB565 colors/endianness changed or last eight rows were lost");
    }
    ++state.block_calls;
    if (state.block_calls == state.fail_block_call) return JPEG_ERR_FAIL;
    if (state.premature_block_success) return JPEG_ERR_OK;
    if (unsigned(state.block_calls) * 8 >= state.height) {
        if (state.incomplete_last_block) return static_cast<jpeg_error_t>(input_length);
        write_output(output, capacity, output_length);
        return JPEG_ERR_OK;
    }
    *output_length = 0;
    return static_cast<jpeg_error_t>(input_length);
}
extern "C" jpeg_error_t jpeg_enc_process(const jpeg_enc_handle_t handle, const uint8_t* input,
        int input_length, uint8_t* output, int capacity, int* output_length) {
    check(handle == &state, "invalid frame handle");
    check(!expects_blocks(), "aligned RGB565 still expands a full frame");
    ++state.frame_calls;
    check(input_length == int(state.expected.size()), "whole-frame input size changed");
    check(std::memcmp(input, state.expected.data(), state.expected.size()) == 0, "whole-frame input changed");
    check(reinterpret_cast<uintptr_t>(input) % 16 == 0, "frame input is not 16-byte aligned");
    if (state.fail_frame) return JPEG_ERR_FAIL;
    write_output(output, capacity, output_length);
    return JPEG_ERR_OK;
}

int main() {
    try {
        run("800x600 RGB565 under logged memory budget, exact colors and complete last eight rows", [] {
            prepare(V4L2_PIX_FMT_RGB565);
            Sink sink;
            check(encode(sink), "800x600 encoding failed within the logged PSRAM budget");
            verify_sink(sink);
            check(state.max_aligned == 19200, "RGB conversion buffer is not one 800x8 stripe");
            check(state.block_calls == 75 && state.frame_calls == 0, "800x600 requires 75 codec blocks");
            check(state.peak <= kAvailableMemory, "logged memory budget exceeded");
            std::printf("  wrapper + simulated codec peak: %zu / %zu bytes; RGB stripe: %zu bytes\n",
                        state.peak, kAvailableMemory, state.max_aligned);
        });
        run("320x240 RGB565 block sequence", [] {
            prepare(V4L2_PIX_FMT_RGB565, 320, 240);
            Sink sink;
            check(encode(sink), "320x240 encoding failed");
            verify_sink(sink);
            check(state.block_calls == 30 && state.max_aligned == 7680, "320x240 block geometry changed");
        });
        run("unaligned RGB565 dimensions retain whole-frame fallback", [] {
            prepare(V4L2_PIX_FMT_RGB565, 321, 241);
            Sink sink;
            check(encode(sink), "unaligned RGB565 encoding failed");
            verify_sink(sink);
            check(state.block_calls == 0 && state.frame_calls == 1, "unaligned RGB565 fallback changed");
        });
        run("owned output buffer and lifetime", [] {
            prepare(V4L2_PIX_FMT_RGB565, 320, 240);
            uint8_t* output = nullptr;
            size_t length = 0;
            check(image_to_jpeg(state.source.data(), state.source.size(), state.width, state.height,
                state.format, 80, &output, &length), "owned-buffer encoding failed");
            check(output != nullptr && length == kOutputLength, "owned output missing");
            for (size_t i = 0; i < length; ++i) check(output[i] == output_byte(i), "owned output byte changed");
            release(output);
        });
        run("OV5640 native 800x600 YUYV retains full-frame format and bytes", [] {
            prepare(V4L2_PIX_FMT_YUYV, 800, 600);
            // This verifies the unchanged YUYV path, not its low-memory budget.
            state.budget = 2 * 1024 * 1024;
            Sink sink;
            check(encode(sink), "YUYV encoding failed");
            verify_sink(sink);
            check(state.block_calls == 0 && state.frame_calls == 1, "YUYV encoding path changed");
        });
        run("other existing formats and quality boundaries", [] {
            for (auto format : {V4L2_PIX_FMT_GREY, V4L2_PIX_FMT_RGB24, V4L2_PIX_FMT_UYVY, V4L2_PIX_FMT_YUV422P}) {
                for (uint8_t quality : {uint8_t(0), uint8_t(255)}) {
                    prepare(format, 32, 16);
                    state.quality = quality;
                    Sink sink;
                    check(encode(sink), "legacy format encoding failed");
                    verify_sink(sink);
                    check(state.block_calls == 0 && state.frame_calls == 1, "legacy format path changed");
                }
            }
        });
        run("short input is rejected before opening codec", [] {
            prepare(V4L2_PIX_FMT_RGB565);
            Sink sink;
            check(!encode(sink, state.source.size() - 1), "short input accepted");
            check(state.open_calls == 0 && sink.data_calls == 0 && sink.ends == 0, "short input reached codec/output");
        });
        run("null input and zero dimensions are rejected", [] {
            prepare(V4L2_PIX_FMT_RGB565, 32, 16);
            Sink sink;
            check(!image_to_jpeg_cb(nullptr, state.source.size(), 32, 16, state.format, 80, output_callback, &sink),
                  "null input accepted");
            check(!image_to_jpeg_cb(state.source.data(), state.source.size(), 0, 16, state.format, 80, output_callback, &sink),
                  "zero width accepted");
            check(!image_to_jpeg_cb(state.source.data(), state.source.size(), 32, 0, state.format, 80, output_callback, &sink),
                  "zero height accepted");
            check(state.open_calls == 0 && sink.ends == 0, "invalid input reached codec/output");
        });
        run("input stripe allocation failure closes codec", [] {
            prepare(V4L2_PIX_FMT_RGB565);
            state.fail_aligned = true;
            Sink sink;
            expect_failure(sink);
        });
        run("output allocation failure releases stripe and codec", [] {
            prepare(V4L2_PIX_FMT_RGB565);
            state.fail_output = true;
            Sink sink;
            expect_failure(sink);
        });
        run("codec open and intermediate block failures clean up", [] {
            prepare(V4L2_PIX_FMT_RGB565);
            state.fail_open = true;
            Sink open_sink;
            expect_failure(open_sink);
            prepare(V4L2_PIX_FMT_RGB565);
            state.fail_block_call = 2;
            Sink block_sink;
            expect_failure(block_sink);
            check(state.block_calls == 2 && block_sink.data_calls == 0, "encoding continued after codec failure");
        });
        run("premature codec success and incomplete final block are rejected", [] {
            prepare(V4L2_PIX_FMT_RGB565);
            state.premature_block_success = true;
            Sink early_sink;
            expect_failure(early_sink);
            check(state.block_calls == 1 && early_sink.data_calls == 0, "premature success reached output");
            prepare(V4L2_PIX_FMT_RGB565);
            state.incomplete_last_block = true;
            Sink last_sink;
            expect_failure(last_sink);
            check(state.block_calls == 75 && last_sink.data_calls == 0, "incomplete image reached output");
        });
        run("invalid codec block sizes are rejected", [] {
            for (int invalid_size : {0, -1, 19199}) {
                prepare(V4L2_PIX_FMT_RGB565);
                state.block_size_override = invalid_size;
                Sink sink;
                expect_failure(sink);
                check(state.block_calls == 0, "invalid block size reached encoder");
            }
        });
        run("legacy whole-frame codec failure cleans up", [] {
            prepare(V4L2_PIX_FMT_YUYV, 320, 240);
            state.fail_frame = true;
            Sink sink;
            expect_failure(sink);
        });
        run("short, zero and overreported callback writes stop without end marker", [] {
            for (int kind : {0, 1, 2}) {
                prepare(V4L2_PIX_FMT_RGB565);
                Sink sink;
                sink.fail_call = 2;
                sink.fail_kind = kind;
                expect_failure(sink);
                check(sink.data_calls == 2 && sink.data.size() == 4096,
                      "callback continued or retried after a partial write");
            }
        });
        std::puts("All host JPEG wrapper tests passed. Codec data is synthetic; this is not device or JPEG quality validation.");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
