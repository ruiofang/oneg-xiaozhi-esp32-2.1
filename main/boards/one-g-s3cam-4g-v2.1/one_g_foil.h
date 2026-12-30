#pragma once
#include <cstdint>

namespace one_g_foil {
// Called every 40 ms. S3 touch V2 measurements rise on contact. Use the
// filtered count, not the chip's adapting reference, to latch long touches.
struct Detector {
    uint32_t value = 0, baseline = 0, presses = 0;
    bool down = false;
    int warmup = 0, consecutive = 0;
    int32_t average64 = 0;

    bool Sample(uint32_t count, int per_mille) {
        value = count;
        // Exclude a stalled channel or saturated counts close to the 5 ms
        // measurement timeout. Recalibrate on recovery, without an edge.
        if (!count || count >= 60000) {
            baseline = 0;
            warmup = consecutive = 0;
            down = false;
            return false;
        }
        if (warmup < 25) {
            if (!warmup || count * 100 < baseline * 98 || count * 100 > baseline * 102) {
                warmup = 0;
                average64 = count * 64;
            }
            average64 += (int32_t(count * 64) - average64) / 8;
            baseline = average64 / 64;
            ++warmup;
            return false;
        }
        const int32_t delta = (int32_t(count) - int32_t(baseline)) * 1000;
        const int32_t threshold = baseline * per_mille;
        if (down ? delta <= threshold / 2 : delta >= threshold) {
            if (++consecutive < 2) return false;
            consecutive = 0;
            down = !down;
            if (down) ++presses;
            return down;
        }
        consecutive = 0;
        if (!down && delta < threshold / 2) {
            // Track drift only at rest. Do not learn a held finger.
            average64 += int32_t(count) - int32_t(baseline);
            baseline = average64 / 64;
        }
        return false;
    }
};

bool Start(int per_mille);
bool Poll();
}  // namespace one_g_foil
