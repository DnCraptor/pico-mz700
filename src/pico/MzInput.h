// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "mz700/Machine.h"

namespace mz700 {
struct InputReport {
    uint8_t modifiers = 0;
    uint8_t keys[6]{};
    bool has(uint8_t code) const {
        if (code >= 0xe0 && code <= 0xe7)
            return (modifiers & (1u << (code - 0xe0))) != 0;
        if (!code) return false;
        for (auto k : keys) if (k == code) return true;
        return false;
    }
};

// Sharp MZ-700 keyboard matrix: 10 rows (selected by PPI PA0..3) x 8 bits,
// active-low in hardware. Values below are USB HID usages on a PC keyboard.
inline void applyInput(Machine& m, const InputReport& ps2, const InputReport& usb) {
    constexpr uint8_t matrix[10][8] = {
        // CR, ':', ';', -, Alpha, down/£, Graph, '_'
        {0x28, 0x00, 0x00, 0x00, 0x2b, 0x00, 0x29, 0x4b},
        // -, -, -, ']', '[', '@', Z, Y
        {0x00, 0x00, 0x00, 0x30, 0x2f, 0x35, 0x1d, 0x1c},
        // X W V U T S R Q
        {0x1b, 0x1a, 0x19, 0x18, 0x17, 0x16, 0x15, 0x14},
        // P O N M L K J I
        {0x13, 0x12, 0x11, 0x10, 0x0f, 0x0e, 0x0d, 0x0c},
        // H G F E D C B A
        {0x0b, 0x0a, 0x09, 0x08, 0x07, 0x06, 0x05, 0x04},
        // 8 7 6 5 4 3 2 1
        {0x25, 0x24, 0x23, 0x22, 0x21, 0x20, 0x1f, 0x1e},
        // . , 9 0 Space - ^/~ '\'
        {0x37, 0x36, 0x26, 0x27, 0x2c, 0x2d, 0x2e, 0x31},
        // / ?, Left Right Down Up DEL INST
        {0x00, 0x00, 0x50, 0x4f, 0x51, 0x52, 0x4c, 0x49},
        // Shift, -, -, -, -, -, Ctrl, Break
        {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4a},
        // -, -, -, F5 F4 F3 F2 F1
        {0x00, 0x00, 0x00, 0x3e, 0x3d, 0x3c, 0x3b, 0x3a},
    };
    const auto held = [&](uint8_t k) { return ps2.has(k) || usb.has(k); };
    const bool shift = held(0xe1) || held(0xe5);
    const bool ctrl = held(0xe0) || held(0xe4);
    for (unsigned row = 0; row < 10; ++row) {
        for (unsigned bit = 0; bit < 8; ++bit) {
            bool down = matrix[row][bit] && held(matrix[row][bit]);
            // Natural aliases that MAME maps in the same matrix position.
            if (row == 0 && bit == 4) down |= held(0x3f); // F6 = Alpha
            if (row == 0 && bit == 6) down |= held(0x40); // F7 = Graph
            if (row == 0 && bit == 1) down |= held(0x34) || (held(0x33) && shift); // ':' / '*'
            if (row == 0 && bit == 2) down |= held(0x33) && !shift; // ';' / '+'
            if (row == 0 && bit == 7) down |= held(0x2d) && shift; // '_' via Shift+Minus
            if (row == 1 && bit == 5) down |= held(0x32) && shift; // '@' via Shift+2
            if (row == 6 && bit == 7) down |= held(0x4e); // PageDown = backslash key
            if (row == 7 && bit == 1) down |= (held(0x38) && shift) || held(0x4d); // '?' / End
            if (row == 7 && bit == 0) down |= held(0x38) && !shift;
            if (row == 7 && bit == 6) down |= held(0x2a); // Backspace = DEL/HOME
            if (row == 8 && bit == 0) down |= shift;
            if (row == 8 && bit == 6) down |= ctrl;
            if (row == 8 && bit == 7) down |= held(0x48); // Pause = Break
            m.key(row, bit, down);
        }
    }
}
}
