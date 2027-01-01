// SPDX-License-Identifier: GPL-3.0-or-later
// Z80_JLS bus adapter for the Sharp MZ-700 machine.
#include "Cpu.h"
#include "HotCode.h"
#include "Z80_JLS/z80.h"

namespace {
using mz700::Machine;
struct Bus {
    Machine* machine = nullptr;
    unsigned spent = 0, synced = 0;
    Machine::MemoryPage pages[32]{};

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
        if (p) return p[a & 0x7ff];
        if ((a & 0xfff0) == 0xe000) sync();
        return machine->read(a);
    }
    void write(uint16_t a, uint8_t v) {
        uint8_t* p = pages[a >> 11].write;
        if (p) {
            p[a & 0x7ff] = v;
            return;
        }
        if ((a & 0xfff0) == 0xe000) sync();
        machine->write(a, v);
    }
};
static Bus bus;
}

uint8_t MZ_HOT(jls_fetch) Z80Ops::fetchOpcode(uint16_t a) {
    bus.transfer(a, 4);
    return bus.read(a);
}
uint8_t MZ_HOT(jls_read) Z80Ops::peek8(uint16_t a) {
    bus.transfer(a, 3);
    return bus.read(a);
}
void MZ_HOT(jls_write) Z80Ops::poke8(uint16_t a, uint8_t v) {
    bus.transfer(a, 3);
    bus.write(a, v);
}
uint16_t MZ_HOT(jls_read16) Z80Ops::peek16(uint16_t a) {
    const uint8_t lo = peek8(a);
    return uint16_t(lo | (unsigned(peek8(uint16_t(a + 1))) << 8));
}
void MZ_HOT(jls_write16) Z80Ops::poke16(uint16_t a, RegisterPair v) {
    poke8(a, v.byte8.lo);
    poke8(uint16_t(a + 1), v.byte8.hi);
}
uint8_t MZ_HOT(jls_in) Z80Ops::inPort(uint16_t a) {
    bus.transfer(a, 4);
    bus.sync();
    return bus.machine->in(a);
}
void MZ_HOT(jls_out) Z80Ops::outPort(uint16_t a, uint8_t v) {
    bus.transfer(a, 4);
    bus.sync();
    bus.machine->out(a, v);
    const unsigned port = a & 0xff;
    if (port >= 0xe0 && port <= 0xe4) bus.remap();
}
void MZ_HOT(jls_internal) Z80Ops::addressOnBus(uint16_t, int32_t ticks) {
    bus.add(unsigned(ticks));
}
void Z80Ops::interruptHandlingTime(int32_t ticks) { bus.add(unsigned(ticks)); }
bool Z80Ops::isActiveINT() {
    return bus.machine && bus.machine->irqActive();
}
void Z80Ops::addTstates(int32_t ticks, bool) { bus.add(unsigned(ticks)); }

namespace mz700 {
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
    bus.remap();
    while (bus.spent < limit) {
        Z80::execute();
        if (bus.spent - bus.synced >= Machine::LineTicks) bus.sync();
    }
    bus.sync();
    debt_ = bus.spent - limit;
}
}


