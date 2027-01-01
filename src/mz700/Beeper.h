// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

namespace mz700 {
// Integrates the PIT channel-0 speaker level into exact 48 kHz PCM windows.
// CPU 3,546,894 Hz * 8000 / 6 = 48,000 samples/s; one sample is 591,149 units.
class Beeper {
public:
    static constexpr unsigned SampleRate = 48000;
    static constexpr uint32_t UnitsPerTick = 8000;
    static constexpr uint32_t Period = 3546894 / 6; // 591149 units

    void reset() { *this = Beeper{}; }

    template<class Sink>
    void advance(unsigned ticks, bool high, Sink sink) {
        uint64_t units = uint64_t(ticks) * UnitsPerTick;
        while (units >= Period - phase_) {
            const uint32_t n = Period - phase_;
            if (high) area_ += n;
            units -= n;
            const uint32_t input =
                uint32_t((uint64_t(area_) * 12000u + Period / 2u) / Period);
            dc_ += int32_t(input) - dc_ / 256;
            sink(int16_t(input - dc_ / 256));
            phase_ = 0;
            area_ = 0;
        }
        phase_ += uint32_t(units);
        if (high) area_ += uint32_t(units);
    }

private:
    uint32_t phase_ = 0, area_ = 0;
    int32_t dc_ = 0;
};
}
