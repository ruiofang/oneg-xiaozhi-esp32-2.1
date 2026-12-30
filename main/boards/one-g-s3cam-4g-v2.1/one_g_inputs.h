#pragma once

#include <array>
#include <cstdint>

namespace one_g_servo {
enum class InputAction { Report, Servo, Happy, Loving, Surprised, Wake };

struct InputRule {
    bool follow = false;  // A switch follows the level. A touch fires once.
    bool high = false;
    InputAction action = InputAction::Report;
    int target = 0;       // 1..4 for a positional servo
    int active_deg = 30;
    int rest_deg = 0;
    int vib_target = 0;   // optional vibration feedback, independent of the main action
};

struct InputEvents {
    int mask = 0;
    int levels = 0;
    int changed = 0;
    int rising = 0;
    int falling = 0;
    std::array<uint32_t, 4> rises{};
    std::array<uint32_t, 4> falls{};

    // Every frame carries a full snapshot. A baseline (edges == 0) can
    // synchronize a leaf, but must never be mistaken for a new touch.
    void Receive(int inputs, int values, int edges) {
        if (inputs <= 0 || inputs > 15 || (values & ~inputs) || (edges & ~inputs)) return;
        if (inputs != mask || !edges) {
            mask = inputs;
            levels = values;
            changed = inputs;
            rising = falling = 0;
            return;
        }
        const int delta = values ^ levels;
        changed |= delta;
        levels = values;
        rising |= delta & edges & values;
        falling |= delta & edges & ~values;
        for (int i = 0; i < 4; ++i) {
            if ((delta & edges) & (1 << i)) ++((values & (1 << i)) ? rises : falls)[i];
        }
    }
    void ClearPending() { changed = rising = falling = 0; }
    bool Active(int index, const InputRule& rule) const {
        return bool(levels & (1 << index)) == rule.high;
    }
    bool Triggered(int index, const InputRule& rule) const {
        return (rule.high ? rising : falling) & (1 << index);
    }
};
} // namespace one_g_servo
