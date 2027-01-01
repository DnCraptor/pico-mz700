// SPDX-License-Identifier: GPL-3.0-or-later
// Intel 8253 for the Sharp MZ-700.
// CLK0 = CPU/4 (886.7 kHz), CLK1 = one pulse per raster line, OUT1 -> CLK2.
// OUT0 drives the speaker, OUT2 is gated with PPI PC2 to form /INT.
#pragma once
#include <cstdint>

namespace mz700 {
class Pit8253 {
public:
    // The bus clock is 3,546,894 Hz; timer 0 is clocked every fourth T-state.
    static constexpr unsigned Clock0Divider = 4;

    void reset() { *this = Pit8253{}; }

    // Advance timer 0 by CPU T-states. Keeps the /4 phase across calls.
    void advance(unsigned ticks) {
        const unsigned total = divider_ + ticks;
        divider_ = uint8_t(total & (Clock0Divider - 1));
        unsigned clocks = total / Clock0Divider;
        while (clocks--) clock(0);
    }

    // Timer 1 is clocked by the raster line rate: one falling edge per line.
    void lineClock() { clock(1); }

    void setGate0(bool high) { gate(0, high); }

    bool output(unsigned n) const { return n < 3 && counters_[n].out; }

    uint8_t read(unsigned port) {
        if (port >= 3) {
            // 8253 has no read-back command; control port reads as 0xff here.
            return 0xff;
        }
        auto& c = counters_[port];
        const uint16_t v = c.latched ? c.latch : countWord(c);
        if (c.access == 1) { c.latched = false; return uint8_t(v); }
        if (c.access == 2) { c.latched = false; return uint8_t(v >> 8); }
        const bool low = c.readLow;
        c.readLow = !low;
        if (!low) c.latched = false;
        return uint8_t(low ? v : v >> 8);
    }

    void write(unsigned port, uint8_t value) {
        if (port == 3) {
            const unsigned n = value >> 6;
            if (n == 3) return;
            auto& c = counters_[n];
            const unsigned access = (value >> 4) & 3;
            if (!access) {
                if (!c.latched) {
                    c.latch = countWord(c);
                    c.latched = true;
                }
                return;
            }
            c.access = uint8_t(access);
            c.mode = uint8_t((value >> 1) & 7);
            if (c.mode >= 6) c.mode -= 4;
            c.bcd = (value & 1) != 0;
            c.latched = false;
            c.readLow = c.writeLow = true;
            c.valid = false;
            c.state = State::Idle;
            // On a mode write the output goes to its inactive level.
            setOut(n, c.mode != 0);
            return;
        }
        if (port >= 3) return;
        auto& c = counters_[port];
        if (c.access == 3 && c.writeLow) {
            c.pendingLow = value;
            c.writeLow = false;
            if (c.mode == 0) {
                c.state = State::Idle;
                setOut(port, false);
            }
            return;
        }
        const uint16_t word = c.access == 1 ? value : c.access == 2
            ? uint16_t(value << 8)
            : uint16_t(c.pendingLow | (value << 8));
        c.writeLow = true;
        c.reload = decode(word, c.bcd);
        c.valid = true;
        switch (c.mode) {
        case 0: c.state = State::Load; setOut(port, false); break;
        case 1: case 5:
            if (c.state == State::Idle) c.state = State::Armed;
            break;
        case 2: case 3:
            if (c.state == State::Idle) c.state = State::Load;
            break;
        case 4: c.state = State::Load; break;
        }
    }

    void gate(unsigned n, bool high) {
        if (n >= 3) return;
        auto& c = counters_[n];
        if (c.gate == high) return;
        c.gate = high;
        if (high) {
            if (c.valid && (c.mode == 1 || c.mode == 2 || c.mode == 3 || c.mode == 5))
                c.state = State::Load;
        } else if (c.mode == 2 || c.mode == 3) {
            setOut(n, true);
        }
    }

    void clock(unsigned n) {
        if (n >= 3) return;
        auto& c = counters_[n];
        if (c.state == State::Idle || c.state == State::Armed) return;
        if (c.state == State::Load) {
            if (!c.gate && (c.mode == 2 || c.mode == 3)) return;
            c.count = periodicCount(c);
            c.state = State::Run;
            if (c.mode == 3) c.half = (c.count + 1) / 2;
            setOut(n, c.mode != 0 && c.mode != 1);
            return;
        }
        if (c.state == State::Strobe) {
            setOut(n, true);
            c.state = State::Done;
        }
        if (!c.gate && (c.mode == 0 || c.mode == 2 || c.mode == 3 || c.mode == 4))
            return;
        if (c.state == State::Done) {
            decrement(c, 1);
            return;
        }
        switch (c.mode) {
        case 0: case 1:
            decrement(c, 1);
            if (!c.count) {
                setOut(n, true);
                c.state = State::Done;
            }
            break;
        case 2:
            decrement(c, 1);
            if (c.count == 1) setOut(n, false);
            else if (!c.count) {
                c.count = periodicCount(c);
                setOut(n, true);
            }
            break;
        case 3:
            if (--c.half == 0) {
                const bool high = !c.out;
                c.count = periodicCount(c);
                c.half = (c.count + unsigned(high)) / 2;
                setOut(n, high);
            } else {
                decrement(c, 2);
            }
            break;
        case 4: case 5:
            decrement(c, 1);
            if (!c.count) {
                setOut(n, false);
                c.state = State::Strobe;
            }
            break;
        }
    }

private:
    enum class State : uint8_t { Idle, Armed, Load, Run, Strobe, Done };
    struct Counter {
        uint32_t reload = 0, count = 0, half = 0;
        uint16_t latch = 0;
        uint8_t access = 3, mode = 0, pendingLow = 0;
        State state = State::Idle;
        bool bcd = false, out = false, gate = true, valid = false;
        bool latched = false, readLow = true, writeLow = true;
    };
    Counter counters_[3]{};
    uint8_t divider_ = 0;

    static uint32_t modulus(const Counter& c) { return c.bcd ? 10000u : 65536u; }
    static uint32_t decode(uint16_t word, bool bcd) {
        if (!word) return bcd ? 10000u : 65536u;
        if (!bcd) return word;
        const unsigned n = (word & 15) + 10u * ((word >> 4) & 15)
            + 100u * ((word >> 8) & 15) + 1000u * (word >> 12);
        return n > 10000u ? 10000u : n;
    }
    static uint16_t countWord(const Counter& c) {
        uint32_t n = c.count;
        if (c.mode == 3) n &= ~1u;
        if (!c.bcd) return uint16_t(n);
        if (n == 10000) return 0;
        uint16_t word = 0;
        for (unsigned i = 0; i < 16; i += 4) {
            word |= uint16_t((n % 10) << i);
            n /= 10;
        }
        return word;
    }
    static uint32_t periodicCount(const Counter& c) {
        return (c.mode == 2 || c.mode == 3) && c.reload < 2 ? 2 : c.reload;
    }
    static void decrement(Counter& c, unsigned by) {
        c.count = c.count >= by ? c.count - by : modulus(c) + c.count - by;
    }
    void setOut(unsigned n, bool high) {
        auto& c = counters_[n];
        if (c.out == high) return;
        c.out = high;
        // OUT0 -> speaker, OUT1 -> CLK2 (falling edge).
        if (!high && n == 1) clock(2);
    }
};
}
