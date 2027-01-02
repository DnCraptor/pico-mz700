// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include "Tape.h"
#include "Pit8253.h"
#include "Beeper.h"
#include "mz/Machine.h"

namespace mz700 {
class Machine : public mz::Machine {
public:
    // The platform sends 640 pixels per row; MZ-700 produces 320 and each
    // logical pixel is doubled horizontally.
    static constexpr unsigned Width = 640, Height = 200;
    static constexpr unsigned CpuHz = 3546894;
    static constexpr unsigned RomSize = 4096;
    static constexpr unsigned FrameLines = 312;
    // One raster line is 568 pixel clocks = 227.2 CPU T-states. Work in
    // fifths of a T-state so the 3.546894 MHz clock has no accumulated drift.
    static constexpr unsigned LineUnits = 1136;
    static constexpr unsigned FrameUnits = LineUnits * FrameLines; // 354432
    static constexpr unsigned LineTicks = 228;
    // Keep cassette/PIT sampling accurate while batching most machine time.
    static constexpr unsigned SyncTicks = 16;

    mz::Model model() const override { return mz::Model::Mz700; }
    const char* modelName() const override { return "MZ-700"; }
    size_t romSize() const override { return RomSize; }

    // ROM storage is owned by the caller and must remain valid.
    void setRoms(const uint8_t* ipl, const uint8_t* font) override;
    void powerOn() override;
    bool bootTape(uint16_t& entry, uint16_t& stack) override;

    Tape& tape() override { return tape_; }
    const Tape& tape() const { return tape_; }

    mz::MemoryPage memoryPage(unsigned page) override;
    uint8_t read(uint16_t address) override;
    void write(uint16_t address, uint8_t value) override;
    uint8_t in(uint16_t port) override;
    void out(uint16_t port, uint8_t value) override;

    void key(unsigned row, unsigned bit, bool pressed) override;
    void releaseKeys() override;

    void advance(unsigned ticks) override;
    bool irqActive() const override { return pit_.output(2) && (pcOut_ & 0x04); }
    bool takeReset() override { return false; }

    bool takeFrame() override {
        const bool f = frameFlag_;
        frameFlag_ = false;
        return f;
    }
    uint32_t frameTick() const override { return phase_ / 5u; }

    // Native indexed scanline, 640 pixels (each 320-pixel source doubled).
    // Call with CPU stopped or serialize access on the platform side.
    void renderLine(unsigned y, uint8_t* dst) const override;
    // Packed BRG nibbles two pixels per byte, 320 bytes per row.
    void renderPackedLine(unsigned y, uint8_t* dst) const override;
    void invalidateVideo() override;
    bool takeVideoDirty(unsigned y, unsigned slot) override {
        const uint8_t bit = uint8_t(1u << slot);
        const bool dirty = (videoDirty_[y] & bit) != 0;
        videoDirty_[y] &= uint8_t(~bit);
        return dirty;
    }

    void setAudioSink(AudioSink sink) override { audioSink_ = sink; }
    using mz::Machine::AudioSink;

private:
    const uint8_t* ipl_ = nullptr;
    const uint8_t* font_ = nullptr;
    uint8_t ram_[65536]{};
    uint8_t vram_[4096]{};
    uint8_t pcg_[4096]{};
    uint8_t keys_[10]{};
    uint8_t videoDirty_[Height]{};

    // Memory bank switches (I/O ports E0..E4).
    bool monLow_ = true;  // 0000-0FFF = monitor ROM
    bool monHigh_ = true; // D000-FFFF = VRAM + memory-mapped I/O

    // 8255 PPI.
    uint8_t pa_ = 0xff;
    uint8_t pcOut_ = 0x08; // PC3 idles high, so monitor QMODE does not toggle motor
    uint8_t ppiControl_ = 0x8b;
    bool motorRemote_ = false; // cassette motor flip-flop toggled by PC3 rising edge

    // PCG-700 add-on registers.
    uint8_t pcgData_ = 0, pcgAddr_ = 0, pcgCtrl_ = 0xff;

    Pit8253 pit_;
    Tape tape_;
    Beeper beeper_;
    AudioSink audioSink_ = nullptr;

    uint32_t phase_ = 0;
    unsigned line_ = 0, frameTicks_ = 0;
    bool frameFlag_ = false;
    bool vblank_ = true;
    bool blink_ = false, tempo_ = false;
    uint32_t blinkCounter_ = 0, tempoCounter_ = 0;
    uint32_t blinkPeriod_ = CpuHz / 3;          // 1.5 Hz square wave
    uint32_t tempoPeriod_ = CpuHz * 10u / 345u; // 34.5 Hz square wave
    bool speaker_ = true;

    void lineAdvance();
    uint8_t keyboard() const;
    uint8_t readPC() const;
    void writeMemoryMapped(uint16_t address, uint8_t value);
    uint8_t readMemoryMapped(uint16_t address);
    void setPC(uint8_t value);
    void markCharbaseDirty(unsigned offset);
};
}
