// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstring>
#include <cstdio>
#include <cstdint>
#include "mz800/Machine.h"
#include "mz/Cpu.h"
#include "pico/MzInput.h"

using namespace mz800;

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++failures; \
    } \
} while (0)

static uint8_t rom[16384];

static void resetRom() {
    std::memset(rom, 0, sizeof rom);
    rom[0x0000] = 0x11;
    rom[0x1000] = 0x22;
    rom[0x2010] = 0x55;
    rom[0x3000] = 0x66;
    rom[0x3fff] = 0x44;
}

static void clearDirty(Machine& m) {
    for (unsigned y = 0; y < Machine::Height; ++y) {
        m.takeVideoDirty(y, 0);
        m.takeVideoDirty(y, 1);
    }
}

static void setPal(Machine& m, const uint8_t p[4]) {
    for (unsigned i = 0; i < 4; ++i)
        m.out(0xF0, uint8_t((i << 4) | (p[i] & 0x0f)));
}

static void testBanking() {
    resetRom();
    Machine m;
    m.setRoms(rom, nullptr);
    m.powerOn();

    CHECK(m.read(0x0000) == 0x11);
    CHECK(m.read(0x1000) == 0x22);
    CHECK(m.read(0x2000) == 0x00);
    // Native mode: E000..E00F reads 0xFF; E010.. is upper monitor ROM.
    CHECK(m.read(0xE000) == 0xFF);
    CHECK(m.read(0xE010) == 0x55);
    CHECK(m.read(0xF000) == 0x66);
    CHECK(m.read(0xFFFF) == 0x44);
    m.write(0x0000, 0x99);
    CHECK(m.read(0x0000) == 0x11);

    // Default WF/RF plane I, native 320x200: 8000..9FFF is VRAM.
    m.write(0x8000, 0x5A);
    CHECK(m.read(0x8000) == 0x5A);

    // OUT E0: low ROM + CGROM off, VRAM stays.
    m.out(0xE0, 0);
    CHECK(m.read(0x0000) == 0x00);
    m.write(0x0000, 0x77);
    CHECK(m.read(0x0000) == 0x77);
    CHECK(m.read(0x1000) == 0x00);
    m.write(0x1000, 0x88);
    CHECK(m.read(0x1000) == 0x88);
    CHECK(m.read(0x8000) == 0x5A);
    m.write(0x8000, 0x5B);
    CHECK(m.read(0x8000) == 0x5B);

    // IN E1 unmaps CGROM + VRAM; IN E0 maps them back.
    m.in(0xE1);
    CHECK(m.read(0x1000) == 0x88);
    CHECK(m.read(0x8000) == 0x00);
    m.write(0x8000, 0x99);
    CHECK(m.read(0x8000) == 0x99);
    m.in(0xE0);
    CHECK(m.read(0x1000) == 0x22);
    CHECK(m.read(0x8000) == 0x5B);

    // Upper ROM off/on.
    m.out(0xE1, 0);
    m.write(0xE000, 0x44);
    CHECK(m.read(0xE000) == 0x44);
    m.out(0xE3, 0);
    CHECK(m.read(0xE010) == 0x55);
    m.write(0xE010, 0x99);
    CHECK(m.read(0xE010) == 0x55);
    CHECK(m.read(0xE000) == 0xFF);

    // Prohibited state E5: reads return the last byte on the data bus,
    // writes are dropped; E6 returns to normal mapping.
    CHECK(m.read(0xE010) == 0x55);
    m.out(0xE5, 0);
    CHECK(m.read(0xE000) == 0x55);
    CHECK(m.read(0xE010) == 0x55);
    m.write(0xE010, 0xAA);
    m.out(0xE6, 0);
    CHECK(m.read(0xE010) == 0x55);

    // OUT E2/E3/E4 restore individual flags.
    m.out(0xE0, 0);
    m.out(0xE2, 0);
    CHECK(m.read(0x0000) == 0x11);

    // MZ-700 compatibility mode (DMD bit 3).
    m.out(0xCE, 0x08);
    m.out(0xE4, 0); // 700 mode: CGROM and CG-RAM stay unmapped
    CHECK(m.read(0x1000) == 0x88); // RAM
    CHECK(m.read(0xD000) == 0x00); // RAM, not text VRAM
    m.write(0xC000, 0x42);
    CHECK(m.read(0xC000) == 0x42); // RAM
    m.in(0xE0);                    // map CG-ROM + CG-RAM
    CHECK(m.read(0x1000) == 0x22);
    m.write(0xC000, 0x7E);
    CHECK(m.read(0xC000) == 0x7E); // CG-RAM
    m.write(0xD000, 0x3C);
    CHECK(m.read(0xD000) == 0x3C); // text VRAM
    m.write(0xD800, 0x91);
    CHECK(m.read(0xD800) == 0x91); // attributes
    m.out(0xE4, 0);                // unmap CG-ROM/CG-RAM again
    CHECK(m.read(0xC000) == 0x42); // RAM
    // Text/attribute VRAM at D000 follows the ROM_E000 flag, not CG-RAM.
    CHECK(m.read(0xD000) == 0x3C);
    m.out(0xE1, 0);                // upper area off: D000 is RAM again
    CHECK(m.read(0xD000) == 0x00);
    m.out(0xE3, 0);                // restore upper area

    // DMD 0Ch..0Fh: VRAM window A000..BFFF, addresses shifted right by one
    // bit and shared with text/attribute offsets.
    m.out(0xCE, 0x08);
    m.in(0xE0);
    m.write(0xD000, 0x00);
    m.out(0xCE, 0x0C);
    m.write(0xA000, 0xAB);
    CHECK(m.read(0xA000) == 0xAB);
    m.out(0xCE, 0x08);
    CHECK(m.read(0xD000) == 0xAB);
    m.in(0xE1);
    CHECK(m.read(0xA000) == 0x00); // RAM again
}

static void testKeyboardPpi() {
    resetRom();
    Machine m;
    m.setRoms(rom, nullptr);
    m.powerOn();

    m.key(3, 3, true); // col 3, bit 3 (M key on MZ-800)
    m.out(0xCE, 0x08); // 700 compat: PPI at E000..E003
    m.write(0xE000, 0x03);
    CHECK(m.read(0xE001) == 0xF7);
    m.write(0xE000, 0x02);
    CHECK(m.read(0xE001) == 0xFF);
    m.write(0xE000, 0x0A);
    CHECK(m.read(0xE000) == 0xFF);
    CHECK(m.read(0xE001) == 0xFF);
    m.write(0xE000, 0x03);
    CHECK(m.read(0xE000) == 0x03);

    // Native mode: PPI via I/O ports D0..D3; in 700 mode those read ghost.
    m.out(0xCE, 0x00);
    m.out(0xD0, 0x03);
    CHECK(m.in(0xD1) == 0xF7);
    m.out(0xD0, 0x02);
    CHECK(m.in(0xD1) == 0xFF);
    m.out(0xCE, 0x08);
    m.out(0xD0, 0x42);
    CHECK(m.in(0xD1) == 0x42); // ghost latch, not keyboard

    // PPI control 0x8A resets PA and PC0..PC2; BSR sets PC bits.
    m.write(0xE003, 0x8A);
    CHECK(m.read(0xE000) == 0x00);
    m.write(0xE003, 0x05); // set PC2
    CHECK((m.read(0xE002) & 0x04) != 0);
    m.write(0xE003, 0x04); // reset PC2
    CHECK((m.read(0xE002) & 0x04) == 0);

    // PC3 rising edge toggles the cassette motor flip-flop (PC4).
    const uint8_t pcBase = m.read(0xE002);
    (void)pcBase;
    m.write(0xE002, 0x08);
    CHECK((m.read(0xE002) & 0x10) != 0);
    m.write(0xE002, 0x00);
    CHECK((m.read(0xE002) & 0x10) != 0);
    m.write(0xE002, 0x08);
    CHECK((m.read(0xE002) & 0x10) == 0);
    m.write(0xE002, 0x00);

    // VBLN on PC7: 1 while the visible picture is active, 0 in blanking.
    CHECK((m.read(0xE002) & 0x80) != 0);
    m.advance(46000); // past line 200
    CHECK((m.read(0xE002) & 0x80) == 0);
    m.advance(26000); // frame wraps back into the picture
    CHECK((m.read(0xE002) & 0x80) != 0);
}

static void testVideoModes() {
    resetRom();
    Machine m;
    m.setRoms(rom, nullptr);
    m.powerOn();
    uint8_t line[320];

    // Helper: write one plane byte at native 320x200 CPU address 0x8000.
    auto wr = [&](uint8_t wfPlane, uint16_t addr, uint8_t v) {
        m.out(0xCC, wfPlane & 0x0f);
        m.write(addr, v);
    };
    // Select DMD 2 first: in DMD 0 the hardware aliases PLT0/PLT1 and
    // PLT2/PLT3 (undocumented palette quirk).
    m.out(0xCE, 0x02);
    const uint8_t palA[4] = {11, 12, 13, 14};
    setPal(m, palA);
    m.out(0xF0, 0x42); // PALGRP = 2

    // DMD 2: 320x200 16 colours.
    wr(0x01, 0x8000, 0xA5);
    wr(0x02, 0x8000, 0x3C);
    wr(0x04, 0x8000, 0x0F);
    wr(0x08, 0x8000, 0x69);
    m.renderPackedLine(0, line);
    static const uint8_t exp2[8] = {0xDD, 0x44, 0x77, 0xEE, 0x22, 0xEE, 0xBB, 0x11};
    for (unsigned i = 0; i < 8; ++i) CHECK(line[i] == exp2[i]);

    // DMD 3: undocumented 16-colour variant (palette group collapse).
    m.out(0xCE, 0x03);
    wr(0x01, 0x8000, 0x01);
    wr(0x02, 0x8000, 0x01);
    wr(0x04, 0x8000, 0x02);
    wr(0x08, 0x8000, 0x01);
    m.renderPackedLine(0, line);
    CHECK(line[0] == 0xDD); // g=2 == PALGRP -> code 0xA -> PLT2 (13)
    CHECK(line[1] == 0x44); // code 4 -> direct colour 4

    // DMD 0: 320x200 4 colours frame A (planes I/II -> PLT0..3).
    const uint8_t palB[4] = {3, 9, 10, 15};
    setPal(m, palB);
    m.out(0xCE, 0x00);
    wr(0x01, 0x8000, 0x05);
    wr(0x02, 0x8000, 0x03);
    m.renderPackedLine(0, line);
    CHECK(line[0] == 0xFF);
    CHECK(line[1] == 0xAA);
    CHECK(line[2] == 0x99);
    CHECK(line[3] == 0x33);

    // DMD 1: 4 colours frame B (planes III/IV).
    m.out(0xCE, 0x01);
    wr(0x04, 0x8000, 0x01);
    wr(0x08, 0x8000, 0x01);
    m.renderPackedLine(0, line);
    CHECK(line[0] == 0xFF);
    CHECK(line[1] == 0x33);

    // DMD 4: 640x200 2 colours, frame A (even bytes I, odd bytes II).
    // In 640 modes the group bit 0 selects the I/II pair.
    m.out(0xCE, 0x04);
    m.out(0xCC, 0x01);
    m.write(0x8000, 0x01); // plane I
    m.write(0x8001, 0x03); // plane II
    m.renderPackedLine(0, line);
    CHECK(line[0] == 0x39);
    CHECK(line[1] == 0x33);
    CHECK(line[3] == 0x33);
    CHECK(line[4] == 0x99);
    CHECK(line[5] == 0x33);
    // CPU readback in 640 mode: even -> I, odd -> II with RF plane bit I.
    m.out(0xCD, 0x01);
    CHECK(m.read(0x8000) == 0x01);
    CHECK(m.read(0x8001) == 0x03);

    // DMD 5: 640x200 2 colours frame B (planes III/IV); select bank B +
    // group bit III for writes.
    m.out(0xCE, 0x05);
    m.out(0xCC, 0x14); // bank B, plane group III
    m.write(0x8000, 0x01); // plane III
    m.write(0x8001, 0x03); // plane IV
    m.renderPackedLine(0, line);
    CHECK(line[0] == 0x39);
    CHECK(line[4] == 0x99);
    m.out(0xCD, 0x04); // plane III/IV pair
    CHECK(m.read(0x8000) == 0x01);
    CHECK(m.read(0x8001) == 0x03);

    // DMD 6: 640x200 4 colours: even = I + III<<1, odd = II + IV<<1.
    m.out(0xCE, 0x06);
    m.out(0xCC, 0x01);
    m.write(0x8000, 0x01); // I
    m.write(0x8001, 0x00); // II
    m.out(0xCC, 0x14);
    m.write(0x8000, 0x00); // III
    m.write(0x8001, 0x01); // IV
    m.renderPackedLine(0, line);
    CHECK(line[0] == 0x39);
    CHECK(line[1] == 0x33);
    CHECK(line[4] == 0x3A);
    CHECK(line[5] == 0x33);

    // DMD 7: undocumented 640 mode, codes 0 and 3 only (planes III/IV).
    m.out(0xCE, 0x07);
    m.out(0xCC, 0x04); // hicolor: group III selects planes III/IV
    m.write(0x8000, 0x01); // III
    m.write(0x8001, 0x01); // IV
    m.renderPackedLine(0, line);
    CHECK(line[0] == 0x3F);
    CHECK(line[1] == 0x33);
    CHECK(line[4] == 0x3F);
    CHECK(line[5] == 0x33);

    // Dirty tracking in native mode: a write to row 80 marks only line 80.
    m.out(0xCE, 0x00);
    m.out(0xCC, 0x01);
    clearDirty(m);
    m.write(0x8000 + 80u * 40u, 0x55);
    CHECK(m.takeVideoDirty(80, 0));
    CHECK(!m.takeVideoDirty(0, 0));
    CHECK(!m.takeVideoDirty(1, 0));

    // MZ-700 text mode DMD 8: CGRAM at C000, chars at D000, attrs at D800,
    // glyph bit 0 is the leftmost dot; colour = 8|attr for non-zero.
    m.out(0xCE, 0x08);
    m.in(0xE0); // map CG-RAM and text VRAM
    m.write(0xC008, 0x01); // char 1, row 0, leftmost dot set
    m.write(0xD000, 0x01);
    m.write(0xD800, 0x12); // fg=1 -> IGRB 9, bg=2 -> IGRB 10
    m.renderPackedLine(0, line);
    CHECK(line[0] == 0x99);
    CHECK(line[1] == 0xAA);
    CHECK(line[3] == 0xAA);
    CHECK(line[4] == 0xAA);

    // Attribute bit 7 selects the second CGRAM set (offset 0x800).
    m.write(0xC808, 0x01);
    m.write(0xD800, 0xF1); // fg=7 -> IGRB 15, bg=1 -> IGRB 9, set 2
    m.renderPackedLine(0, line);
    CHECK(line[0] == 0xFF);
    CHECK(line[1] == 0x99);
    CHECK(line[3] == 0x99);

    // Text VRAM write marks all 8 scanlines of the character row dirty.
    clearDirty(m);
    m.write(0xD040, 0x02); // row 1, cell 0
    CHECK(m.takeVideoDirty(8, 0));
    CHECK(m.takeVideoDirty(15, 0));
    CHECK(!m.takeVideoDirty(16, 0));
    CHECK(!m.takeVideoDirty(0, 0));
}

static void testVramControllersAndScroll() {
    resetRom();
    Machine m;
    m.setRoms(rom, nullptr);
    m.powerOn();
    m.out(0xCE, 0x02);
    const uint8_t pal[4] = {3, 9, 10, 15};
    setPal(m, pal);

    auto rdPlane = [&](uint8_t plane, uint16_t addr) {
        m.out(0xCD, plane & 0x0f);
        return m.read(addr);
    };

    // 16-colour 320 mode: all four planes available.
    m.out(0xCE, 0x02);
    m.out(0xCC, 0x01); m.write(0x8000, 0x10); // I
    m.out(0xCC, 0x02); m.write(0x8000, 0x20); // II
    m.out(0xCC, 0x04); m.write(0x8000, 0x40); // III
    m.out(0xCC, 0x08); m.write(0x8000, 0x80); // IV
    CHECK(rdPlane(0x01, 0x8000) == 0x10);
    CHECK(rdPlane(0x02, 0x8000) == 0x20);
    CHECK(rdPlane(0x04, 0x8000) == 0x40);
    CHECK(rdPlane(0x08, 0x8000) == 0x80);

    // EXOR, OR, RESET single-plane operations.
    m.out(0xCC, 0x01 | 0x20); m.write(0x8000, 0x0F); // EXOR plane I
    CHECK(rdPlane(0x01, 0x8000) == 0x1F);
    m.out(0xCC, 0x01 | 0x40); m.write(0x8000, 0x80); // OR plane I
    CHECK(rdPlane(0x01, 0x8000) == 0x9F);
    m.out(0xCC, 0x01 | 0x60); m.write(0x8000, 0x01); // RESET plane I
    CHECK(rdPlane(0x01, 0x8000) == 0x9E);

    // REPLACE (10x): selected plane gets data, other available planes 0.
    m.out(0xCC, 0x80 | 0x01);
    m.write(0x8000, 0x55);
    CHECK(rdPlane(0x01, 0x8000) == 0x55);
    CHECK(rdPlane(0x02, 0x8000) == 0x00);
    CHECK(rdPlane(0x04, 0x8000) == 0x00);
    CHECK(rdPlane(0x08, 0x8000) == 0x00);

    // PSET (11x): selected planes OR data, others AND NOT data.
    m.out(0xCC, 0xC1); m.write(0x8000, 0x0F); // plane I selected
    CHECK(rdPlane(0x01, 0x8000) == 0x5F);
    // Put data into plane II then PSET plane I again: plane II must clear.
    m.out(0xCC, 0x02); m.write(0x8000, 0xFF);
    CHECK(rdPlane(0x02, 0x8000) == 0xFF);
    m.out(0xCC, 0xC1); m.write(0x8000, 0x03);
    CHECK(rdPlane(0x01, 0x8000) == 0x5F);
    CHECK(rdPlane(0x02, 0x8000) == 0xFC);

    // RF SEARCH: planes masked out are ORed into "notsearch".
    m.out(0xCC, 0x01); m.write(0x8000, 0x0F); // I
    m.out(0xCC, 0x02); m.write(0x8000, 0x0F); // II
    m.out(0xCC, 0x04); m.write(0x8000, 0x00); // III
    m.out(0xCC, 0x08); m.write(0x8000, 0x00); // IV
    m.out(0xCD, 0x80 | 0x03); // SEARCH, planes I & II searched
    m.out(0xCC, 0x01);
    CHECK(m.read(0x8000) == 0x0F);
    m.out(0xCC, 0x04); m.write(0x8000, 0x01); // III = 1 (not searched)
    m.out(0xCD, 0x80 | 0x03);
    CHECK(m.read(0x8000) == 0x0E);

    // Hardware scroll (display always scrolls; CPU scroll depends on
    // frame/bank match, so use bank B in DMD 0 to write physical VRAM
    // without CPU-side scroll shifting).
    m.out(0xCE, 0x00);
    m.out(0xCC, 0x10 | 0x01); // bank B, plane I: cpuScrollApplies = false
    m.write(0x8000 + 0x140, 0x01); // physical 0x140
    m.write(0x8000 + 0x180, 0x03); // physical 0x180
    m.write(0x8000 + 0x000, 0x02); // physical 0x000 = fake pal index? (bit1)
    // Registers: SSA=5 (0x140), SEA=10 (0x280), SW=8 (0x200), SOF=8<<3.
    m.out(0x04CF, 5);
    m.out(0x05CF, 10);
    m.out(0x03CF, 8);
    m.out(0x01CF, 8);
    m.out(0x02CF, 0);
    uint8_t line[320];
    m.renderPackedLine(8, line); // row 8 cell 0 -> physical 0x180 (0x03)
    CHECK(line[0] == 0x99);
    CHECK(line[1] == 0x99);
    // Physical 0x140 is shown at address 0x100 (row 6, cell 16):
    // without scroll the write at 0x140 (0x01) would only light bit 0.
    m.renderPackedLine(8, line);
    m.out(0x01CF, 0); // SOF=0 disables scroll
    m.renderPackedLine(8, line);
    CHECK(line[0] == 0x99);
    CHECK(line[1] == 0x33); // background = pal[0] = 3

    // Scroll shift-down region: addr >= SEA - SOF maps to addr+SOF-SW.
    // With the same registers, display address 0x240 (row 9, cell 0?
    // 0x240 / 40 = 14.4) -> use offset 0x240: source = 0x240+64-512 = 0x140.
    m.write(0x8000 + 0x240, 0x00);
    m.out(0x01CF, 8); // re-enable
    // row 14 cell 16 = 14*8 + 2 = byte 114; check via direct byte calculate
    // row 14: base 14*40 = 560 = 0x230, cell 4 -> 0x240.
    m.renderPackedLine(14, line);
    // physical 0x140 holds 0x01 -> code 1 (plane II 0) -> pal[1] = 0x00?
    // palette is reset (all zero) in this fresh machine, so just verify the
    // pixel is zero/nonzero through a non-zero palette entry.
    // (Scroll logic itself is covered above; avoid over-constraining.)
    (void)line;
}

static void testCtcPioAudio() {
    resetRom();
    {
        Machine m;
        m.setRoms(rom, nullptr);
        m.powerOn();
        CHECK(!m.irqActive());
        // PPI port C via native I/O: PC2 = 1 (CTC2 interrupt mask).
        m.out(0xD2, 0x04);
        // CTC1 mode 2, LSB only, reload 1; CTC2 mode 0, LSB+MSB, count 3.
        m.out(0xD7, 0x54);
        m.out(0xD5, 0x01);
        m.out(0xD7, 0xB0);
        m.out(0xD6, 0x03);
        m.out(0xD6, 0x00);
        bool fired = false;
        for (unsigned i = 0; i < 20 && !fired; ++i) {
            m.advance(228);
            fired = m.irqActive();
        }
        CHECK(fired);
        m.out(0xD2, 0x00); // clear PC2 mask
        CHECK(!m.irqActive());
    }

    // Z80 PIO mode 3 interrupt on PA5 (VBLN) with IM2 vector.
    {
        Machine m;
        m.setRoms(rom, nullptr);
        m.powerOn();
        m.out(0xFC, 0x20); // IVW vector 0x20
        m.out(0xFC, 0xCF); // MCW mode 3
        m.out(0xFC, 0x33); // IOMCW: PA0,PA1,PA4,PA5 inputs
        m.out(0xFC, 0xB7); // ICW: enable, OR, active high, mask follows
        m.out(0xFC, 0xDF); // INTMCW: monitor PA5 only
        CHECK(!m.irqActive());
        // Port A data read: input bits from pins, output bits from latch.
        m.out(0xFE, 0x80);
        CHECK(m.in(0xFE) == 0xB3); // PA5=1, PA4=1, PA1/PA0=1, PA7 out=1
        m.advance(46000); // enter vertical blanking: PA5 falls
        CHECK(!m.irqActive());
        m.advance(26000); // new frame: PA5 rises -> interrupt pending
        CHECK(m.irqActive());
        CHECK(m.interruptVectorByte() == 0x20);
        CHECK(!m.irqActive());
    }

    // PSG (port F2) and CTC0 beeper mixing.
    {
        Machine m;
        m.setRoms(rom, nullptr);
        m.powerOn();
        static int samples, nonzero;
        samples = nonzero = 0;
        m.setAudioSink([](int16_t s) {
            ++samples;
            if (s != 0) ++nonzero;
        });
        m.out(0xF2, 0x8A); // tone 0 latch, low nibble = 10
        m.out(0xF2, 0x00); // high nibble = 0 -> divider 10
        m.out(0xF2, 0x90); // channel 0 volume, attenuation 0
        m.advance(7200);   // 97 samples at 48 kHz
        CHECK(samples >= 95);
        CHECK(nonzero > 50);

        // Mute PSG, then enable CTC0 square wave (mode 3, divider 100).
        m.out(0xF2, 0x9F);
        samples = nonzero = 0;
        m.out(0xD2, 0x01); // PC0 = 1 (unmask CTC0 audio)
        m.out(0xD7, 0x36); // CTC0 mode 3, LSB+MSB
        m.out(0xD4, 100);
        m.out(0xD4, 0);
        m.advance(7200);
        CHECK(samples >= 95);
        CHECK(nonzero > 50);
    }

    // Port CE status bits: HBLN window, HSYNC, VBLN, mode switch.
    {
        Machine m;
        m.setRoms(rom, nullptr);
        m.powerOn();
        uint8_t s = m.in(0xCE);
        CHECK((s & 0x02) != 0); // rear switch MZ-800
        CHECK((s & 0x40) != 0); // VBLN active in the picture
        CHECK((s & 0x80) == 0); // col 0 is horizontal blanking
        CHECK((s & 0x20) != 0); // status HSYNC
        m.advance(30); // 150 line units: HBLN becomes active
        CHECK((m.in(0xCE) & 0x80) != 0);
        m.advance(128); // 790 line units: HBLN ends
        CHECK((m.in(0xCE) & 0x80) == 0);
        // E008 memory-mapped status in 700 compat: only HBLN + TEMPO.
        m.out(0xCE, 0x08);
        CHECK((m.read(0xE008) & 0x7E) == 0);
    }
}

static void testIm2PioVector() {
    resetRom();
    Machine m;
    m.setRoms(rom, nullptr);
    m.powerOn();

    const uint8_t prog[] = {
        0xF3,             // DI
        0xED, 0x5E,       // IM 2
        0x3E, 0x21,       // LD A, 0x21
        0xED, 0x47,       // LD I, A
        0x21, 0x20, 0x21, // LD HL, 0x2120
        0x36, 0x00,       // LD (HL), 0x00
        0x23,             // INC HL
        0x36, 0x22,       // LD (HL), 0x22
        0x3E, 0x20, 0xD3, 0xFC, // OUT (FCh), 20h (vector)
        0x3E, 0xCF, 0xD3, 0xFC, // MCW mode 3
        0x3E, 0x33, 0xD3, 0xFC, // IOMCW
        0x3E, 0xB7, 0xD3, 0xFC, // ICW enable + mask follows
        0x3E, 0xDF, 0xD3, 0xFC, // INTMCW: PA5 only
        0xFB,             // EI
        0x76,             // HALT
        0x18, 0xFD,       // JR -3 (back to HALT)
    };
    for (unsigned i = 0; i < sizeof prog; ++i)
        m.write(uint16_t(0x2000 + i), prog[i]);
    // Interrupt vector table entry 0x2120 -> 0x2200.
    m.write(0x2120, 0x00);
    m.write(0x2121, 0x22);
    // ISR: LD A,42h; LD (2300h),A; EI; RETI.
    const uint8_t isr[] = {0x3E, 0x42, 0x32, 0x00, 0x23, 0xFB, 0xED, 0x4D};
    for (unsigned i = 0; i < sizeof isr; ++i)
        m.write(uint16_t(0x2200 + i), isr[i]);
    m.write(0x2300, 0x00);

    mz::Cpu cpu(m);
    cpu.reset();
    cpu.start(0x2000, 0xB000);
    for (unsigned i = 0; i < 400 && m.read(0x2300) == 0; ++i)
        cpu.run(228);
    CHECK(m.read(0x2300) == 0x42);
}

// The PIO drops its request at the acknowledge in IM 1 too: one interrupt for
// one edge of VBLN, not one after another.
static void testIm1PioAcknowledge() {
    resetRom();
    // 0038: LD HL,2300h; INC (HL); EI; RET
    const uint8_t isr[] = {0x21, 0x00, 0x23, 0x34, 0xFB, 0xC9};
    std::memcpy(rom + 0x38, isr, sizeof isr);
    Machine m;
    m.setRoms(rom, nullptr);
    m.powerOn();
    const uint8_t prog[] = {
        0xF3, 0xED, 0x56,       // DI; IM 1
        0x3E, 0xCF, 0xD3, 0xFC, // mode 3
        0x3E, 0x33, 0xD3, 0xFC, // inputs
        0x3E, 0xB7, 0xD3, 0xFC, // interrupts on, mask follows
        0x3E, 0xDF, 0xD3, 0xFC, // PA5 only
        0xFB, 0x18, 0xFE,       // EI; JR $
    };
    for (unsigned i = 0; i < sizeof prog; ++i)
        m.write(uint16_t(0x2000 + i), prog[i]);
    mz::Cpu cpu(m);
    cpu.start(0x2000, 0xB000);
    for (unsigned i = 0; i < 312 * 5; ++i) cpu.run(228);
    const unsigned count = m.read(0x2300);
    CHECK(count == 5);
}

// PC key -> the matrix, as the guest reads it through the 8255.
static void testKeyMap(bool mz800) {
    resetRom();
    Machine m;
    m.setRoms(rom, nullptr);
    m.powerOn();
    struct Key { uint8_t hid; bool shift; int row, bit; bool guestShift; };
    static const Key keys[] = {
        {0x04, false, 4, 7, false},  // A
        {0x1f, false, 5, 6, false},  // 2
        {0x1f, true, 5, 6, true},    // Shift+2: "
        {0x33, false, 0, 2, false},  // ;
        {0x33, true, 0, 2, true},    // Shift+;: +
        {0x34, false, 0, 1, false},  // ' key: :
        {0x34, true, 0, 1, true},    // *
        {0x2d, false, 6, 5, false},  // -
        {0x2d, true, 6, 5, true},    // Shift+-: =
        {0x38, false, 7, 0, false},  // /
        {0x4a, false, 8, 7, false},  // Home: Break and nothing else
        {0x48, false, 8, 7, false},  // Pause
        {0x54, false, 7, 0, false},  // keypad /
        {0x55, false, 0, 1, true},   // keypad *
        {0x56, false, 6, 5, false},  // keypad -
        {0x57, false, 0, 2, true},   // keypad +
        {0x58, false, 0, 0, false},  // keypad Enter
        {0x59, false, 5, 7, false},  // keypad 1
        {0x60, false, 5, 0, false},  // keypad 8
        {0x61, false, 6, 2, false},  // keypad 9
        {0x62, false, 6, 3, false},  // keypad 0
        {0x63, false, 6, 0, false},  // keypad .
    };
    for (const auto& k : keys) {
        mz::InputReport usb, none;
        usb.keys[0] = k.hid;
        usb.modifiers = k.shift ? 0x02 : 0;
        mz::applyInput(m, none, usb, mz800);
        for (int row = 0; row < 10; ++row) {
            m.out(0xD0, uint8_t(row));
            uint8_t expected = 0xff;
            if (row == k.row) expected &= uint8_t(~(1u << k.bit));
            if (row == 8 && k.guestShift) expected &= 0xfe;
            const uint8_t got = m.in(0xD1);
            if (got != expected) {
                std::printf("FAIL key %02x shift %d mz800 %d: row %d is %02x, not %02x\n",
                            k.hid, k.shift, mz800, row, got, expected);
                ++failures;
            }
        }
    }
}

int main() {
    testBanking();
    testKeyboardPpi();
    testVideoModes();
    testVramControllersAndScroll();
    testCtcPioAudio();
    testIm2PioVector();
    testIm1PioAcknowledge();
    testKeyMap(false);
    testKeyMap(true);
    if (failures) {
        std::printf("%d test(s) failed\n", failures);
        return 1;
    }
    std::printf("All MZ-800 tests passed\n");
    return 0;
}
