// SPDX-License-Identifier: GPL-3.0-or-later
// Z80_JLS bus adapter shared by the MZ-700 and MZ-800 machine cores.
#include "mz/Cpu.h"
#include "HotCode.h"
#include "Z80_JLS/z80.h"

namespace {
using mz::Machine;
struct Bus {
    Machine* machine = nullptr;
    unsigned spent = 0, synced = 0;
    mz::MemoryPage pages[32]{};
    // Set by Z80::interrupt() (interruptHandlingTime(7)) and consumed by
    // the IM2 vector fetch.  push(PC) uses poke8 and leaves it set.
    bool vectorPending = false;

    void remap() {
        for (unsigned p = 0; p < 32; ++p) pages[p] = machine->memoryPage(p);
    }
    void sync() {
        machine->advance(spent - synced);
        synced = spent;
    }
    void add(unsigned ticks) {
        spent += ticks;
    }
    void transfer(uint16_t, unsigned ticks) {
        add(ticks);
    }
    uint8_t read(uint16_t a) {
        const uint8_t* p = pages[a >> 11].read;
        uint8_t v;
        if (p) {
            v = p[a & 0x7ff];
        } else {
            if ((a & 0xfff0) == 0xe000) sync();
            v = machine->read(a);
        }
        machine->lastBusRead = v;
        machine->ghostByte = v;
        return v;
    }
    void write(uint16_t a, uint8_t v) {
        uint8_t* p = pages[a >> 11].write;
        if (p) {
            p[a & 0x7ff] = v;
        } else {
            if ((a & 0xfff0) == 0xe000) sync();
            machine->write(a, v);
        }
        machine->ghostByte = v;
    }
};
static Bus bus;
} // namespace

uint8_t MZ_HOT(jls_fetch) Z80Ops::fetchOpcode(uint16_t a) {
    bus.vectorPending = false;
    bus.transfer(a, 4);
    return bus.read(a);
}
uint8_t MZ_HOT(jls_read) Z80Ops::peek8(uint16_t a) {
    bus.vectorPending = false;
    bus.transfer(a, 3);
    return bus.read(a);
}
void MZ_HOT(jls_write) Z80Ops::poke8(uint16_t a, uint8_t v) {
    bus.transfer(a, 3);
    bus.write(a, v);
}
uint16_t MZ_HOT(jls_read16) Z80Ops::peek16(uint16_t a) {
    if (bus.vectorPending && (a & 0xffu) == 0xffu) {
        bus.vectorPending = false;
        if (bus.machine) {
            const int v = bus.machine->interruptVectorByte();
            if (v >= 0) {
                const uint16_t table =
                    uint16_t((a & 0xff00u) | (unsigned(v) & 0xfeu));
                const uint8_t lo = peek8(table);
                return uint16_t(lo | (unsigned(peek8(uint16_t(table + 1))) << 8));
            }
        }
    }
    bus.vectorPending = false;
    const uint8_t lo = peek8(a);
    return uint16_t(lo | (unsigned(peek8(uint16_t(a + 1))) << 8));
}
void MZ_HOT(jls_write16) Z80Ops::poke16(uint16_t a, RegisterPair v) {
    poke8(a, v.byte8.lo);
    poke8(uint16_t(a + 1), v.byte8.hi);
}
uint8_t MZ_HOT(jls_in) Z80Ops::inPort(uint16_t a) {
    bus.vectorPending = false;
    bus.transfer(a, 4);
    bus.sync();
    const uint8_t v = bus.machine->in(a);
    bus.machine->ghostByte = v;
    bus.remap();
    return v;
}
void MZ_HOT(jls_out) Z80Ops::outPort(uint16_t a, uint8_t v) {
    bus.vectorPending = false;
    bus.transfer(a, 4);
    bus.sync();
    bus.machine->ghostByte = v;
    bus.machine->out(a, v);
    bus.remap();
}
void MZ_HOT(jls_internal) Z80Ops::addressOnBus(uint16_t, int32_t ticks) {
    bus.add(unsigned(ticks));
}
void Z80Ops::interruptHandlingTime(int32_t ticks) {
    bus.add(unsigned(ticks));
    // Z80::interrupt() calls this with 7 before push(PC) and the optional
    // IM2 table fetch.  NMI uses 1 and never fetches an IM2 vector.
    if (ticks == 7) bus.vectorPending = true;
}
bool Z80Ops::isActiveINT() {
    return bus.machine && bus.machine->irqActive();
}
void Z80Ops::addTstates(int32_t ticks, bool) { bus.add(unsigned(ticks)); }

namespace mz {
void Cpu::reset() {
    static bool created = false;
    if (!created) {
        Z80::create();
        created = true;
    } else {
        Z80::reset();
    }
    debt_ = 0;
}
void Cpu::start(uint16_t pc, uint16_t sp) {
    reset();
    Z80::setRegPC(pc);
    Z80::setRegSP(sp);
}
void MZ_HOT(jls_run) Cpu::run(unsigned ticks) {
    if (ticks <= debt_) {
        debt_ -= ticks;
        return;
    }
    const unsigned limit = ticks - debt_;
    bus.machine = &machine_;
    bus.spent = bus.synced = 0;
    bus.vectorPending = false;
    bus.remap();
    while (bus.spent < limit) {
        Z80::execute();
        if (bus.spent - bus.synced >= mz::LineTicks) bus.sync();
    }
    bus.sync();
    debt_ = bus.spent - limit;
    bus.vectorPending = false;
}
} // namespace mz
