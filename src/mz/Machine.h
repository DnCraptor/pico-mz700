// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include "mz700/Tape.h"

namespace mz {
// Both MZ-700 and MZ-800 run the same 3.546894 MHz Z80 and 312-line raster.
constexpr unsigned CpuHz = 3546894;
constexpr unsigned FrameLines = 312;
constexpr unsigned LineUnits = 1136; // fifths of a T-state per raster line
constexpr unsigned LineTicks = 228;
constexpr unsigned VideoWidth = 640;
constexpr unsigned VideoHeight = 200;
constexpr unsigned VideoStride = VideoWidth / 2;

enum class Model : uint8_t {
    Mz700 = 0,
    Mz800 = 1,
};

struct MemoryPage {
    const uint8_t* read;
    uint8_t* write;
};

class Machine {
public:
    using AudioSink = void (*)(int16_t);
    virtual ~Machine() = default;

    // Bus state maintained by the CPU adapter (and by direct read/write
    // calls for native tests).  lastBusRead is the last byte read from
    // memory (used by the MZ-800 "prohibited" area and ghost reads);
    // ghostByte is the shared data-bus latch returned by unconnected I/O
    // ports (reference mz800emu regDBUS_latch).
    uint8_t lastBusRead = 0;
    uint8_t ghostByte = 0;
    // Changes whenever memoryPage() may return something new, so that the CPU
    // adapter rebuilds its page tables only then.
    uint32_t mapRevision = 1;

    virtual Model model() const = 0;
    virtual const char* modelName() const = 0;
    virtual size_t romSize() const = 0;

    // MZ-700: main = 4 KiB IPL, second = 4 KiB CGROM.
    // MZ-800: main = 16 KiB combined ROM (low, CGROM, high), second unused.
    virtual void setRoms(const uint8_t* main, const uint8_t* second) = 0;
    virtual void powerOn() = 0;
    virtual bool bootTape(uint16_t& entry, uint16_t& stack) = 0;

    virtual mz700::Tape& tape() = 0;

    virtual MemoryPage memoryPage(unsigned page) = 0;
    virtual uint8_t read(uint16_t address) = 0;
    virtual void write(uint16_t address, uint8_t value) = 0;
    virtual uint8_t in(uint16_t port) = 0;
    virtual void out(uint16_t port, uint8_t value) = 0;

    virtual void key(unsigned row, unsigned bit, bool pressed) = 0;
    virtual void releaseKeys() = 0;

    virtual void advance(unsigned ticks) = 0;
    virtual bool irqActive() const = 0;
    // IM2 interrupt vector byte supplied by a peripheral (Z80 PIO).
    // Returns -1 when no peripheral drives the bus (the CPU adapter then
    // reads the default (I<<8)|0xff table entry like the JLS core).
    virtual int interruptVectorByte() { return -1; }
    virtual bool takeReset() { return false; }

    virtual bool takeFrame() = 0;
    virtual uint32_t frameTick() const = 0;

    virtual void renderLine(unsigned y, uint8_t* dst) const = 0;
    virtual void renderPackedLine(unsigned y, uint8_t* dst) const = 0;
    virtual void invalidateVideo() = 0;
    virtual bool takeVideoDirty(unsigned y, unsigned slot) = 0;

    virtual void setAudioSink(AudioSink sink) = 0;
};
} // namespace mz
