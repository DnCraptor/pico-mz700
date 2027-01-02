// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include "mz/Machine.h"
#include "mz700/Pit8253.h"

namespace mz800 {
// Sharp MZ-800 (MZ-800/811/821/831 share this core): Z80 at 3.546894 MHz,
// 64 KiB RAM, 16 KiB combined monitor/CGROM loaded from SD, four 8 KiB VRAM
// planes, GDG display generator, 8255 PPI, 8253 CTC, Z80 PIO and SN76489 PSG.
// The GDG DMD bit 3 selects the MZ-700 compatibility mode (rear SW1 "700").
class Machine : public mz::Machine {
public:
    static constexpr unsigned Width = mz::VideoWidth;
    static constexpr unsigned Height = mz::VideoHeight;
    static constexpr unsigned Stride = mz::VideoStride;
    static constexpr unsigned CpuHz = mz::CpuHz;
    static constexpr unsigned RomSize = 16384;
    static constexpr unsigned FrameLines = mz::FrameLines;
    static constexpr unsigned LineUnits = mz::LineUnits;
    static constexpr unsigned LineTicks = mz::LineTicks;

    mz::Model model() const override { return mz::Model::Mz800; }
    const char* modelName() const override { return "MZ-800"; }
    size_t romSize() const override { return RomSize; }

    // main: 16 KiB combined ROM (0000-0FFF monitor, 1000-1FFF CGROM,
    // 2000-3FFF upper monitor).  second: unused.
    void setRoms(const uint8_t* main, const uint8_t* second) override;
    void powerOn() override;
    bool bootTape(uint16_t& entry, uint16_t& stack) override;

    mz700::Tape& tape() override { return tape_; }

    mz::MemoryPage memoryPage(unsigned page) override;
    uint8_t read(uint16_t address) override;
    void write(uint16_t address, uint8_t value) override;
    uint8_t in(uint16_t port) override;
    void out(uint16_t port, uint8_t value) override;

    void key(unsigned row, unsigned bit, bool pressed) override;
    void releaseKeys() override;

    void advance(unsigned ticks) override;
    bool irqActive() const override;
    int interruptVectorByte() override;
    bool takeReset() override { return false; }

    bool takeFrame() override {
        const bool f = frameFlag_;
        frameFlag_ = false;
        return f;
    }
    uint32_t frameTick() const override { return phase_ / 5u; }

    void renderLine(unsigned y, uint8_t* dst) const override;
    void renderPackedLine(unsigned y, uint8_t* dst) const override;
    void invalidateVideo() override;
    bool takeVideoDirty(unsigned y, unsigned slot) override {
        const uint8_t bit = uint8_t(1u << slot);
        const bool dirty = (videoDirty_[y] & bit) != 0;
        if (dirty) allDirty_ = false;
        videoDirty_[y] &= uint8_t(~bit);
        return dirty;
    }

    void setAudioSink(AudioSink sink) override { audioSink_ = sink; }
    using mz::Machine::AudioSink;

private:
    static constexpr unsigned PlaneSize = 0x2000;

    struct PioPort {
        uint8_t mode = 0;        // 0 output, 1/2 input, 3 user (mode 3)
        uint8_t ioMask = 0;      // mode 3: bits configured as inputs
        uint8_t intMask = 0;     // ICW mask (1 = masked out)
        uint8_t vector = 0;      // even vector written as IVW
        uint8_t out = 0;         // data output latch
        uint8_t intCtrl = 0;     // last ICW byte
        uint8_t expect = 0;      // 0 command, 1 IOMCW, 2 INTMCW
        bool intEnabled = false;
        bool lastCond = false;
        bool pending = false;
    };

    struct Psg {
        struct Channel {
            uint16_t divider = 0;
            uint16_t timer = 0;
            uint8_t latchDivider = 0;
            uint8_t atten = 15;
            uint8_t output = 0;
        } tone[3];
        struct Noise {
            uint16_t shift = 0x4000;
            uint16_t timer = 0;
            uint8_t divType = 0;
            uint8_t type = 0;
            uint8_t atten = 15;
            uint8_t output = 0;
        } noise;
        uint8_t latchCs = 0;
        bool latchAttn = false;

        void reset();
        void write(uint8_t value);
        void run(unsigned n);
        int32_t sample() const;
    };

    const uint8_t* rom_ = nullptr;
    uint8_t ram_[65536]{};
    uint8_t vram_[4][PlaneSize]{};
    uint8_t keys_[10]{};
    uint8_t videoDirty_[Height]{};
    bool allDirty_ = false; // nothing has been taken since invalidateVideo()

    // Memory banking flags (I/O ports E0..E6 and IN E0/E1).
    bool rom0000_ = true;
    bool rom1000_ = true;
    bool vramOn_ = true;
    bool romE000_ = true;
    bool prohibited_ = false;

    // GDG registers.
    uint8_t dmd_ = 0;          // Display Mode Register (port CEh)
    uint8_t border_ = 0;       // border colour (xxCFh, high byte 6)
    uint8_t palgrp_ = 0;
    uint8_t pal_[4]{};
    uint8_t wfPlane_ = 0x01;
    uint8_t wfMode_ = 0;
    uint8_t rfPlane_ = 0x01;
    uint8_t rfSearch_ = 0;
    uint8_t wfRfBank_ = 0;
    uint8_t writePlanes_[2]{};   // see updateVramAccess()
    uint8_t writeSelected_[2]{};
    uint16_t scrollSsa_ = 0;
    uint16_t scrollSea_ = 125 << 6;
    uint16_t scrollSw_ = 125 << 6;
    uint16_t scrollSof_ = 0;
    bool scrollEnabled_ = false;
    uint8_t cksw_ = 0;

    // 8255 PPI.
    uint8_t ppiPa_ = 0xff;
    uint8_t pc0_ = 0, pc1_ = 0, pc2_ = 0, pc3_ = 0;
    bool motorRemote_ = false;
    uint8_t gate700_ = 0;

    // 8253 CTC (CTC0 clocked at GDG/16, CTC1 by HSYNC, OUT1 -> CLK2).
    mz700::Pit8253 pit_;
    uint32_t ctc0Phase_ = 0;

    // Z80 PIO (ports FCh..FFh: A ctrl, B ctrl, A data, B data).
    PioPort pio_[2];

    // SN76489 PSG (port F2h).
    Psg psg_;

    // Cassette (MZT/MZF via monitor routines).
    mz700::Tape tape_;

    // Audio mixer.
    AudioSink audioSink_ = nullptr;
    uint32_t audioPhase_ = 0;
    int32_t audioDc_ = 0;
    uint32_t psgPhase_ = 0;

    // Raster timing.
    uint32_t phase_ = 0;
    unsigned line_ = 0;
    bool frameFlag_ = false;
    bool vblank_ = true; // VBLN signal: 1 while the picture is active
    bool blink_ = false;
    uint32_t blinkCounter_ = 0;
    bool tempo_ = false;
    uint16_t tempoLines_ = 0;

    bool mz700Mode() const { return (dmd_ & 0x08) != 0; }
    bool scrw640() const { return (dmd_ & 0x04) != 0; }
    bool hicolor() const { return (dmd_ & 0x02) != 0; }
    bool vbank() const { return (dmd_ & 0x01) != 0; }
    uint16_t displayMode() const { return dmd_ & 0x0f; }
    bool dmd0c() const { return (dmd_ & 0x0c) == 0x0c; }

    void mapChange();
    void updateScrollState();
    void updateVramAccess();
    void setGate700(uint8_t value);
    bool hblnActive() const;

    uint16_t vramOffset700(uint16_t addr) const;
    uint8_t vramMz700Read(uint16_t offset);
    void vramMz700Write(uint16_t offset, uint8_t value);
    uint8_t vramMz800Read(uint16_t offset);
    void vramMz800Write(uint16_t offset, uint8_t value);
    uint16_t scrollShift(uint16_t addr) const;
    bool cpuScrollApplies() const;
    void markLineDirty(unsigned y);
    void markNativeVramDirty(uint16_t phy);
    void markMz700VramDirty(uint16_t offset);

    uint8_t ppiRead(unsigned reg);
    void ppiWrite(unsigned reg, uint8_t value);
    void setPc(uint8_t value);
    void setPcBit(unsigned bit, bool on);
    uint8_t ppiReadPortC();

    void ctcWrite(unsigned reg, uint8_t value);
    uint8_t ctcRead(unsigned reg);

    uint8_t pioRead(unsigned reg);
    void pioWrite(unsigned reg, uint8_t value);
    void pioEvaluate(PioPort& p, uint8_t pins, bool arm);
    void pioUpdateInterrupts(bool arm);
    uint8_t pioInputA() const;
    uint8_t pioInput(uint8_t pins) const;
    uint8_t pioData(unsigned id) const;

    void gdgWrite(uint16_t port, uint8_t value);
    uint8_t gdgStatusPort() const;
    uint8_t gdgStatusMem() const;
    void setDmd(uint8_t value);
    void paletteAfterMz700();
    void writeScrollReg(unsigned reg, uint8_t value);

    void soundAdvance(unsigned ticks);
    void audioEmit();
    void updateIrqState();
};
} // namespace mz800
