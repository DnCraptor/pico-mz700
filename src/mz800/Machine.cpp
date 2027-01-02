// SPDX-License-Identifier: GPL-3.0-or-later
// Sharp MZ-800 machine core: Z80, memory banking, GDG video, 8255 PPI,
// 8253 CTC, Z80 PIO, SN76489 PSG and cassette glue.  Written for the
// MZ-800 native mode plus the MZ-700 compatibility mode selected by GDG
// DMD bit 3 (the rear SW1 "700" position of the real machine).
#include "Machine.h"
#include <cstring>
#include "mz/HotCode.h"

namespace mz800 {
namespace {
// SN76489 attenuation is 2 dB per step; linear levels for the mixer.
constexpr int16_t PsgVolume[16] = {
    2800, 2224, 1766, 1403, 1114, 885, 703, 558,
    443, 352, 280, 222, 176, 140, 111, 0
};
constexpr unsigned PlaneI = 1u << 0;
constexpr unsigned PlaneII = 1u << 1;
constexpr unsigned PlaneIII = 1u << 2;
constexpr unsigned PlaneIV = 1u << 3;
constexpr uint32_t TempoRows = 228; // GDG TEMPO toggles every 228 raster rows
constexpr unsigned BlinkHalfMs = 358; // 556 cursor oscillator half period

inline uint8_t igrbFromMzColor(unsigned c) {
    c &= 7u;
    return uint8_t(c ? (8u | c) : 0u);
}

inline uint16_t wrap13(uint16_t v) {
    return uint16_t(v & 0x1fffu);
}

// Bit n of a byte to bit 0 of nibble n.
inline uint32_t spread(uint32_t b) {
    b = (b | (b << 12)) & 0x000f000fu;
    b = (b | (b << 6)) & 0x03030303u;
    return (b | (b << 3)) & 0x11111111u;
}
// Bit n of four to all of byte n.
inline uint32_t byteMask(uint32_t n) {
    return ((n * 0x00204081u) & 0x01010101u) * 0xffu;
}
inline void put32(uint8_t* dst, uint32_t v) {
    __builtin_memcpy(dst, &v, sizeof v);
}
} // namespace

// ---------------------------------------------------------------------------
// SN76489 PSG
// ---------------------------------------------------------------------------
void Machine::Psg::reset() {
    *this = Psg{};
    for (auto& c : tone) c.atten = 15;
    noise.atten = 15;
    noise.shift = 0x4000;
}

void Machine::Psg::write(uint8_t value) {
    const bool latch = (value & 0x80) != 0;
    unsigned cs, attnFlag;
    if (latch) {
        cs = (value >> 5) & 3u;
        attnFlag = (value >> 4) & 1u;
        latchCs = uint8_t(cs);
        latchAttn = attnFlag != 0;
    } else {
        cs = latchCs;
        attnFlag = latchAttn ? 1u : 0u;
    }
    if (attnFlag) {
        const uint8_t a = value & 0x0fu;
        if (cs == 3) noise.atten = a;
        else tone[cs].atten = a;
        return;
    }
    if (cs == 3) {
        // Any non-volume write to the noise channel reloads the control
        // register and resets the 15-bit shift register.
        noise.divType = value & 0x03;
        noise.type = (value >> 2) & 0x01;
        noise.shift = 0x4000;
        noise.output = 0;
        return;
    }
    Channel& c = tone[cs];
    if (latch) {
        c.latchDivider = value & 0x0fu;
        return;
    }
    c.divider = uint16_t((unsigned(value & 0x3fu) << 4) | c.latchDivider);
}

// n internal steps at once: every counter runs from one reload to the next.
void MZ_HOT(mz800_psg) Machine::Psg::run(unsigned n) {
    for (auto& c : tone) {
        if (c.divider == 1) {
            c.output = 1;
            continue;
        }
        unsigned left = n;
        while (left > c.timer) {
            left -= c.timer + 1u;
            c.timer = uint16_t((c.divider ? c.divider : 1024u) - 1u);
            c.output ^= 1u;
        }
        c.timer = uint16_t(c.timer - left);
    }
    const unsigned divType = noise.divType & 3u;
    const unsigned tone2 = tone[2].divider;
    if (divType == 3 && tone2 == 1) {
        noise.output = 1;
        return;
    }
    const unsigned period = divType == 3 ? 2u * (tone2 ? tone2 : 1024u)
                                         : 0x20u << divType;
    while (n > noise.timer) {
        n -= noise.timer + 1u;
        noise.timer = uint16_t(period - 1u);
        const uint16_t bit0 = noise.shift & 1u;
        const uint16_t feedback = noise.type
            ? uint16_t(bit0 ^ ((noise.shift >> 1) & 1u))
            : bit0;
        noise.shift = uint16_t((noise.shift >> 1) | (feedback << 14));
        noise.output = uint8_t(noise.shift & 1u);
    }
    noise.timer = uint16_t(noise.timer - n);
}

int32_t MZ_HOT(mz800_psg_sample) Machine::Psg::sample() const {
    int32_t v = 0;
    for (const auto& c : tone) {
        const int32_t a = PsgVolume[c.atten & 15];
        v += c.output ? a : -a;
    }
    {
        const int32_t a = PsgVolume[noise.atten & 15];
        v += noise.output ? a : -a;
    }
    return v;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------
void Machine::setRoms(const uint8_t* main, const uint8_t* second) {
    (void)second;
    rom_ = main;
    mapChange();
    invalidateVideo();
}

void Machine::powerOn() {
    std::memset(ram_, 0, sizeof ram_);
    std::memset(vram_, 0, sizeof vram_);
    std::memset(keys_, 0, sizeof keys_);
    rom0000_ = rom1000_ = vramOn_ = romE000_ = true;
    prohibited_ = false;
    dmd_ = 0;
    border_ = 0;
    palgrp_ = 0;
    std::memset(pal_, 0, sizeof pal_);
    wfPlane_ = 0x01;
    wfMode_ = 0;
    rfPlane_ = 0x01;
    rfSearch_ = 0;
    wfRfBank_ = 0;
    scrollSsa_ = 0;
    scrollSea_ = 125u << 6;
    scrollSw_ = 125u << 6;
    scrollSof_ = 0;
    scrollEnabled_ = false;
    updateVramAccess();
    cksw_ = 0;
    ppiPa_ = 0xff;
    pc0_ = pc1_ = pc2_ = pc3_ = 0;
    motorRemote_ = false;
    gate700_ = 0;
    pit_.reset();
    pit_.gate(0, true); // native mode: GATE0 is tied high
    ctc0Phase_ = 0;
    pio_[0] = PioPort{};
    pio_[1] = PioPort{};
    psg_.reset();
    tape_.setMotor(false);
    tape_.setDataOut(false);
    tape_.rewind();
    audioPhase_ = 0;
    audioDc_ = 0;
    psgPhase_ = 0;
    phase_ = 0;
    line_ = 0;
    frameFlag_ = false;
    vblank_ = true;
    blink_ = false;
    blinkCounter_ = 0;
    tempo_ = false;
    tempoLines_ = 0;
    lastBusRead = 0;
    ghostByte = 0;
    mapChange();
    invalidateVideo();
}

bool Machine::bootTape(uint16_t& entry, uint16_t& stack) {
    (void)entry;
    (void)stack;
    // Direct MZF launch on MZ-800 needs the monitor handoff state; not yet
    // implemented.  Cassette playback through the monitor "L" command works.
    return false;
}

void Machine::mapChange() {
    // CPU bank mapping does not change the video source: the GDG always
    // reads the VRAM planes directly.  Only DMD changes invalidate video.
    ++mapRevision;
}

void MZ_HOT(mz800_invalidate) Machine::invalidateVideo() {
    if (allDirty_) return;
    for (auto& line : videoDirty_) line = 3u;
    allDirty_ = true;
}

inline void Machine::markLineDirty(unsigned y) {
    if (y < Height) videoDirty_[y] |= 3u;
}

inline void Machine::markNativeVramDirty(uint16_t phy) {
    markLineDirty(phy / 40u);
    if (scrollEnabled_) {
        // The places that scrollShift() may have brought here; one too many
        // only redraws a line.
        markLineDirty(wrap13(uint16_t(phy - scrollSof_)) / 40u);
        markLineDirty(wrap13(uint16_t(phy - scrollSof_ + scrollSw_)) / 40u);
    }
}

inline void Machine::markMz700VramDirty(uint16_t offset) {
    if (dmd0c() || offset < 0x1000) {
        invalidateVideo();
        return;
    }
    const unsigned cell = offset & 0x3ffu;
    const unsigned charRow = cell / 40u;
    if (charRow >= 25) return;
    for (unsigned i = 0; i < 8; ++i) markLineDirty(charRow * 8u + i);
}

void Machine::key(unsigned row, unsigned bit, bool pressed) {
    if (row >= 10 || bit >= 8) return;
    const uint8_t mask = uint8_t(1u << bit);
    if (pressed) keys_[row] |= mask;
    else keys_[row] &= uint8_t(~mask);
}

void Machine::releaseKeys() {
    std::memset(keys_, 0, sizeof keys_);
}

// ---------------------------------------------------------------------------
// Hardware scroll
// ---------------------------------------------------------------------------
void Machine::updateScrollState() {
    scrollEnabled_ = scrollSof_ > 0 &&
                     scrollSsa_ <= 0x1e00 &&
                     scrollSea_ >= 0x0140 &&
                     scrollSw_ > scrollSof_ &&
                     scrollSea_ > scrollSsa_;
}

inline uint16_t Machine::scrollShift(uint16_t addr) const {
    addr = wrap13(addr);
    if (scrollEnabled_ && addr >= scrollSsa_ && addr < scrollSea_) {
        if (addr >= uint16_t(scrollSea_ - scrollSof_))
            return wrap13(uint16_t(addr + scrollSof_ - scrollSw_));
        return wrap13(uint16_t(addr + scrollSof_));
    }
    return addr;
}

inline bool Machine::cpuScrollApplies() const {
    if (mz700Mode()) return false;
    if (hicolor()) return true;
    return vbank() == (wfRfBank_ != 0);
}

void Machine::writeScrollReg(unsigned reg, uint8_t value) {
    const uint16_t sof = scrollSof_, sw = scrollSw_, ssa = scrollSsa_, sea = scrollSea_;
    switch (reg) {
    case 0x01: // SOF low
        scrollSof_ = uint16_t((scrollSof_ & (3u << 11)) | ((value & 0xffu) << 3));
        break;
    case 0x02: // SOF high
        scrollSof_ = uint16_t((scrollSof_ & (0xffu << 3)) | ((value & 0x03u) << 11));
        break;
    case 0x03:
        scrollSw_ = uint16_t((value & 0x7fu) << 6);
        break;
    case 0x04:
        scrollSsa_ = uint16_t((value & 0x7fu) << 6);
        break;
    case 0x05:
        scrollSea_ = uint16_t((value & 0x7fu) << 6);
        break;
    case 0x06:
        border_ = value & 0x0f; // not displayed: the picture has no border
        return;
    case 0x07:
        // CKSW superimpose bit: visible on port CEh status bit 2.
        cksw_ = (value >> 7) & 1u;
        return;
    default:
        return;
    }
    if (sof == scrollSof_ && sw == scrollSw_ && ssa == scrollSsa_ && sea == scrollSea_)
        return;
    const bool was = scrollEnabled_;
    updateScrollState();
    if (was || scrollEnabled_) invalidateVideo();
}

// ---------------------------------------------------------------------------
// VRAM controllers
// ---------------------------------------------------------------------------
inline uint16_t Machine::vramOffset700(uint16_t addr) const {
    return dmd0c() ? uint16_t((addr >> 1) & 0x1fffu)
                   : uint16_t(addr & 0x1fffu);
}

uint8_t MZ_HOT(mz800_vread700) Machine::vramMz700Read(uint16_t offset) {
    offset &= 0x1fff;
    // Fast path used by normal MZ-700 compatible text code.
    if (!rfSearch_ && rfPlane_ == PlaneI) return vram_[0][offset];
    const uint8_t va = vram_[0][offset];
    const uint8_t vc = vram_[2][offset];
    const unsigned plane = rfPlane_;
    // Latches of planes II/IV are approximated as 0xff (no raster latch).
    const uint8_t x2 = 0xff, x4 = 0xff;
    if (!rfSearch_) {
        uint8_t ret = 0xff;
        if (plane & PlaneI) ret &= va;
        if (plane & PlaneII) ret &= x2;
        if (plane & PlaneIII) ret &= vc;
        if (plane & PlaneIV) ret &= x4;
        return ret;
    }
    if (!wfRfBank_)
        return uint8_t(((plane & PlaneI) ? va : uint8_t(~va)) &
                       ((plane & PlaneII) ? x2 : uint8_t(~x2)));
    return uint8_t(((plane & PlaneIII) ? vc : uint8_t(~vc)) &
                   ((plane & PlaneIV) ? x4 : uint8_t(~x4)));
}

void MZ_HOT(mz800_vwrite700) Machine::vramMz700Write(uint16_t offset, uint8_t value) {
    offset &= 0x1fff;
    auto op = [&](uint8_t old, bool selected) -> uint8_t {
        switch (wfMode_) {
        case 0: return value;
        case 1: return uint8_t(old ^ value);
        case 2: return uint8_t(old | value);
        case 3: return uint8_t(old & uint8_t(~value));
        case 4: return selected ? value : 0x00;
        case 6: return selected ? uint8_t(old | value)
                                : uint8_t(old & uint8_t(~value));
        default: return value;
        }
    };
    const bool special = (wfMode_ & 4u) != 0; // REPLACE / PSET
    if (special) {
        if (wfRfBank_)
            vram_[2][offset] = op(vram_[2][offset], (wfPlane_ & PlaneIII) != 0);
        else
            vram_[0][offset] = op(vram_[0][offset], (wfPlane_ & PlaneI) != 0);
    } else {
        if (wfPlane_ & PlaneI)
            vram_[0][offset] = op(vram_[0][offset], true);
        if (wfPlane_ & PlaneIII)
            vram_[2][offset] = op(vram_[2][offset], true);
    }
    markMz700VramDirty(offset);
}

uint8_t MZ_HOT(mz800_vread) Machine::vramMz800Read(uint16_t offset) {
    offset &= 0x3fff;
    uint16_t phy = scrw640() ? uint16_t(offset >> 1) : offset;
    if (cpuScrollApplies()) phy = scrollShift(phy);
    const bool odd = (offset & 1u) != 0;
    const unsigned plane = rfPlane_;

    if (rfSearch_) {
        uint8_t search = 0xff, notsearch = 0x00;
        if (hicolor()) {
            if (scrw640()) {
                if (plane & PlaneI) search = odd ? vram_[1][phy] : vram_[0][phy];
                else notsearch = odd ? vram_[1][phy] : vram_[0][phy];
                if (plane & PlaneIII) search &= odd ? vram_[3][phy] : vram_[2][phy];
                else notsearch |= odd ? vram_[3][phy] : vram_[2][phy];
            } else {
                if (plane & PlaneI) search &= vram_[0][phy]; else notsearch |= vram_[0][phy];
                if (plane & PlaneII) search &= vram_[1][phy]; else notsearch |= vram_[1][phy];
                if (plane & PlaneIII) search &= vram_[2][phy]; else notsearch |= vram_[2][phy];
                if (plane & PlaneIV) search &= vram_[3][phy]; else notsearch |= vram_[3][phy];
            }
        } else if (scrw640()) {
            if (wfRfBank_) {
                if (plane & PlaneIII) search = odd ? vram_[3][phy] : vram_[2][phy];
                else notsearch = odd ? vram_[3][phy] : vram_[2][phy];
            } else {
                if (plane & PlaneI) search = odd ? vram_[1][phy] : vram_[0][phy];
                else notsearch = odd ? vram_[1][phy] : vram_[0][phy];
            }
        } else {
            if (wfRfBank_) {
                if (plane & PlaneIII) search &= vram_[2][phy]; else notsearch |= vram_[2][phy];
                if (plane & PlaneIV) search &= vram_[3][phy]; else notsearch |= vram_[3][phy];
            } else {
                if (plane & PlaneI) search &= vram_[0][phy]; else notsearch |= vram_[0][phy];
                if (plane & PlaneII) search &= vram_[1][phy]; else notsearch |= vram_[1][phy];
            }
        }
        return uint8_t(search & uint8_t(~notsearch));
    }

    if (!plane) return 0xff;
    uint8_t ret = 0xff;
    if (plane & PlaneI)
        ret &= (scrw640() && odd) ? vram_[1][phy] : vram_[0][phy];
    if ((plane & PlaneII) && !scrw640())
        ret &= vram_[1][phy];
    if (plane & PlaneIII)
        ret &= (scrw640() && odd) ? vram_[3][phy] : vram_[2][phy];
    if ((plane & PlaneIV) && !scrw640())
        ret &= vram_[3][phy];
    return ret;
}

// Which planes a write reaches, and which of them are selected: from the write
// format register and DMD, for even and odd addresses.
void Machine::updateVramAccess() {
    // REPLACE/PSET: the selected planes get the value, the other available
    // ones 0 / a reset.
    unsigned avail = hicolor() ? (PlaneI | PlaneII | PlaneIII | PlaneIV) : 0u;
    avail |= wfRfBank_ ? (PlaneIII | PlaneIV) : (PlaneI | PlaneII);
    for (unsigned odd = 0; odd < 2; ++odd) {
        // 640 dots: planes I/III hold the even bytes, II/IV the odd ones, and
        // only the group bits (I for I/II, III for III/IV) count.
        const unsigned maps = !scrw640() ? 0x0fu
            : odd ? (PlaneII | PlaneIV) : (PlaneI | PlaneIII);
        unsigned selected = wfPlane_, usable = avail;
        if (scrw640()) {
            const auto group = [](unsigned m) {
                return ((m & PlaneI) ? (PlaneI | PlaneII) : 0u) |
                       ((m & PlaneIII) ? (PlaneIII | PlaneIV) : 0u);
            };
            selected = group(selected);
            usable = group(usable);
        }
        selected &= maps;
        writeSelected_[odd] = uint8_t(selected);
        writePlanes_[odd] = uint8_t((wfMode_ & 4u) ? usable & maps : selected);
    }
}

void MZ_HOT(mz800_vwrite) Machine::vramMz800Write(uint16_t offset, uint8_t value) {
    offset &= 0x3fff;
    const unsigned odd = offset & 1u;
    const unsigned planes = writePlanes_[odd];
    if (!planes) return;
    uint16_t phy = scrw640() ? uint16_t(offset >> 1) : offset;
    if (scrollEnabled_ && cpuScrollApplies()) phy = scrollShift(phy);
    phy &= PlaneSize - 1;

    // new = (old & keep) ^ flip, for selected planes and for the others
    uint8_t keep = 0, flip = value, otherKeep = 0, otherFlip = 0;
    if (wfMode_ == 1) keep = 0xff;
    else if (wfMode_ == 2) keep = uint8_t(~value);
    else if (wfMode_ == 3) { keep = uint8_t(~value); flip = 0; }
    else if (wfMode_ == 6) keep = otherKeep = uint8_t(~value);
    const unsigned selected = writeSelected_[odd];
    for (unsigned p = 0; p < 4; ++p) {
        if (!(planes & (1u << p))) continue;
        uint8_t& cell = vram_[p][phy];
        cell = (selected & (1u << p)) ? uint8_t((cell & keep) ^ flip)
                                      : uint8_t((cell & otherKeep) ^ otherFlip);
    }
    markNativeVramDirty(phy);
}

// ---------------------------------------------------------------------------
// Memory map / CPU bus
// ---------------------------------------------------------------------------
mz::MemoryPage MZ_HOT(mz800_memory_page) Machine::memoryPage(unsigned page) {
    if (page >= 32) return {nullptr, nullptr};
    const uint32_t base = page << 11;

    if (prohibited_ && base >= 0xe000) return {nullptr, nullptr};

    if (base < 0x1000) {
        if (rom0000_)
            return rom_ ? mz::MemoryPage{rom_ + base, nullptr}
                        : mz::MemoryPage{nullptr, nullptr};
        return {ram_ + base, ram_ + base};
    }
    if (base < 0x2000) {
        if (rom1000_)
            return rom_ ? mz::MemoryPage{rom_ + (base & 0x3fffu), nullptr}
                        : mz::MemoryPage{nullptr, nullptr};
        return {ram_ + base, ram_ + base};
    }
    if (base < 0x8000) return {ram_ + base, ram_ + base};
    if (base < 0xc000) {
        if (!mz700Mode() && vramOn_ && (scrw640() || base < 0xa000))
            return {nullptr, nullptr};
        if (mz700Mode() && vramOn_ && dmd0c() && base >= 0xa000)
            return {nullptr, nullptr};
        return {ram_ + base, ram_ + base};
    }
    if (base < 0xd000) { // C000-CFFF: CG-RAM in 700 compat mode
        if (mz700Mode() && vramOn_) return {nullptr, nullptr};
        return {ram_ + base, ram_ + base};
    }
    if (base < 0xe000) { // D000-DFFF: text/attribute VRAM in 700 compat mode
        if (mz700Mode() && romE000_) return {nullptr, nullptr};
        return {ram_ + base, ram_ + base};
    }
    if (base < 0xe800) {
        // E000-E7FF always goes through the slow path: mapped ports,
        // ghost area and the start of the upper monitor ROM.
        return {nullptr, nullptr};
    }
    if (romE000_)
        return rom_ ? mz::MemoryPage{rom_ + (base & 0x3fffu), nullptr}
                    : mz::MemoryPage{nullptr, nullptr};
    return {ram_ + base, ram_ + base};
}

uint8_t MZ_HOT(mz800_read) Machine::read(uint16_t addr) {
    if (prohibited_ && addr >= 0xe000) return lastBusRead;

    uint8_t v;
    if (addr < 0x1000) {
        v = rom0000_ ? (rom_ ? rom_[addr & 0x3fffu] : 0xff) : ram_[addr];
    } else if (addr < 0x2000) {
        v = rom1000_ ? (rom_ ? rom_[addr & 0x3fffu] : 0xff) : ram_[addr];
    } else if (addr < 0x8000) {
        v = ram_[addr];
    } else if (addr < 0xc000) {
        if (!mz700Mode() && vramOn_ && (scrw640() || addr < 0xa000))
            v = vramMz800Read(uint16_t(addr & 0x3fffu));
        else if (mz700Mode() && vramOn_ && dmd0c() && addr >= 0xa000)
            v = vramMz700Read(vramOffset700(addr));
        else
            v = ram_[addr];
    } else if (addr < 0xd000) {
        if (mz700Mode() && vramOn_)
            v = vramMz700Read(vramOffset700(addr));
        else
            v = ram_[addr];
    } else if (addr < 0xe000) {
        if (mz700Mode() && romE000_)
            v = vramMz700Read(vramOffset700(addr));
        else
            v = ram_[addr];
    } else {
        if (romE000_) {
            if (addr < 0xe010) {
                if (!mz700Mode()) {
                    v = 0xff;
                } else if (addr == 0xe008) {
                    v = gdgStatusMem();
                } else if (addr <= 0xe003) {
                    v = ppiRead(addr & 3u);
                } else if (addr <= 0xe006) {
                    v = ctcRead(addr & 3u);
                } else {
                    v = lastBusRead; // E007, E009..E00F: nobody drives the bus
                }
            } else {
                v = rom_ ? rom_[addr & 0x3fffu] : 0xff;
            }
        } else {
            v = ram_[addr];
        }
    }
    ghostByte = v;
    lastBusRead = v;
    return v;
}

void MZ_HOT(mz800_write) Machine::write(uint16_t addr, uint8_t value) {
    ghostByte = value;
    if (prohibited_ && addr >= 0xe000) return;

    if (addr < 0x1000) {
        if (!rom0000_) ram_[addr] = value;
        return;
    }
    if (addr < 0x2000) {
        if (!rom1000_) ram_[addr] = value;
        return;
    }
    if (addr < 0x8000) {
        ram_[addr] = value;
        return;
    }
    if (addr < 0xc000) {
        if (!mz700Mode() && vramOn_ && (scrw640() || addr < 0xa000)) {
            vramMz800Write(uint16_t(addr & 0x3fffu), value);
        } else if (mz700Mode() && vramOn_ && dmd0c() && addr >= 0xa000) {
            vramMz700Write(vramOffset700(addr), value);
        } else {
            ram_[addr] = value;
        }
        return;
    }
    if (addr < 0xd000) {
        if (mz700Mode() && vramOn_)
            vramMz700Write(vramOffset700(addr), value);
        else
            ram_[addr] = value;
        return;
    }
    if (addr < 0xe000) {
        if (mz700Mode() && romE000_)
            vramMz700Write(vramOffset700(addr), value);
        else
            ram_[addr] = value;
        return;
    }
    if (romE000_) {
        if (addr > 0xe008) return; // upper ROM or native E000..E00F: ignored
        if (!mz700Mode()) return;
        if (addr == 0xe008) {
            setGate700(value & 0x01u);
        } else if (addr <= 0xe003) {
            ppiWrite(addr & 3u, value);
        } else {
            ctcWrite(addr & 3u, value);
        }
        return;
    }
    ram_[addr] = value;
}

// ---------------------------------------------------------------------------
// 8255 PPI
// ---------------------------------------------------------------------------
uint8_t MZ_HOT(mz800_ppiread) Machine::ppiRead(unsigned reg) {
    switch (reg) {
    case 0: {
        const unsigned col = ppiPa_ & 0x0fu;
        return col < 10 ? ppiPa_ : 0xff;
    }
    case 1: {
        const unsigned col = ppiPa_ & 0x0fu;
        if (col >= 10) return 0xff;
        return uint8_t(~keys_[col]);
    }
    case 2:
        return ppiReadPortC();
    default:
        return 0x00;
    }
}

void MZ_HOT(mz800_setpc) Machine::setPc(uint8_t value) {
    const bool oldPc3 = pc3_ != 0;
    pc0_ = value & 1u;
    pc1_ = (value >> 1) & 1u;
    pc2_ = (value >> 2) & 1u;
    pc3_ = (value >> 3) & 1u;
    if (!oldPc3 && pc3_) motorRemote_ = !motorRemote_;
    tape_.setMotor(motorRemote_);
    tape_.setDataOut(pc1_ != 0);
    updateIrqState();
}

void Machine::setPcBit(unsigned bit, bool on) {
    uint8_t pc = uint8_t(pc0_ | (pc1_ << 1) | (pc2_ << 2) | (pc3_ << 3));
    if (on) pc |= uint8_t(1u << bit);
    else pc &= uint8_t(~(1u << bit));
    setPc(pc);
}

void MZ_HOT(mz800_ppiwrite) Machine::ppiWrite(unsigned reg, uint8_t value) {
    switch (reg) {
    case 0:
        ppiPa_ = value;
        // PA7 low holds the 556 cursor-blink oscillator in reset.
        if ((value & 0x80) == 0) {
            blink_ = false;
            blinkCounter_ = 0;
        }
        break;
    case 1:
        break;
    case 2:
        setPc(value & 0x0fu);
        break;
    case 3:
        if (value & 0x80) {
            if (value == 0x8a) {
                // Mode 0: Port A/B in, Port C upper in, lower out.
                ppiPa_ = 0x00;
                setPcBit(0, false);
                setPcBit(1, false);
                setPcBit(2, false);
            }
        } else {
            const unsigned bit = (value >> 1) & 7u;
            if (bit < 4) setPcBit(bit, (value & 1u) != 0);
        }
        break;
    default:
        break;
    }
}

uint8_t MZ_HOT(mz800_portc) Machine::ppiReadPortC() {
    uint8_t v = 0;
    if (vblank_) v |= 0x80; // VBLN = 1 while the picture is active
    if (blink_) v |= 0x40;
    if (tape_.readData()) v |= 0x20;
    if (motorRemote_) v |= 0x10;
    if (pc2_) v |= 0x04;
    if (pc0_) v |= 0x01;
    return v;
}

// ---------------------------------------------------------------------------
// 8253 CTC
// ---------------------------------------------------------------------------
uint8_t Machine::ctcRead(unsigned reg) {
    if (reg >= 3) return lastBusRead;
    return pit_.read(reg);
}

void Machine::ctcWrite(unsigned reg, uint8_t value) {
    pit_.write(reg & 3u, value); // port 3 is the 8253 control word
    updateIrqState();
}

void Machine::setGate700(uint8_t value) {
    gate700_ = value & 1u;
    if (mz700Mode()) {
        pit_.gate(0, gate700_ != 0);
        updateIrqState();
    }
}

// ---------------------------------------------------------------------------
// Z80 PIO (ports FCh..FFh: A ctrl, B ctrl, A data, B data)
// ---------------------------------------------------------------------------
uint8_t Machine::pioInputA() const {
    uint8_t v = 0x03; // floating printer BUSY/STA inputs pulled high
    if (!pit_.output(0)) v |= 0x10; // PA4 = inverted CTC0 OUT0
    if (vblank_) v |= 0x20;         // PA5 = VBLN
    return v;
}

uint8_t Machine::pioInput(uint8_t pins) const {
    (void)pins;
    return 0xff; // port B inputs are wired to the printer connector (idle high)
}

uint8_t Machine::pioData(unsigned id) const {
    const PioPort& p = pio_[id];
    const uint8_t pins = id == 0 ? pioInputA() : pioInput(1);
    return uint8_t((pins & p.ioMask) | (p.out & uint8_t(~p.ioMask)));
}

uint8_t MZ_HOT(mz800_pioread) Machine::pioRead(unsigned reg) {
    if ((reg & 2u) == 0) return 0xff; // control ports are write-only
    return pioData(reg & 1u);
}

void Machine::pioWrite(unsigned reg, uint8_t value) {
    const unsigned id = reg & 1u;
    PioPort& p = pio_[id];
    if (reg & 2u) {
        p.out = value;
        pioUpdateInterrupts(false);
        return;
    }
    if (p.expect == 1) { // I/O select mask for mode 3
        p.ioMask = value;
        p.mode = 3;
        p.expect = 0;
        pioUpdateInterrupts(false);
        return;
    }
    if (p.expect == 2) { // interrupt mask word
        p.intMask = value;
        p.expect = 0;
        pioUpdateInterrupts(false);
        return;
    }
    if ((value & 1u) == 0) {
        p.vector = value & 0xfeu;
        return;
    }
    const unsigned cmd = value & 0x0fu;
    if (cmd == 0x0f) { // mode control word
        p.mode = (value >> 6) & 3u;
        p.pending = false;
        p.expect = (p.mode == 3) ? 1 : 0;
        p.ioMask = p.mode == 3 ? 0 : (p.mode == 0 ? 0 : 0xff);
        pioUpdateInterrupts(false);
    } else if (cmd == 0x07) { // interrupt control word
        p.intCtrl = value;
        p.intEnabled = (value & 0x80) != 0;
        p.pending = false;
        p.expect = (value & 0x10) ? 2 : 0;
        pioUpdateInterrupts(false);
    } else if (cmd == 0x03) { // interrupt disable word (bit 7 = enable)
        p.intEnabled = (value & 0x80) != 0;
        p.pending = false;
        pioUpdateInterrupts(false);
    }
}

void Machine::pioEvaluate(PioPort& p, uint8_t pins, bool arm) {
    if (p.mode != 3) {
        p.lastCond = false;
        return;
    }
    const uint8_t data = uint8_t((pins & p.ioMask) |
                                 (p.out & uint8_t(~p.ioMask)));
    uint8_t act = (p.intCtrl & 0x20) ? data : uint8_t(~data);
    act &= uint8_t(~p.intMask);
    const bool cond = (p.intCtrl & 0x40)
        ? ((act & uint8_t(~p.intMask)) == uint8_t(~p.intMask))
        : (act != 0);
    if (arm && p.intEnabled && cond && !p.lastCond) p.pending = true;
    p.lastCond = cond;
}

void MZ_HOT(mz800_pioint) Machine::pioUpdateInterrupts(bool arm) {
    const uint8_t pinsA = pioInputA();
    pioEvaluate(pio_[0], pinsA, arm);
    pioEvaluate(pio_[1], 0xff, arm);
}

int Machine::interruptVectorByte() {
    for (unsigned id = 0; id < 2; ++id) {
        PioPort& p = pio_[id];
        if (p.pending) {
            p.pending = false;
            return p.vector & 0xfeu;
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// GDG
// ---------------------------------------------------------------------------
void Machine::paletteAfterMz700() {
    // Approximation of the hardware palette latch left by the MZ-700 mode:
    // odd entries (foreground) and even entries (background) take the
    // attribute colours of the cell displayed near the current raster row.
    const unsigned y = line_ < Height ? line_ : (Height - 1);
    const unsigned off = ((y >> 3) * 40u + 39u) & 0x3ffu;
    const uint8_t attr = vram_[0][0x1800u + off];
    const uint8_t fg = igrbFromMzColor(attr >> 4);
    const uint8_t bg = igrbFromMzColor(attr);
    pal_[1] = fg;
    pal_[3] = fg;
    pal_[0] = bg;
    pal_[2] = bg;
}

void Machine::setDmd(uint8_t value) {
    value &= 0x0f;
    if (value == dmd_) return;
    const bool old700 = mz700Mode();
    dmd_ = value;
    const bool new700 = mz700Mode();
    if (old700 && !new700) paletteAfterMz700();
    if (old700 != new700) {
        pit_.gate(0, new700 ? (gate700_ != 0) : true);
        updateIrqState();
    }
    updateVramAccess();
    mapChange();
    invalidateVideo();
}

bool Machine::hblnActive() const {
    const uint32_t col = phase_ - line_ * LineUnits;
    return col >= 150u && col < 790u;
}

uint8_t MZ_HOT(mz800_status) Machine::gdgStatusPort() const {
    const uint32_t col = phase_ - line_ * LineUnits;
    uint8_t v = 0;
    if (col >= 150u && col < 790u) v |= 0x80; // HBLN active on canvas
    if (vblank_) v |= 0x40;                   // VBLN = 1 while picture active
    if (col < 926u) v |= 0x20;                // status HSYNC
    if (line_ >= 288u) v |= 0x10;             // VSYNC (approximation)
    if (cksw_) v |= 0x04;
    v |= 0x02;                                // rear switch: MZ-800 mode
    if (tempo_) v |= 0x01;
    return v;
}

uint8_t Machine::gdgStatusMem() const {
    uint8_t v = 0;
    if (hblnActive()) v |= 0x80;
    if (tempo_) v |= 0x01;
    return v;
}

void MZ_HOT(mz800_gdgwrite) Machine::gdgWrite(uint16_t port, uint8_t value) {
    const unsigned low = port & 0xffu;
    if (low == 0xcc) {
        wfPlane_ = value & 0x0fu;
        wfRfBank_ = (value >> 4) & 1u;
        wfMode_ = (value & 0x80) ? uint8_t((value >> 5) & 0x06)
                                 : uint8_t((value >> 5) & 0x07);
        updateVramAccess();
        return;
    }
    if (low == 0xcd) {
        rfPlane_ = value & 0x0fu;
        wfRfBank_ = (value >> 4) & 1u;
        rfSearch_ = (value >> 7) & 1u;
        updateVramAccess();
        return;
    }
    if (low == 0xce) {
        setDmd(value);
        return;
    }
    if (low == 0xcf) {
        writeScrollReg((port >> 8) & 0xffu, value);
        return;
    }
    if (low == 0xf0 || low == 0xf1) {
        const uint8_t grp = palgrp_;
        const uint8_t pal[4] = {pal_[0], pal_[1], pal_[2], pal_[3]};
        if (value & 0x40) {
            palgrp_ = value & 0x03u;
        } else {
            const uint8_t pv = value & 0x0fu;
            const unsigned idx = (value >> 4) & 0x03u;
            const bool undoc0 = (dmd_ & 0x07u) == 0;
            switch (idx) {
            case 0:
                if (undoc0) pal_[1] = pv;
                pal_[0] = pv;
                break;
            case 1:
                pal_[1] = pv;
                break;
            case 2:
                pal_[2] = pv;
                break;
            case 3:
                if (undoc0) pal_[2] = pv;
                pal_[3] = pv;
                break;
            }
        }
        if (grp != palgrp_ || pal[0] != pal_[0] || pal[1] != pal_[1] ||
            pal[2] != pal_[2] || pal[3] != pal_[3])
            invalidateVideo();
    }
}

// ---------------------------------------------------------------------------
// I/O ports
// ---------------------------------------------------------------------------
uint8_t MZ_HOT(mz800_in) Machine::in(uint16_t port) {
    const unsigned p = port & 0xffu;
    uint8_t v;
    switch (p) {
    case 0xce:
        v = gdgStatusPort();
        break;
    case 0xd0: case 0xd1: case 0xd2: case 0xd3:
        v = mz700Mode() ? ghostByte : ppiRead(p & 3u);
        break;
    case 0xd4: case 0xd5: case 0xd6:
        v = mz700Mode() ? ghostByte : ctcRead(p & 3u);
        break;
    case 0xe0:
    case 0xe1:
        // IN E0 maps CG-ROM + VRAM/CG-RAM, IN E1 unmaps them; returns the
        // bus ghost latch.
        rom1000_ = true;
        vramOn_ = true;
        if (p == 0xe1) {
            rom1000_ = false;
            vramOn_ = false;
        }
        mapChange();
        v = ghostByte;
        break;
    case 0xf0: case 0xf1:
        v = uint8_t(0x3f | (ghostByte & 0xc0u));
        break;
    case 0xfc: case 0xfd: case 0xfe: case 0xff:
        v = pioRead(p & 3u);
        break;
    default:
        v = ghostByte;
        break;
    }
    ghostByte = v;
    return v;
}

void MZ_HOT(mz800_out) Machine::out(uint16_t port, uint8_t value) {
    ghostByte = value;
    const unsigned p = port & 0xffu;
    switch (p) {
    case 0xcc:
    case 0xcd:
    case 0xce:
    case 0xcf:
    case 0xf0:
    case 0xf1:
        gdgWrite(port, value);
        break;
    case 0xd0: case 0xd1: case 0xd2: case 0xd3:
        if (!mz700Mode()) ppiWrite(p & 3u, value);
        break;
    case 0xd4: case 0xd5: case 0xd6: case 0xd7:
        if (!mz700Mode()) ctcWrite(p & 3u, value);
        break;
    case 0xe0:
        rom0000_ = false;
        rom1000_ = false;
        mapChange();
        break;
    case 0xe1:
        romE000_ = false;
        mapChange();
        break;
    case 0xe2:
        rom0000_ = true;
        mapChange();
        break;
    case 0xe3:
        romE000_ = true;
        mapChange();
        break;
    case 0xe4:
        rom0000_ = true;
        rom1000_ = true;
        vramOn_ = true;
        romE000_ = true;
        if (mz700Mode()) {
            rom1000_ = false;
            vramOn_ = false;
        }
        prohibited_ = false;
        mapChange();
        break;
    case 0xe5:
        prohibited_ = true;
        mapChange();
        break;
    case 0xe6:
        prohibited_ = false;
        mapChange();
        break;
    case 0xf2:
        psg_.write(value);
        break;
    case 0xfc: case 0xfd: case 0xfe: case 0xff:
        pioWrite(p & 3u, value);
        break;
    default:
        break;
    }
}

bool MZ_HOT(mz800_irq) Machine::irqActive() const {
    return (pit_.output(2) && pc2_) || pio_[0].pending || pio_[1].pending;
}

void Machine::updateIrqState() {
    pioUpdateInterrupts(true);
}

// ---------------------------------------------------------------------------
// Audio mixing
// ---------------------------------------------------------------------------
void MZ_HOT(mz800_emit) Machine::audioEmit() {
    int32_t mix = psg_.sample();
    if (pc0_) mix += pit_.output(0) ? 6000 : -6000;
    audioDc_ += (mix - audioDc_) / 128;
    int32_t out = mix - audioDc_;
    if (out > 32767) out = 32767;
    else if (out < -32768) out = -32768;
    if (audioSink_) audioSink_(int16_t(out));
}

// CTC0 and the PSG, stopping at every 48 kHz sample so that an edge is heard in
// its own place and not at the end of the batch.
void MZ_HOT(mz800_sound) Machine::soundAdvance(unsigned ticks) {
    // 3,546,894 Hz * 8000 / 6 = 48,000: one sample period is 591,149 units of
    // 1/8000 T-state.
    constexpr uint32_t Period = 3546894u / 6u;
    while (ticks) {
        unsigned n = ticks;
        if (audioSink_) {
            const unsigned due = (Period - audioPhase_ + 7999u) / 8000u;
            if (due < n) n = due;
        }
        ticks -= n;

        // CTC0 clock = GDG/16 = CPU*5/16.
        ctc0Phase_ += n * 5u;
        unsigned clocks = ctc0Phase_ / 16u;
        ctc0Phase_ %= 16u;
        while (clocks) {
            const unsigned quiet = pit_.quiet(0);
            if (quiet >= clocks) {
                pit_.skip(0, clocks);
                break;
            }
            if (quiet) pit_.skip(0, quiet);
            clocks -= quiet + 1;
            const bool before = pit_.output(0);
            pit_.clock(0);
            if (pit_.output(0) != before) pioUpdateInterrupts(true);
        }

        // PSG internal step runs every 16 CPU T-states.
        psgPhase_ += n;
        if (psgPhase_ >= 16u) {
            psg_.run(psgPhase_ / 16u);
            psgPhase_ %= 16u;
        }

        if (audioSink_) {
            audioPhase_ += n * 8000u;
            if (audioPhase_ >= Period) {
                audioPhase_ -= Period;
                audioEmit();
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Timing
// ---------------------------------------------------------------------------
void MZ_HOT(mz800_advance) Machine::advance(unsigned ticks) {
    if (!ticks) return;

    // Cursor blink oscillator (PA7 low holds it in reset).
    if ((ppiPa_ & 0x80u) == 0) {
        blink_ = false;
        blinkCounter_ = 0;
    } else {
        const uint32_t half = CpuHz / 1000u * BlinkHalfMs;
        blinkCounter_ += ticks;
        while (blinkCounter_ >= half) {
            blinkCounter_ -= half;
            blink_ = !blink_;
        }
    }

    tape_.advance(ticks);

    soundAdvance(ticks);

    // Raster: 312 lines, 227.2 T-states per line (identical to MZ-700).
    phase_ += ticks * 5u;
    while (phase_ >= (line_ + 1u) * LineUnits) {
        if (++line_ >= FrameLines) {
            line_ = 0;
            phase_ -= FrameLines * LineUnits;
            frameFlag_ = true;
        }
        pit_.lineClock(); // HSYNC clocks CTC1 once per line
        if (++tempoLines_ >= TempoRows) {
            tempoLines_ = 0;
            tempo_ = !tempo_;
        }
        const bool active = line_ < Height;
        if (active != vblank_) {
            vblank_ = active;
            updateIrqState();
        }
    }
}

// ---------------------------------------------------------------------------
// Video
// ---------------------------------------------------------------------------
void MZ_HOT(mz800_render) Machine::renderPackedLine(unsigned y, uint8_t* dst) const {
    if (!dst) return;
    if (y >= Height) {
        std::memset(dst, 0, Stride);
        return;
    }

    const unsigned mode = displayMode();
    if (mz700Mode()) {
        const unsigned charRow = y >> 3;
        const unsigned lineIn = y & 7u;
        if ((dmd_ & 0x0c) == 0x0c) {
            // DMD 0Ch..0Fh: undocumented variant with attribute-shared
            // second half cells (model of the GDG netlist).
            const unsigned textOff = (charRow * 40u) & 0x3ffu;
            uint8_t fourth[40];
            for (unsigned k = 0; k < 40; ++k) {
                const unsigned off = (textOff + k) & 0x3ffu;
                const unsigned ch = vram_[0][0x1000u + off];
                const unsigned at = vram_[0][0x1800u + off];
                const unsigned set = (at >> 7) * 0x800u;
                const unsigned lo = (ch * 8u + lineIn) & 0xffu;
                const unsigned pt = vram_[0][set + ch * 8u + lineIn];
                fourth[k] = vram_[0][set + ((pt >> 5) << 8) + lo];
            }
            for (unsigned k = 0; k < 40; ++k) {
                const unsigned off = (textOff + k) & 0x3ffu;
                const unsigned ch = vram_[0][0x1000u + off];
                const unsigned at = vram_[0][0x1800u + off];
                const unsigned set = (at >> 7) * 0x800u;
                const unsigned pt = vram_[0][set + ch * 8u + lineIn];
                const uint8_t fg1 = igrbFromMzColor(at >> 4);
                const uint8_t bg1 = igrbFromMzColor(at);
                const uint8_t fg2 = igrbFromMzColor(fourth[k] >> 4);
                const uint8_t bg2 = igrbFromMzColor(fourth[k]);
                const unsigned x = k < 39 ? vram_[0][0x1800u + ((textOff + k + 1) & 0x3ffu)]
                                          : fourth[39];
                for (unsigned j = 0; j < 8; j += 2) {
                    const uint8_t a0 = ((pt >> j) & 1u) ? fg1 : bg1;
                    const uint8_t a1 = ((pt >> (j + 1)) & 1u) ? fg1 : bg1;
                    *dst++ = uint8_t(a0 | (a1 << 4));
                }
                for (unsigned j = 0; j < 8; j += 2) {
                    const uint8_t b0 = ((x >> j) & 1u) ? fg2 : bg2;
                    const uint8_t b1 = ((x >> (j + 1)) & 1u) ? fg2 : bg2;
                    *dst++ = uint8_t(b0 | (b1 << 4));
                }
            }
            return;
        }
        // DMD 08h..0Bh: MZ-700 text 40x25, characters/attributes in plane I,
        // CGRAM at 0000..0FFF.  Glyph bit 0 is the leftmost dot.
        for (unsigned cell = 0; cell < 40; ++cell) {
            const unsigned off = (charRow * 40u + cell) & 0x3ffu;
            const uint8_t ch = vram_[0][0x1000u + off];
            const uint8_t attr = vram_[0][0x1800u + off];
            const unsigned set = (attr & 0x80u) ? 0x800u : 0u;
            const uint8_t glyph = vram_[0][set + (unsigned(ch) << 3) + lineIn];
            const uint32_t fg = igrbFromMzColor(attr >> 4) * 0x11111111u;
            const uint32_t bg = igrbFromMzColor(attr) * 0x11111111u;
            put32(dst, bg ^ (byteMask(glyph & 15u) & (fg ^ bg)));
            put32(dst + 4, bg ^ (byteMask(glyph >> 4) & (fg ^ bg)));
            dst += 8;
        }
        return;
    }

    // MZ-800 native graphics modes 0..7.
    // Every dot's plane bits make a 4-bit code; colours[] is its colour.
    uint8_t colours[16];
    for (unsigned code = 0; code < 16; ++code) {
        unsigned c = code;
        if (mode == 7) { // undocumented variant of 6
            c = (c & 1u) * 3u;
        } else if (mode == 3) { // undocumented variant of 16 colours
            const unsigned g = c >> 2;
            if (palgrp_ == g) c = g | (g << 2);
        }
        colours[code] = (mode & 6u) == 2u && palgrp_ != (c >> 2)
            ? uint8_t(c) : pal_[c & 3u];
    }
    const uint16_t rowBase = uint16_t(y * 40u);

    if ((mode & 0x04u) == 0) {
        // 320x200 modes 0..3: each dot doubled horizontally.
        for (auto& c : colours) c = uint8_t(c * 0x11u);
        for (unsigned cell = 0; cell < 40; ++cell) {
            uint16_t a = uint16_t(rowBase + cell);
            if (scrollEnabled_) a = scrollShift(a);
            uint32_t codes;
            if (mode == 1) {
                codes = spread(vram_[2][a]) | (spread(vram_[3][a]) << 1);
            } else {
                codes = spread(vram_[0][a]) | (spread(vram_[1][a]) << 1);
                if (mode) codes |= (spread(vram_[2][a]) << 2) |
                                   (spread(vram_[3][a]) << 3);
            }
            for (unsigned i = 0; i < 8; ++i, codes >>= 4)
                *dst++ = colours[codes & 15u];
        }
        return;
    }

    // 640x200 modes 4..7: even bytes (planes I/III) give the first eight
    // dots of the 16-dot cell, odd bytes (planes II/IV) the next eight.
    const unsigned first = (mode & 1u) ? 2u : 0u;
    for (unsigned cell = 0; cell < 40; ++cell) {
        uint16_t a = uint16_t(rowBase + cell);
        if (scrollEnabled_) a = scrollShift(a);
        for (unsigned half = 0; half < 2; ++half) {
            uint32_t codes = spread(vram_[first + half][a]);
            if (mode == 6) codes |= spread(vram_[2 + half][a]) << 1;
            for (unsigned i = 0; i < 4; ++i, codes >>= 8)
                *dst++ = uint8_t(colours[codes & 15u] |
                                 (colours[(codes >> 4) & 15u] << 4));
        }
    }
}

void Machine::renderLine(unsigned y, uint8_t* dst) const {
    if (!dst) return;
    uint8_t packed[Stride];
    renderPackedLine(y, packed);
    for (unsigned i = 0; i < Stride; ++i) {
        dst[2 * i] = uint8_t(packed[i] & 15u);
        dst[2 * i + 1] = uint8_t((packed[i] >> 4) & 15u);
    }
}

} // namespace mz800
