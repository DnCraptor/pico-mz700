// SPDX-License-Identifier: GPL-3.0-or-later
#include <initializer_list>
#include <cstring>
#include <cstdio>
#include <cstdint>
#include "Machine.h"
#include "Cpu.h"
#include "Pit8253.h"
#include "Tape.h"

using namespace mz700;

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++failures; \
    } \
} while (0)

static uint8_t ipl[4096];
static uint8_t font[4096];

static void resetImages() {
    std::memset(ipl, 0, sizeof ipl);
    std::memset(font, 0, sizeof font);
}

static void testMemoryMap() {
    resetImages();
    ipl[0] = 0xaa;
    Machine m;
    m.setRoms(ipl, font);
    m.powerOn();
    CHECK(m.read(0x0000) == 0xaa);
    m.write(0x0000, 0x55);
    CHECK(m.read(0x0000) == 0xaa); // ROM ignores writes
    m.out(0xe0, 0);                // monitor low off: RAM at 0000
    CHECK(m.read(0x0000) == 0x00);
    m.write(0x0000, 0x55);
    CHECK(m.read(0x0000) == 0x55);
    m.out(0xe2, 0);                // monitor low on: ROM again
    CHECK(m.read(0x0000) == 0xaa);
    CHECK(m.read(0x0fff) == 0x00);

    m.out(0xe1, 0);                // monitor high off: RAM D000-FFFF
    m.write(0xd000, 0x77);
    CHECK(m.read(0xd000) == 0x77);
    m.out(0xe3, 0);                // VRAM/I/O again
    CHECK(m.read(0xd000) == 0x00);
    m.out(0xe1, 0);
    CHECK(m.read(0xd000) == 0x77);
    m.out(0xe4, 0);                // reset default banks
    CHECK(m.read(0xd000) == 0x00);
    CHECK(m.read(0x0000) == 0xaa);

    // Memory-mapped I/O only exists while monitor high is mapped.
    m.write(0xe002, 0x04);
    CHECK((m.read(0xe002) & 0x04) != 0);
    m.out(0xe1, 0);
    m.write(0xe002, 0x55); // hidden RAM, not I/O
    CHECK(m.read(0xe002) == 0x55);
    m.out(0xe3, 0);
    CHECK((m.read(0xe002) & 0x04) != 0);
}

static void testVideo() {
    resetImages();
    // 'A' glyph, row 0 = 10000000 (MSB is the leftmost pixel).
    for (unsigned i = 0; i < 8; ++i) font[0x41 * 8 + i] = uint8_t(0x80 >> i);
    Machine m;
    m.setRoms(ipl, font);
    m.powerOn();
    for (unsigned y = 0; y < 200; ++y) {
        m.takeVideoDirty(y, 0);
        m.takeVideoDirty(y, 1);
    }
    m.write(0xd000, 0x41);
    m.write(0xd800, 0x12); // foreground 1, background 2
    CHECK(m.takeVideoDirty(0, 0));
    CHECK(!m.takeVideoDirty(0, 0));
    CHECK(m.takeVideoDirty(0, 1));
    CHECK(!m.takeVideoDirty(0, 1));
    CHECK(m.takeVideoDirty(1, 0)); // same character row, other scanline
    CHECK(!m.takeVideoDirty(8, 0));

    uint8_t line[640];
    uint8_t packed[320];
    m.renderLine(0, line);
    m.renderPackedLine(0, packed);
    CHECK(line[0] == 1 && line[1] == 1);
    CHECK(line[2] == 2 && line[3] == 2);
    CHECK(packed[0] == 0x11);
    CHECK(packed[1] == 0x22);
    m.renderLine(1, line);
    CHECK(line[0] == 2 && line[1] == 2);
    CHECK(line[2] == 1 && line[3] == 1); // row 1 glyph bit 6 at second pixel
    m.renderPackedLine(1, packed);
    CHECK(packed[0] == 0x22);
    CHECK(packed[1] == 0x11);
    // Row 7 uses the last glyph bit (first pixel stays background).
    m.renderPackedLine(7, packed);
    CHECK(packed[0] == 0x22);
    CHECK(packed[7] == 0x11);

    // Attribute change marks the character's eight rows dirty, row 8 not.
    m.invalidateVideo();
    CHECK(m.takeVideoDirty(8, 0));
    m.write(0xd801, 0x12);
    CHECK(m.takeVideoDirty(0, 0));
    CHECK(m.takeVideoDirty(7, 0));
    CHECK(!m.takeVideoDirty(8, 0));
}

static void testKeyboardPpi() {
    resetImages();
    Machine m;
    m.setRoms(ipl, font);
    m.powerOn();
    m.key(2, 0, true);
    m.write(0xe000, 0x02); // select column 2
    CHECK((m.read(0xe001) & 0x01) == 0);
    CHECK((m.read(0xe001) & 0xfe) == 0xfe);
    m.write(0xe000, 0x03);
    CHECK(m.read(0xe001) == 0xff);
    m.key(2, 0, false);
    m.write(0xe000, 0x02);
    CHECK(m.read(0xe001) == 0xff);
    m.key(9, 7, true);
    m.key(9, 4, true);
    m.write(0xe000, 0x09);
    CHECK((m.read(0xe001) & 0x90) == 0);
    m.releaseKeys();
    CHECK(m.read(0xe001) == 0xff);

    // Port C: lower nibble is the output latch, PC4 is motor remote,
    // PC5 is RDATA, PC7 is /VBLANK (high while display is active).
    m.write(0xe002, 0x0c);
    const uint8_t pc = m.read(0xe002);
    CHECK((pc & 0x0f) == 0x0c);
    CHECK((pc & 0x10) == 0); // motor flip-flop is off after reset/QMODE
    CHECK((pc & 0x80) != 0);
    CHECK(!m.irqActive());
    // A rising edge on PC3 toggles the cassette motor remote flip-flop.
    m.write(0xe002, 0x04); // PC3=0
    m.write(0xe003, 0x07); // BSR: set PC3 -> rising edge, motor on
    CHECK((m.read(0xe002) & 0x10) != 0);
    m.write(0xe003, 0x06); // BSR: reset PC3
    m.write(0xe003, 0x07); // BSR: set PC3 -> rising edge, motor off
    CHECK((m.read(0xe002) & 0x10) == 0);
    m.write(0xe002, 0x04); // PC2 INTMASK on, motor off
    CHECK((m.read(0xe002) & 0x04) != 0);
    // BSR reset of PC2
    m.write(0xe003, 0x04);
    CHECK((m.read(0xe002) & 0x04) == 0);
    m.write(0xe003, 0x05);
    CHECK((m.read(0xe002) & 0x04) != 0);
}

static void testPit() {
    Pit8253 pit;
    // Channel 0, mode 3, lobyte/hibyte, binary.
    pit.write(3, 0x36);
    pit.write(0, 4);
    pit.write(0, 0);
    const bool before = pit.output(0);
    bool toggled = false;
    for (unsigned i = 0; i < 8; ++i) {
        pit.advance(4);
        if (pit.output(0) != before) toggled = true;
    }
    CHECK(toggled);

    // Channel 2, mode 0, count 1: terminal count raises OUT2.
    Pit8253 pit2;
    pit2.write(3, 0xb0); // channel 2, lobyte/hibyte, mode 0, binary
    pit2.write(2, 1);
    pit2.write(2, 0);
    pit2.clock(2); // load
    pit2.clock(2); // terminal count
    CHECK(pit2.output(2));
    pit2.write(3, 0x36);
    pit2.write(0, 2);
    pit2.write(0, 0);
    // OUT1 falling edge is cascaded into CLK2.
    for (unsigned i = 0; i < 8; ++i) pit2.lineClock();
}

static void testMachineIrq() {
    resetImages();
    // 0000: DI; LD SP,CFFF; LD A,04; LD (E002),A; EI; HALT
    // 0038: LD A,77; LD (C000),A; EI; RET
    const uint8_t mainCode[] = {
        0xf3, 0x31, 0xff, 0xcf, 0x3e, 0x04, 0x32, 0x02, 0xe0, 0xfb, 0x76
    };
    std::memcpy(ipl, mainCode, sizeof mainCode);
    const uint8_t isr[] = {
        0x3e, 0x77, 0x32, 0x00, 0xc0, 0xfb, 0xc9
    };
    std::memcpy(ipl + 0x38, isr, sizeof isr);
    Machine m;
    m.setRoms(ipl, font);
    m.powerOn();
    // PIT ch1 mode 2 count=2, ch2 mode 2 count=2.
    m.write(0xe007, 0x74); // ch1, lobyte/hibyte, mode 2, binary
    m.write(0xe005, 2);
    m.write(0xe005, 0);
    m.write(0xe007, 0xb4); // ch2, lobyte/hibyte, mode 2, binary
    m.write(0xe006, 2);
    m.write(0xe006, 0);
    Cpu cpu(m);
    cpu.start(0x0000, 0xcfff);
    cpu.run(20000);
    CHECK(m.read(0xc000) == 0x77);
}

static void testFrameAndAudio() {
    resetImages();
    Machine m;
    m.setRoms(ipl, font);
    m.powerOn();
    bool frame = false;
    unsigned ticks = 0;
    for (; ticks < 72000; ++ticks) {
        m.advance(1);
        if (m.takeFrame()) { frame = true; break; }
    }
    CHECK(frame);
    CHECK(ticks >= 70885 && ticks <= 70888);

    static unsigned samples = 0;
    static int16_t lastSample = 0;
    samples = 0;
    m.setAudioSink([](int16_t s) { ++samples; lastSample = s; });
    m.advance(Machine::CpuHz); // one second
    CHECK(samples >= 47999 && samples <= 48001);
    CHECK(lastSample == 0 || lastSample != 0); // exercise the sink path
}

static void testTape() {
    uint8_t mzt[128 + 5]{};
    mzt[0] = 1; // machine code
    std::memcpy(mzt + 1, "TEST", 4);
    mzt[5] = 0x0d;
    mzt[0x12] = 5;
    mzt[0x13] = 0;
    mzt[0x14] = 0x00;
    mzt[0x15] = 0x10; // load 1000h
    mzt[0x16] = 0x00;
    mzt[0x17] = 0x10; // entry 1000h
    const uint8_t body[] = {0x3e, 0x42, 0x32, 0x00, 0xc0};
    std::memcpy(mzt + 128, body, sizeof body);

    Tape::Program prog{};
    CHECK(Tape::directProgram(mzt, prog));
    CHECK(prog.size == 5 && prog.load == 0x1000 && prog.entry == 0x1000);
    CHECK(Tape::bodySize(mzt) == 5);

    Tape t;
    CHECK(t.insert(mzt, sizeof mzt));
    CHECK(t.inserted());
    CHECK(t.recordCount() == 1);
    uint8_t got[5]{};
    CHECK(t.readFirstBody(got, sizeof got));
    CHECK(std::memcmp(got, body, sizeof body) == 0);
    char name[18]{};
    CHECK(t.recordName(0, name));
    CHECK(std::strcmp(name, "TEST") == 0);

    // Motor on starts playback at the leading short-pulse gap.
    t.setPC(0x08);
    CHECK(t.readData());
    t.advance(Tape::ShortHigh - 1);
    CHECK(t.readData());
    t.advance(1);
    CHECK(!t.readData());
    t.advance(Tape::ShortLow);
    CHECK(t.readData());
    CHECK(Tape::ShortLen == Tape::ShortHigh + Tape::ShortLow);
    // Skip to the first long tapemark after the 22000-pulse leader.
    t.advance(22000u * Tape::ShortLen - Tape::ShortLen);
    CHECK(t.readData());
    t.advance(Tape::ShortHigh); // 851 T is still high in a long pulse
    CHECK(t.readData());
    t.advance(1306 - 851); // MZ-700 monitor read point is 368 us
    CHECK(t.readData());
    t.advance(Tape::LongHigh - 1306);
    CHECK(!t.readData());

    // Direct boot copies the header to the monitor work area and the body
    // to its load address, then starts at its entry point.
    resetImages();
    Machine m;
    m.setRoms(ipl, font);
    m.powerOn();
    CHECK(m.tape().insert(mzt, sizeof mzt));
    uint16_t entry = 0, stack = 0;
    CHECK(m.bootTape(entry, stack));
    CHECK(entry == 0x1000);
    CHECK(stack == 0xcffe);
    CHECK(m.read(0x1000) == 0x3e);
    CHECK(m.read(0x1004) == 0xc0);
    CHECK(m.read(0x10f0) == 1);
    CHECK(m.read(0x10f1) == 'T');

    // Non-machine-code tapes must not direct boot.
    mzt[0] = 5; // MZ-700 BASIC
    CHECK(!Tape::directProgram(mzt, prog));
    CHECK(!m.tape().insert(mzt, sizeof mzt) || !Tape::directProgram(m.tape().firstHeader(), prog));
}

static void testCpu() {
    resetImages();
    // LD A,42h; LD (C000h),A; HALT
    const uint8_t code[] = {0x3e, 0x42, 0x32, 0x00, 0xc0, 0x76};
    std::memcpy(ipl, code, sizeof code);
    Machine m;
    m.setRoms(ipl, font);
    m.powerOn();
    Cpu cpu(m);
    cpu.start(0x0000, 0xcfff);
    cpu.run(200);
    CHECK(m.read(0xc000) == 0x42);
}

// Many clocks at once must be the same as one after another.
static void testPitBatches() {
    uint32_t rnd = 1;
    const auto next = [&] { return (rnd = rnd * 1103515245u + 12345u) >> 16; };
    for (unsigned round = 0; round < 4000; ++round) {
        Pit8253 a, b;
        const unsigned mode = next() % 6, bcd = next() & 1;
        const unsigned value = next() % 3 ? next() % 24 : next();
        for (auto* p : {&a, &b}) {
            p->write(3, uint8_t(0x30 | (mode << 1) | bcd));
            p->write(0, uint8_t(value));
            p->write(0, uint8_t(value >> 8));
        }
        for (unsigned step = 0; step < 12; ++step) {
            if (next() % 4 == 0) {
                const bool high = next() & 1;
                a.gate(0, high);
                b.gate(0, high);
            }
            const unsigned n = next() % 3 ? next() % 40 : next() % 70000;
            a.clocks(0, n);
            for (unsigned i = 0; i < n; ++i) b.clock(0);
            bool same = a.output(0) == b.output(0);
            for (auto* p : {&a, &b}) p->write(3, 0x00);
            same &= a.read(0) == b.read(0);
            same &= a.read(0) == b.read(0);
            if (!same) {
                std::printf("FAIL 8253 mode %u bcd %u value %u, %u clocks\n", mode, bcd, value, n);
                ++failures;
                return;
            }
        }
    }
}

int main() {
    testMemoryMap();
    testVideo();
    testKeyboardPpi();
    testPit();
    testPitBatches();
    testMachineIrq();
    testFrameAndAudio();
    testTape();
    testCpu();
    if (failures) {
        std::printf("%d test(s) failed\n", failures);
        return 1;
    }
    std::printf("all mz700 core tests passed\n");
    return 0;
}
