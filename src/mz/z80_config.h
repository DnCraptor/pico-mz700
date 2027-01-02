/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Options of z80-core (Z80_CONFIG_H); the assembler reads this file too. */
#ifndef MZ_Z80_CONFIG_H
#define MZ_Z80_CONFIG_H

/* 2 KiB pages, as in mz::Machine::memoryPage(); NULL pages call the bus. */
#define Z80_PAGE_SHIFT  11
#define Z80_PAGE_HOLES  1
#define Z80_PAGE_TABLE  mz_z80_read_page
#define Z80_READ_TABLE  mz_z80_read_page
#define Z80_WRITE_TABLE mz_z80_write_page
#define Z80_LIVE        1
#define Z80_READ        mz_z80_read
#define Z80_WRITE       mz_z80_write
#define Z80_FETCH       mz_z80_fetch
#define Z80_OPERAND     mz_z80_read
#define Z80_IN          mz_z80_in
#define Z80_OUT         mz_z80_out
#define Z80_IFF         mz_z80_iff
#define Z80_ACCEPT      mz_z80_accept

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE && !defined(__ASSEMBLER__)
#define Z80_FAST __attribute__((section(".time_critical.mz_z80_c")))
#endif

#endif
