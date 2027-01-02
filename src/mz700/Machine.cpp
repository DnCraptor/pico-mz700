// SPDX-License-Identifier: GPL-3.0-or-later
#include "Machine.h"
#include <cstring>
#include "HotCode.h"

namespace mz700 {
namespace {
constexpr unsigned VramCharBytes = 40u * 25u;
constexpr unsigned VramAttrOffset = 0x800u;
constexpr unsigned ActiveLineTicks = 128u;
constexpr unsigned HblankStartUnits = ActiveLineTicks * 5u;
}

void Machine::setRoms(const uint8_t* ipl, const uint8_t* font) {
    ipl_ = ipl;
    font_ = font;
    ++mapRevision;
    if (font_) std::memcpy(pcg_, font_, sizeof pcg_);
    invalidateVideo();
}

void Machine::powerOn() {
    std::memset(ram_, 0, sizeof ram_);
    std::memset(vram_, 0, sizeof vram_);
    std::memset(vram_ + VramAttrOffset, 0x71, 0x400);
    std::memset(keys_, 0, sizeof keys_);
    if (font_) std::memcpy(pcg_, font_, sizeof pcg_);
    monLow_ = monHigh_ = true;
    ++mapRevision;
    pa_ = 0xff;
    pcOut_ = 0x08;
    ppiControl_ = 0x8b;
    motorRemote_ = false;
    pcgData_ = pcgAddr_ = 0;
    pcgCtrl_ = 0xff;
    pit_.reset();
    tape_.setMotor(false);
    tape_.setDataOut(false);
    tape_.rewind();
    beeper_.reset();
    phase_ = 0;
    line_ = 0;
    frameTicks_ = 0;
    frameFlag_ = false;
    vblank_ = false;
    blink_ = tempo_ = false;
    blinkCounter_ = tempoCounter_ = 0;
    speaker_ = pit_.output(0);
    invalidateVideo();
}

bool Machine::bootTape(uint16_t& entry, uint16_t& stack) {
    const uint8_t* h = tape_.firstHeader();
    Tape::Program program{};
    if (!Tape::directProgram(h, program)) return false;
    uint8_t header[Tape::HeaderSize];
    std::memcpy(header, h, sizeof header);
    powerOn(); // RAM/peripherals reset; mounted tape survives
    // Monitor work area: the 128-byte tape header lives at 10F0h.
    std::memcpy(ram_ + 0x10f0, header, sizeof header);
    if (!tape_.readFirstBody(ram_ + program.load, program.size)) {
        powerOn();
        return false;
    }
    // Expose the loaded body at its execution address.
    if (program.load < 0x1000 || program.entry < 0x1000) monLow_ = false;
    if (program.load >= 0xd000 || program.entry >= 0xd000) monHigh_ = false;
    ++mapRevision;
    tape_.consumeFirstRecord();
    // Monitor handoff state after a successful LOAD.
    ppiControl_ = 0x8a;
    setPC(0x0c); // PC2 interrupt mask on, PC3 motor line high (remote still off)
    entry = program.entry;
    stack = monHigh_ ? 0xcffe : 0xfffe;
    return true;
}

mz::MemoryPage MZ_HOT(memory_page) Machine::memoryPage(unsigned page) {
    if (page >= 32) return {nullptr, nullptr};
    const unsigned base = page << 11;
    if (base < 0x1000) {
        if (monLow_) return {ipl_ ? ipl_ + base : nullptr, nullptr};
        return {ram_ + base, ram_ + base};
    }
    if (base >= 0xd000 && monHigh_) {
        if (base < 0xe000) return {vram_ + (base - 0xd000), nullptr};
        return {nullptr, nullptr}; // memory-mapped I/O and empty area
    }
    return {ram_ + base, ram_ + base};
}

uint8_t MZ_HOT(read) Machine::read(uint16_t a) {
    if (a < 0x1000 && monLow_)
        return ipl_ ? ipl_[a] : 0xff;
    if (a >= 0xd000 && monHigh_) {
        if (a < 0xe000) return vram_[a - 0xd000];
        if (a < 0xe010) return readMemoryMapped(a);
        return 0xff;
    }
    return ram_[a];
}

void MZ_HOT(write) Machine::write(uint16_t a, uint8_t v) {
    if (a < 0x1000 && monLow_) return; // ROM
    if (a >= 0xd000 && monHigh_) {
        if (a < 0xe000) {
            const unsigned index = a - 0xd000;
            if (vram_[index] != v) {
                vram_[index] = v;
                markCharbaseDirty(index);
            }
            return;
        }
        if (a < 0xe013) writeMemoryMapped(a, v);
        return;
    }
    ram_[a] = v;
}

void Machine::markCharbaseDirty(unsigned offset) {
    unsigned charIndex = UINT32_MAX;
    if (offset < VramAttrOffset) {
        if (offset < VramCharBytes) charIndex = offset;
    } else if (offset >= VramAttrOffset && offset < VramAttrOffset + VramCharBytes) {
        charIndex = offset - VramAttrOffset;
    }
    if (charIndex == UINT32_MAX) return;
    const unsigned first = (charIndex / 40u) * 8u;
    if (first >= Height) return;
    for (unsigned y = 0; y < 8 && first + y < Height; ++y)
        videoDirty_[first + y] |= 3;
}

uint8_t Machine::readMemoryMapped(uint16_t a) {
    const unsigned off = a - 0xe000u;
    switch (off) {
    case 0: return pa_;
    case 1: return keyboard();
    case 2: return readPC();
    case 3: return ppiControl_;
    case 4: case 5: case 6: case 7: return pit_.read(off - 4);
    case 8: {
        uint8_t r = 0x7e;
        if ((phase_ % LineUnits) < HblankStartUnits) r |= 0x80;
        if (tempo_) r |= 0x01;
        return r;
    }
    default:
        return 0xff;
    }
}

void Machine::writeMemoryMapped(uint16_t a, uint8_t v) {
    const unsigned off = a - 0xe000u;
    switch (off) {
    case 0:
        pa_ = v;
        break;
    case 1:
        break;
    case 2:
        setPC(v);
        break;
    case 3:
        if (v & 0x80) {
            ppiControl_ = v;
        } else {
            const uint8_t mask = uint8_t(1u << ((v >> 1) & 7));
            const uint8_t next = (v & 1) ? uint8_t(pcOut_ | mask)
                                         : uint8_t(pcOut_ & ~mask);
            setPC(next);
        }
        break;
    case 4: case 5: case 6: case 7:
        pit_.write(off - 4, v);
        break;
    case 8:
        pit_.setGate0((v & 1) != 0);
        break;
    case 0x10:
        pcgData_ = v;
        break;
    case 0x11:
        pcgAddr_ = v;
        break;
    case 0x12: {
        const uint8_t old = pcgCtrl_;
        if (!(old & 0x10) && (v & 0x10)) {
            unsigned offset = unsigned(pcgAddr_);
            offset |= unsigned(v & 3) << 8;
            offset |= (v & 4) ? 0xc00u : 0x400u;
            offset &= 0xfff;
            pcg_[offset] = (v & 0x20) ? (font_ ? font_[offset] : 0) : pcgData_;
            invalidateVideo();
        }
        pcgCtrl_ = v;
        if ((old ^ v) & 0x08) invalidateVideo();
        break;
    }
    default:
        break;
    }
}

void Machine::key(unsigned row, unsigned bit, bool pressed) {
    if (row >= 10 || bit >= 8) return;
    const uint8_t mask = uint8_t(1u << bit);
    if (pressed) keys_[row] |= mask;
    else keys_[row] &= uint8_t(~mask);
}

void Machine::releaseKeys() { std::memset(keys_, 0, sizeof keys_); }

uint8_t MZ_HOT(keyboard) Machine::keyboard() const {
    const unsigned column = pa_ & 0x0f;
    if (column >= 10) return 0xff;
    return uint8_t(~keys_[column]);
}

uint8_t Machine::readPC() const {
    uint8_t v = pcOut_ & 0x0f;
    if (motorRemote_) v |= 0x10;
    if (tape_.readData()) v |= 0x20;
    if (blink_) v |= 0x40;
    if (!vblank_) v |= 0x80; // /VBLANK: low during vertical blanking
    return v;
}

void Machine::setPC(uint8_t value) {
    const bool oldMotorLine = (pcOut_ & 0x08) != 0;
    pcOut_ = value;
    const bool newMotorLine = (value & 0x08) != 0;
    // PC3 pulses toggle the cassette motor flip-flop; PC4 reflects it.
    if (!oldMotorLine && newMotorLine) motorRemote_ = !motorRemote_;
    tape_.setMotor(motorRemote_);
    tape_.setDataOut((value & 0x02) != 0);
}

uint8_t MZ_HOT(in) Machine::in(uint16_t port) {
    (void)port;
    return 0xff;
}

void MZ_HOT(out) Machine::out(uint16_t port, uint8_t v) {
    switch (port & 0xff) {
    case 0xe0: monLow_ = false; break;
    case 0xe1: monHigh_ = false; break;
    case 0xe2: monLow_ = true; break;
    case 0xe3: monHigh_ = true; break;
    case 0xe4: monLow_ = true; monHigh_ = true; break;
    case 0xe5: case 0xe6: return; // optional memory lock; unused by MZ-700 software here
    default: (void)v; return;
    }
    ++mapRevision;
}

void MZ_HOT(advance) Machine::advance(unsigned ticks) {
    if (!ticks) return;
    // NE556 timers: cursor blink (1.5 Hz) and the 34.5 Hz status bit.
    blinkCounter_ += ticks;
    while (blinkCounter_ >= blinkPeriod_) {
        blinkCounter_ -= blinkPeriod_;
        blink_ = !blink_;
    }
    tempoCounter_ += ticks;
    while (tempoCounter_ >= tempoPeriod_) {
        tempoCounter_ -= tempoPeriod_;
        tempo_ = !tempo_;
    }

    tape_.advance(ticks);
    if (audioSink_) {
        // From one edge of OUT0 to the next, so that the sound has each of
        // them in its place and not at the end of the batch.
        for (unsigned left = ticks; left;) {
            const unsigned edge = pit_.ticksToEdge();
            const unsigned n = edge < left ? edge : left;
            beeper_.advance(n, pit_.output(0), audioSink_);
            pit_.advance(n);
            left -= n;
        }
    } else {
        pit_.advance(ticks);
    }
    speaker_ = pit_.output(0);

    // Raster timing: 312 lines, 227.2 T-states per line.
    uint64_t remaining = uint64_t(ticks) * 5u;
    while (remaining) {
        const uint32_t inLine = phase_ % LineUnits;
        const uint32_t toLineEnd = LineUnits - inLine;
        if (remaining < toLineEnd) {
            phase_ += uint32_t(remaining);
            remaining = 0;
        } else {
            remaining -= toLineEnd;
            phase_ += toLineEnd;
            if (++line_ >= FrameLines) {
                line_ = 0;
                phase_ = 0;
                frameFlag_ = true;
            }
            vblank_ = line_ >= Height;
            pit_.lineClock();
            speaker_ = pit_.output(0);
        }
    }
}

void Machine::invalidateVideo() {
    std::memset(videoDirty_, 3, sizeof videoDirty_);
}

void Machine::renderLine(unsigned y, uint8_t* dst) const {
    if (!dst) return;
    if (y >= Height) {
        std::memset(dst, 0, Width);
        return;
    }
    const bool pcgActive = !(pcgCtrl_ & 0x08);
    const uint8_t* glyphs = pcgActive ? pcg_ : font_;
    const unsigned charRow = y >> 3;
    const unsigned lineInChar = y & 7u;
    const unsigned base = charRow * 40u;
    for (unsigned x = 0; x < 40; ++x) {
        const uint8_t ch = vram_[base + x];
        const uint8_t attr = vram_[VramAttrOffset + base + x];
        const unsigned code = unsigned(ch) + ((attr & 0x80) ? 256u : 0u);
        const uint8_t g = glyphs ? glyphs[(code << 3) + lineInChar] : 0;
        const uint8_t fg = (attr >> 4) & 7u;
        const uint8_t bg = attr & 7u;
        for (unsigned bit = 0; bit < 8; ++bit) {
            const uint8_t c = (g & (0x80u >> bit)) ? fg : bg;
            *dst++ = c;
            *dst++ = c;
        }
    }
}

void Machine::renderPackedLine(unsigned y, uint8_t* dst) const {
    if (!dst) return;
    if (y >= Height) {
        std::memset(dst, 0, Width / 2);
        return;
    }
    const bool pcgActive = !(pcgCtrl_ & 0x08);
    const uint8_t* glyphs = pcgActive ? pcg_ : font_;
    const unsigned charRow = y >> 3;
    const unsigned lineInChar = y & 7u;
    const unsigned base = charRow * 40u;
    for (unsigned x = 0; x < 40; ++x) {
        const uint8_t ch = vram_[base + x];
        const uint8_t attr = vram_[VramAttrOffset + base + x];
        const unsigned code = unsigned(ch) + ((attr & 0x80) ? 256u : 0u);
        const uint8_t g = glyphs ? glyphs[(code << 3) + lineInChar] : 0;
        const uint8_t fg = (attr >> 4) & 7u;
        const uint8_t bg = attr & 7u;
        for (unsigned bit = 0; bit < 8; ++bit) {
            const uint8_t c = (g & (0x80u >> bit)) ? fg : bg;
            *dst++ = uint8_t((c & 7u) | ((c & 7u) << 4));
        }
    }
}
}

