// SPDX-License-Identifier: GPL-3.0-or-later
// z80-core bus adapter shared by the MZ-700 and MZ-800 machine cores:
// Cortex-M33 assembly on RP2350, portable C in the native tests.
#include "mz/Cpu.h"
#include "mz/HotCode.h"
#include "z80_core.h"

extern "C" {
uint8_t* mz_z80_read_page[32];
uint8_t* mz_z80_write_page[32];
}

namespace {
z80_t chip;
mz::Machine* guest = nullptr;
uint32_t mapRevision = 0;
// Budget of z80_core_run() that the machine has already been advanced to.
int syncedLeft = 0;

// An access falls inside the instruction whose start the core reports:
// T-states to it in the shortest instruction of the kind.
constexpr int MemoryAt = 4, PortAt = 8;

void MZ_HOT(z80_remap) remap() {
    for (unsigned p = 0; p < 32; ++p) {
        const mz::MemoryPage page = guest->memoryPage(p);
        mz_z80_read_page[p] = const_cast<uint8_t*>(page.read);
        mz_z80_write_page[p] = page.write;
    }
    mapRevision = guest->mapRevision;
}
inline void checkMap() {
    if (mapRevision != guest->mapRevision) remap();
}
inline void updateIrq() {
    chip.irq = guest->irqActive() ? Z80_IRQ(0xff) : Z80_IRQ_NONE;
}
inline void sync(int at) {
    const int now = chip.left + chip.hold - at;
    if (syncedLeft > now) {
        guest->advance(unsigned(syncedLeft - now));
        syncedLeft = now;
    }
}
} // namespace

extern "C" {
// Only pages without plain memory come here. Bytes that the core reads by
// itself are not seen, so the bus latch that undriven addresses return is
// rebuilt: the last byte before LD A,(nn) or IN A,(n) is the operand's.
uint8_t MZ_HOT(z80_fetch) mz_z80_fetch(uint16_t a) {
    return guest->read(a);
}
uint8_t MZ_HOT(z80_read) mz_z80_read(uint16_t a) {
    if ((a & 0xfff0) == 0xe000) {
        sync(MemoryAt);
        updateIrq();
    }
    guest->lastBusRead = guest->ghostByte = uint8_t(a >> 8);
    return guest->read(a);
}
void MZ_HOT(z80_write) mz_z80_write(uint16_t a, uint8_t v) {
    if ((a & 0xfff0) == 0xe000) {
        sync(MemoryAt);
        guest->write(a, v);
        updateIrq();
        return;
    }
    guest->write(a, v);
}
uint8_t MZ_HOT(z80_in) mz_z80_in(uint16_t port) {
    sync(PortAt);
    guest->lastBusRead = guest->ghostByte = uint8_t(port);
    const uint8_t v = guest->in(port);
    checkMap();
    updateIrq();
    return v;
}
void MZ_HOT(z80_out) mz_z80_out(uint16_t port, uint8_t v) {
    sync(PortAt);
    guest->out(port, v);
    checkMap();
    updateIrq();
}
void MZ_HOT(z80_iff) mz_z80_iff(z80_t*) {}
int MZ_HOT(z80_accept) mz_z80_accept(z80_t* z, uint16_t request) {
    if (!(request & Z80_IRQ_LINE) || !(z->state & Z80_IFF1))
        return z80_core_accept(z, request);
    // The acknowledge cycle is the same in every interrupt mode: a device
    // that waits for it drops its request in IM 1 as well.
    const int vector = guest->interruptVectorByte();
    const int spent = z80_core_accept(z, Z80_IRQ(vector < 0 ? 0xff : vector));
    updateIrq();
    return spent;
}
}

namespace mz {
void Cpu::reset() {
    z80_core_reset(&chip);
    debt_ = 0;
}
void Cpu::start(uint16_t pc, uint16_t sp) {
    reset();
    chip.pc.w = pc;
    chip.sp.w = sp;
}
void MZ_HOT(z80_run) Cpu::run(unsigned ticks) {
    if (ticks <= debt_) {
        debt_ -= ticks;
        return;
    }
    if (guest != &machine_ || mapRevision != machine_.mapRevision) {
        guest = &machine_;
        remap();
    }
    int budget = int(ticks - debt_);
    while (budget > 0) {
        // Raster interrupts need the machine at least once per line.
        const int slice = budget > int(LineTicks) ? int(LineTicks) : budget;
        updateIrq();
        syncedLeft = slice;
        const int left = z80_core_run(&chip, slice);
        if (syncedLeft > left) guest->advance(unsigned(syncedLeft - left));
        budget -= slice - left;
    }
    debt_ = unsigned(-budget);
}
} // namespace mz
