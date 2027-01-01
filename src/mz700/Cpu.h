// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "Machine.h"

namespace mz700 {
class Cpu {
public:
    explicit Cpu(Machine& machine) : machine_(machine) { reset(); }
    void reset();
    void start(uint16_t pc, uint16_t sp);
    void run(unsigned ticks);
private:
    Machine& machine_;
    unsigned debt_ = 0;
};
}
