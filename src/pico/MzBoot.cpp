// SPDX-License-Identifier: GPL-3.0-or-later
// Sharp MZ-700 / MZ-800 firmware boot/menu/platform loop for RP2040/RP2350.
#include <cstring>
#include <pico/stdlib.h>
#include <pico/multicore.h>
#include <pico/util/queue.h>
#include <hardware/clocks.h>
#include <hardware/vreg.h>
#include <hardware/watchdog.h>
#include <hardware/pwm.h>
#include <pico/time.h>
#if !PICO_RP2040
#include <hardware/regs/qmi.h>
#include <hardware/structs/qmi.h>
#include <hardware/regs/sysinfo.h>
#endif
#include "ff.h"
#include "diskio.h"
#include "graphics.h"
#include "audio.h"
#include "ps2kbd_mrmltr.h"
#include "mz/Cpu.h"
#include "mz700/Machine.h"
#include "mz800/Machine.h"
#include "MzInput.h"
#include "MzPackedVideo.h"
#include "MzTapeBrowser.h"
#include "font8x8.h"
#ifdef HDMI_HSTX
#include "hdmi-hstx.h"
#elif defined(HDMI_DVI)
#include "hdmi-dvi.h"
#endif

namespace mz700 {
// Generated at build time by tools/embed_rom.py.
extern const uint8_t embedded_ipl[Machine::RomSize];
extern const uint8_t embedded_cgrom[Machine::RomSize];
}

// Selected at boot in main() from /mz700/machine.cfg and read by the video
// drivers (see MzPackedVideo.h).
extern "C" {
bool mz_video_palette16 = false;
}

namespace {
using InputReport = mz700::InputReport;
constexpr unsigned Mz700RomSize = 4096;
constexpr unsigned Mz800RomSize = 16384;
// RP2040 (264 KiB SRAM) cannot hold both machine cores next to the frame
// buffers: MZ-800 support is available on RP2350 boards only.
#if PICO_RP2040
constexpr bool Mz800Supported = false;
#else
constexpr bool Mz800Supported = true;
#endif
constexpr const char* MachineConfigPath = "0:/mz700/machine.cfg";
constexpr const char* Mz800RomPath = "0:/mz800/mz800.rom";

static mz700::Machine machine700;
static mz::Cpu cpu700(machine700);
#if !PICO_RP2040
static mz800::Machine machine800;
static mz::Cpu cpu800(machine800);
static uint8_t mz800Rom[Mz800RomSize];
#endif
static mz::Machine* machine = &machine700;
static mz::Cpu* cpu = &cpu700;
static bool machine800Selected = false;
static FATFS fs;
static bool sdReady = false;
static uint8_t ipl[Mz700RomSize], cgrom[Mz700RomSize];
static bool iplFromSd = false, cgromFromSd = false, mz800RomLoaded = false;
static char iplSdPath[mz700::TapeBrowser::PathCapacity]{};
static char cgromSdPath[mz700::TapeBrowser::PathCapacity]{};
static char mz800RomStatus[79] = "";
static FIL tapeFile;
static bool tapeFileOpen = false;
static char mountedTape[mz700::TapeBrowser::PathCapacity]{};
static_assert(mz::VideoHeight == MZ_VIDEO_HEIGHT, "video height mismatch");
static_assert(mz::VideoStride == MZ_VIDEO_STRIDE, "video stride mismatch");
#if PICO_RP2040
// RP2040 SRAM cannot hold two 64 KiB packed frames next to the 64 KiB RAM.
// Use a single scanout buffer; a frame may tear while it is being updated.
static constexpr unsigned FrameSlots = 1;
#else
static constexpr unsigned FrameSlots = 2;
#endif
alignas(4) static uint8_t frames[FrameSlots][MZ_VIDEO_HEIGHT][MZ_VIDEO_STRIDE];
#if !PICO_RP2040
static queue_t freeFrames, readyFrames;
static uint8_t frontFrame = 0; // core 1 only
#endif
static InputReport ps2Report, usbReport;
static uint8_t usbDev = 0, usbInstance = 0;
static bool running = false, browserOpen = false, suppressGuest = false;
static bool romReady = false;
static bool renderPending = false;
static mz700::TapeBrowser browser;
static mz700::TapeBrowser romBrowser;
static const char* browserStatus = "";
static char romStatus[79] = "";
static bool romMenuOpen = false, romPickOpen = false, romPickIpl = true;
static bool romDirty = false;
static unsigned romMenuSel = 0;
static bool machineMenuOpen = false;
static unsigned machineMenuSel = 0;
static char machineStatus[79] = "";
static uint32_t oldUiKeys = 0;
constexpr unsigned RomMenuItemCount = 7;

constexpr uint32_t CpuSliceMs = 1;

#if !PICO_RP2040
// Flash timing from the retained donor platform; executed from SRAM.
void __not_in_flash_func(setFlashTiming)(uint32_t mhz) {
    const uint32_t hz = mhz * 1000000u;
    const uint32_t div = (hz + 87999999u) / 88000000u;
    const uint32_t rx = div + (hz / div > 100000000u ? 1u : 0u);
    qmi_hw->m[0].timing = 0x60007000u |
        (rx << QMI_M0_TIMING_RXDELAY_LSB) |
        (div << QMI_M0_TIMING_CLKDIV_LSB);
}
#endif

void setReport(InputReport& dst, const hid_keyboard_report_t& src) {
    for (auto k : src.keycode) if (k >= 1 && k <= 3) return; // phantom state
    dst.modifiers = src.modifier;
    std::memcpy(dst.keys, src.keycode, sizeof dst.keys);
    // PS/2 driver may report modifiers as HID usages in keycode[].
    for (auto k : dst.keys) if (k >= 0xe0 && k <= 0xe7)
        dst.modifiers |= uint8_t(1u << (k - 0xe0));
}
void onPs2(hid_keyboard_report_t* current, hid_keyboard_report_t*) {
    setReport(ps2Report, *current);
}
static Ps2Kbd_Mrmltr ps2(pio1, KBD_CLOCK_PIN, onPs2);

void __not_in_flash_func(videoCore)() {
    graphics_init();
    multicore_fifo_push_blocking(1);
#if defined(VGA_DRV)
    vga_core_loop();
#elif defined(SOFTTV)
    tv_core_loop();
#elif defined(HDMI_HSTX)
    hdmi_hstx_core_loop();
#else
    hdmi_dvi_core_loop();
#endif
}

bool held(uint8_t code) { return ps2Report.has(code) || usbReport.has(code); }
bool anyGuestHeld() {
    if (ps2Report.modifiers || usbReport.modifiers) return true;
    for (auto k : ps2Report.keys) if (k) return true;
    for (auto k : usbReport.keys) if (k) return true;
    return false;
}

// OSD is 40 columns of 8x8 glyphs, each logical pixel doubled horizontally
// (one packed byte per pixel), matching the MZ-700 320x200 layout. Keeping both
// nibbles of every packed byte equal also lets the legacy DVI pair encoder use
// one colour per pair for both guest and menu frames.
void messageText(uint8_t slot, unsigned y, uint8_t color, const char* text) {
    const uint8_t packed = uint8_t((color & 7u) | ((color & 7u) << 4));
    for (unsigned col = 0; *text && col < 40; ++text, ++col) {
        const uint8_t* glyph = font_8x8 + static_cast<uint8_t>(*text) * 8;
        for (unsigned j = 0; j < 8; ++j) {
            for (unsigned k = 0; k < 8; ++k) {
                if (glyph[j] & (1u << k))
                    frames[slot][y + j][col * 8 + k] = packed;
            }
        }
    }
}

void browserText(uint8_t slot, unsigned y, uint8_t color,
                 const char* prefix, const char* name) {
    char line[40];
    unsigned n = 0;
    while (*prefix && n < 39) line[n++] = *prefix++;
    size_t room = 39 - n;
    size_t len = std::strlen(name);
    if (len > room && room >= 3) {
        const size_t head = (room - 3) / 2;
        for (size_t i = 0; i < head && n < 39; ++i) {
            unsigned char c = name[i];
            line[n++] = (c >= 32 && c <= 126) ? char(c) : '?';
        }
        line[n++] = '.'; line[n++] = '.'; line[n++] = '.';
        name += len - (room - 3 - head);
    }
    for (; *name && n < 39; ++name) {
        unsigned char c = *name;
        line[n++] = (c >= 32 && c <= 126) ? char(c) : '?';
    }
    line[n] = '\0';
    messageText(slot, y, color, line);
}

// missing: set when there is no such file, as opposed to an unusable one.
bool readRom(const char* path, uint8_t* dst, size_t size, bool* missing = nullptr) {
    FIL f;
    const FRESULT r = f_open(&f, path, FA_READ);
    if (missing) *missing = r == FR_NO_FILE || r == FR_NO_PATH;
    if (r != FR_OK) return false;
    UINT n = 0;
    const bool ok = f_size(&f) == size &&
        f_read(&f, dst, size, &n) == FR_OK && n == size;
    f_close(&f);
    return ok;
}

bool readBrowserPage(mz700::TapeBrowser& b) {
    DIR dir;
    FILINFO info;
    for (;;) {
        b.beginScan();
        FRESULT r = f_opendir(&dir, b.path);
        if (r != FR_OK) {
            b.endScan();
            return false;
        }
        while ((r = f_readdir(&dir, &info)) == FR_OK && info.fname[0]) {
            if (info.fattrib & (AM_HID | AM_SYS)) continue;
            if (!b.offer(info.fname, (info.fattrib & AM_DIR) != 0)) break;
        }
        const FRESULT closeResult = f_closedir(&dir);
        if (r != FR_OK || closeResult != FR_OK) {
            b.beginScan();
            b.endScan();
            return false;
        }
        if (!b.count && b.first) {
            b.first = b.selected = 0;
            continue;
        }
        b.endScan();
        return true;
    }
}

void ejectTape();

bool mountSd() {
    // Files of the card that was here before are not valid any more.
    ejectTape();
    f_mount(nullptr, "0:", 1);
    sdReady = f_mount(&fs, "0:", 1) == FR_OK;
    if (sdReady) {
        f_mkdir("0:/mz700");
        f_mkdir("0:/mz800");
    }
    return sdReady;
}

// A card that has been changed does not answer until it is mounted again. It
// has to be asked: FatFs may still have the old directory in its buffer.
bool sdAlive() {
    static uint8_t sector[FF_MIN_SS];
    return sdReady && disk_read(0, sector, 0, 1) == RES_OK;
}

// Reads a page of the directory; nullptr or what is wrong.
const char* scanDirectory(mz700::TapeBrowser& b) {
    if (!sdAlive()) {
        b.first = b.selected = 0;
        if (!mountSd()) {
            b.beginScan();
            b.endScan();
            return "No SD card: insert one, press F10";
        }
    }
    if (readBrowserPage(b)) return nullptr;
    // The directory may be one of another card.
    std::strcpy(b.path, "0:/mz700");
    b.first = b.selected = 0;
    return readBrowserPage(b) ? nullptr : "Cannot read directory";
}

void copyPath(char* dst, const char* src) {
    std::strncpy(dst, src, mz700::TapeBrowser::PathCapacity - 1);
    dst[mz700::TapeBrowser::PathCapacity - 1] = '\0';
}

void loadMachineConfig() {
    machine800Selected = false;
    if (!Mz800Supported || !sdReady) return;
    FIL f;
    if (f_open(&f, MachineConfigPath, FA_READ) != FR_OK) return;
    char buf[64];
    UINT n = 0;
    const FRESULT r = f_read(&f, buf, sizeof buf - 1, &n);
    f_close(&f);
    if (r != FR_OK) return;
    buf[n] = '\0';
    char* line = buf;
    while (*line) {
        char* end = line;
        while (*end && *end != '\n') ++end;
        if (*end) *end++ = '\0';
        const size_t len = std::strlen(line);
        if (len && line[len - 1] == '\r') line[len - 1] = '\0';
        if (!std::strncmp(line, "machine=", 8)) {
            const char* v = line + 8;
            if (std::strcmp(v, "mz800") == 0) machine800Selected = true;
        }
        line = end;
    }
}

void saveMachineConfig() {
    if (!sdReady) return;
    FIL f;
    if (f_open(&f, MachineConfigPath, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return;
    const char* text = machine800Selected ? "machine=mz800\n" : "machine=mz700\n";
    UINT wrote = 0;
    f_write(&f, text, std::strlen(text), &wrote);
    f_close(&f);
}

// Loads the MZ-800 16 KiB combined monitor/CGROM dump from the SD card.
// Returns a short status message when missing/rejected, nullptr on success.
const char* loadMz800Rom() {
    mz800RomLoaded = false;
    mz800RomStatus[0] = '\0';
    if (!Mz800Supported) {
        std::strcpy(mz800RomStatus, "MZ-800 requires RP2350");
        return mz800RomStatus;
    }
#if !PICO_RP2040
    if (!sdReady) {
        std::strcpy(mz800RomStatus, "SD card not mounted");
        return mz800RomStatus;
    }
    bool missing = false;
    if (readRom(Mz800RomPath, mz800Rom, sizeof mz800Rom, &missing)) {
        mz800RomLoaded = true;
        return nullptr;
    }
    std::strcpy(mz800RomStatus,
                missing ? "mz800.rom not found in /mz800"
                        : "mz800.rom must be 16384 bytes");
#endif
    return mz800RomStatus;
}

void applyActiveRoms() {
#if !PICO_RP2040
    if (machine800Selected) {
        machine = &machine800;
        cpu = &cpu800;
        machine800.setRoms(mz800RomLoaded ? mz800Rom : nullptr, nullptr);
        machine800.powerOn();
        cpu800.reset();
        running = mz800RomLoaded;
        romReady = mz800RomLoaded;
        machine800.releaseKeys();
        machine800.invalidateVideo();
        return;
    }
#endif
    machine = &machine700;
    cpu = &cpu700;
    const uint8_t* ip = iplFromSd ? ipl : mz700::embedded_ipl;
    const uint8_t* cg = cgromFromSd ? cgrom : mz700::embedded_cgrom;
    machine700.setRoms(ip, cg);
    machine700.powerOn();
    cpu700.reset();
    running = true;
    romReady = true;
    machine700.releaseKeys();
    machine700.invalidateVideo();
}

void saveRomConfig() {
    if (!sdReady) return;
    char buf[2 * mz700::TapeBrowser::PathCapacity + 32];
    unsigned n = 0;
    const auto append = [&](const char* s) {
        while (*s && n < sizeof buf - 2) buf[n++] = *s++;
    };
    append("ipl=");
    append(iplFromSd && iplSdPath[0] ? iplSdPath : "builtin");
    append("\ncgrom=");
    append(cgromFromSd && cgromSdPath[0] ? cgromSdPath : "builtin");
    append("\n");
    buf[n] = '\0';
    FIL f;
    if (f_open(&f, "0:/mz700/rom.cfg", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return;
    UINT wrote = 0;
    f_write(&f, buf, n, &wrote);
    f_close(&f);
}

// Returns a message when a ROM from SD was rejected, otherwise nullptr.
const char* loadRomConfig() {
    bool badIpl = false, badCgrom = false, missing = false;
    iplFromSd = cgromFromSd = false;
    iplSdPath[0] = cgromSdPath[0] = '\0';
    bool hadConfig = false;
    FIL f;
    if (f_open(&f, "0:/mz700/rom.cfg", FA_READ) == FR_OK) {
        char buf[2 * mz700::TapeBrowser::PathCapacity + 32];
        UINT n = 0;
        const FRESULT r = f_read(&f, buf, sizeof buf - 1, &n);
        f_close(&f);
        if (r == FR_OK) {
            hadConfig = true;
            buf[n] = '\0';
            char* line = buf;
            while (*line) {
                char* end = line;
                while (*end && *end != '\n') ++end;
                if (*end) *end++ = '\0';
                const size_t len = std::strlen(line);
                if (len && line[len - 1] == '\r') line[len - 1] = '\0';
                if (!std::strncmp(line, "ipl=", 4)) {
                    const char* v = line + 4;
                    if (*v && std::strcmp(v, "builtin")) {
                        badIpl = !readRom(v, ipl, sizeof ipl);
                        iplFromSd = !badIpl;
                        if (iplFromSd) copyPath(iplSdPath, v);
                    }
                } else if (!std::strncmp(line, "cgrom=", 6)) {
                    const char* v = line + 6;
                    if (*v && std::strcmp(v, "builtin")) {
                        badCgrom = !readRom(v, cgrom, sizeof cgrom);
                        cgromFromSd = !badCgrom;
                        if (cgromFromSd) copyPath(cgromSdPath, v);
                    }
                }
                line = end;
            }
        }
    }
    if (!hadConfig) {
        // Backward-compatible drop-in override files in /mz700.
        if (readRom("0:/mz700/ipl.rom", ipl, sizeof ipl, &missing)) {
            iplFromSd = true;
            copyPath(iplSdPath, "0:/mz700/ipl.rom");
        } else badIpl = !missing;
        if (readRom("0:/mz700/cgrom.rom", cgrom, sizeof cgrom, &missing)) {
            cgromFromSd = true;
            copyPath(cgromSdPath, "0:/mz700/cgrom.rom");
        } else badCgrom = !missing;
    }
    return badIpl && badCgrom ? "Bad IPL and CGROM files: using built-in"
         : badIpl ? "Bad IPL ROM file: using built-in"
         : badCgrom ? "Bad CGROM file: using built-in" : nullptr;
}

void drawBrowser(uint8_t slot) {
    std::memset(frames[slot], 0, sizeof frames[slot]);
    browserText(slot, 8, 7, "Dir: ", browser.path + 3);
    browserText(slot, 16, 6, "Tape: ", mountedTape[0] ? mountedTape + 3 : "(empty)");
    char page[79];
    unsigned p = 0;
    const char* title = machine800Selected ? "MZ-800 MEDIA  Page "
                                           : "MZ-700 MEDIA  Page ";
    while (*title) page[p++] = *title++;
    page[p++] = char('1' + browser.first / mz700::TapeBrowser::Rows);
    if (browser.more) page[p++] = '+';
    page[p] = '\0';
    messageText(slot, 0, 7, page);
    for (unsigned i = 0; i < browser.count; ++i) {
        const auto& e = browser.entries[i];
        const bool selected = i == browser.selected;
        browserText(slot, 32 + i * 8, selected ? 6 : e.directory ? 5 : 7,
                    selected ? (e.directory ? "> [D] " : ">     ")
                             : (e.directory ? "  [D] " : "      "),
                    e.name);
    }
    if (!browser.count) messageText(slot, 32, 7, "(no MZT/MZF files)");
    browserText(slot, 168, 6, "", browserStatus);
    messageText(slot, 184, 7, machine800Selected ? "Up/Dn PgUp/PgDn BkSp Enter: mount tape"
                                                 : "Up/Dn PgUp/PgDn BkSp Enter: run");
    messageText(slot, 192, 7, machine800Selected ? "Esc/F10: close F8: MZ-700"
                              : Mz800Supported ? "Esc/F10: close F9: ROMs F8: MZ-800"
                                               : "Esc/F10: close F9: ROMs");
}

void drawMachineMenu(uint8_t slot) {
    std::memset(frames[slot], 0, sizeof frames[slot]);
    messageText(slot, 8, 7, "SELECT MACHINE");
    browserText(slot, 24, 7, "Current: ", machine800Selected ? "MZ-800" : "MZ-700");
    static const char* const items[2] = {
        "MZ-700",
        "MZ-800 (MZ-800/811/821/831)",
    };
    if (Mz800Supported) {
        for (unsigned i = 0; i < 2; ++i) {
            const bool sel = i == machineMenuSel;
            char line[79];
            unsigned n = 0;
            line[n++] = sel ? '>' : ' ';
            line[n++] = ' ';
            for (const char* p = items[i]; *p && n < sizeof line - 1; ++p) line[n++] = *p;
            line[n] = '\0';
            messageText(slot, 48 + i * 8, sel ? 6 : 7, line);
        }
    } else {
        messageText(slot, 48, 6, "> MZ-700");
        messageText(slot, 64, 7, "MZ-800 requires an RP2350 board");
    }
    messageText(slot, 80, 7, "MZ-700: embedded IPL/CGROM, F9 ROMs");
    if (Mz800Supported) {
        browserText(slot, 96, 7, "MZ-800 ROM: ",
                    mz800RomLoaded ? "/mz800/mz800.rom" : "not found");
        if (!mz800RomLoaded) {
            messageText(slot, 112, 6, "Put 16 KB mz800.rom into /mz800");
            messageText(slot, 120, 6, "mz800emu/monitor 9Z-504M + CGROM dump");
        }
        if (mz800RomStatus[0]) messageText(slot, 136, 6, mz800RomStatus);
    } else if (mz800RomStatus[0]) {
        messageText(slot, 96, 6, mz800RomStatus);
    }
    browserText(slot, 152, 6, "", machineStatus);
    messageText(slot, 176, 7, "MZ-800 also runs MZ-700 compat mode");
    messageText(slot, 184, 7, "Up/Down select Enter: apply+reboot");
    messageText(slot, 192, 7, "Esc/F8: back");
}

void drawRomMenu(uint8_t slot) {
    std::memset(frames[slot], 0, sizeof frames[slot]);
    messageText(slot, 8, 7, "MZ-700 ROM SETTINGS");
    browserText(slot, 24, 7, "IPL ROM: ",
                iplFromSd && iplSdPath[0] ? iplSdPath + 3 : "Embedded (built-in)");
    browserText(slot, 32, 7, "CGROM:   ",
                cgromFromSd && cgromSdPath[0] ? cgromSdPath + 3 : "Embedded (built-in)");
    static const char* const items[RomMenuItemCount] = {
        "Choose IPL ROM from SD...",
        "Choose CGROM from SD...",
        "Use built-in IPL",
        "Use built-in CGROM",
        "Use built-in for both",
        "Apply and reset",
        "Back (apply if changed)",
    };
    for (unsigned i = 0; i < RomMenuItemCount; ++i) {
        const bool sel = i == romMenuSel;
        char line[79];
        unsigned n = 0;
        line[n++] = sel ? '>' : ' ';
        line[n++] = ' ';
        for (const char* p = items[i]; *p && n < sizeof line - 1; ++p) line[n++] = *p;
        line[n] = '\0';
        messageText(slot, 56 + i * 8, sel ? 6 : 7, line);
    }
    browserText(slot, 168, 6, "", romStatus);
    messageText(slot, 184, 7, "Up/Down select Enter: choose");
    messageText(slot, 192, 7, "Esc/F9/F10: back or apply");
}

void drawRomPicker(uint8_t slot) {
    std::memset(frames[slot], 0, sizeof frames[slot]);
    messageText(slot, 0, 7, romPickIpl ? "SELECT IPL ROM (*.ROM,4KB)"
                                      : "SELECT CGROM (*.ROM,4KB)");
    browserText(slot, 8, 7, "Dir: ", romBrowser.path + 3);
    for (unsigned i = 0; i < romBrowser.count; ++i) {
        const auto& e = romBrowser.entries[i];
        const bool selected = i == romBrowser.selected;
        browserText(slot, 32 + i * 8, selected ? 6 : e.directory ? 5 : 7,
                    selected ? (e.directory ? "> [D] " : ">     ")
                             : (e.directory ? "  [D] " : "      "),
                    e.name);
    }
    if (!romBrowser.count) messageText(slot, 32, 7, "(no .ROM files)");
    browserText(slot, 168, 6, "", romStatus);
    messageText(slot, 184, 7, "Up/Dn PgUp/PgDn Enter: select");
    messageText(slot, 192, 7, "BkSp parent Esc/F9: back");
}

bool uiOpen() {
    return browserOpen || romMenuOpen || romPickOpen || machineMenuOpen;
}

// false: there is no free frame yet, try again.
bool render() {
#if PICO_RP2040
    const uint8_t slot = 0;
#else
    uint8_t slot;
    if (!queue_try_remove(&freeFrames, &slot)) return false;
#endif
    if (machineMenuOpen) {
        drawMachineMenu(slot);
    } else if (romPickOpen) {
        drawRomPicker(slot);
    } else if (romMenuOpen) {
        drawRomMenu(slot);
    } else if (browserOpen) {
        drawBrowser(slot);
    } else {
        for (unsigned y = 0; y < mz::VideoHeight; ++y) {
            if (machine->takeVideoDirty(y, slot))
                machine->renderPackedLine(y, frames[slot][y]);
        }
    }
#if !PICO_RP2040
    queue_add_blocking(&readyFrames, &slot);
#endif
    return true;
}

bool tapeReadAt(void* context, uint32_t offset, uint8_t* dst, unsigned size) {
    auto* f = static_cast<FIL*>(context);
    UINT n = 0;
    return f_lseek(f, offset) == FR_OK && f_read(f, dst, size, &n) == FR_OK && n == size;
}

void ejectTape() {
    machine->tape().eject();
    if (tapeFileOpen) {
        f_close(&tapeFile);
        tapeFileOpen = false;
    }
    mountedTape[0] = '\0';
}

enum class TapeResult { Ok, Missing, Invalid, IoError, NotExecutable };

TapeResult mountTape(const char* path, bool& direct, uint16_t& entry, uint16_t& stack) {
    if (machine800Selected && !mz800RomLoaded) return TapeResult::Invalid;
    ejectTape();
    const FRESULT r = f_open(&tapeFile, path, FA_READ);
    if (r == FR_NO_FILE || r == FR_NO_PATH) return TapeResult::Missing;
    if (r != FR_OK) return TapeResult::IoError;
    const auto size = f_size(&tapeFile);
    if (!size || size > UINT32_MAX) {
        f_close(&tapeFile);
        return TapeResult::Invalid;
    }
    const auto mounted = machine->tape().insertFile(&tapeFile, tapeReadAt, uint32_t(size));
    if (mounted != mz700::Tape::Mount::Ok) {
        f_close(&tapeFile);
        return mounted == mz700::Tape::Mount::Invalid ? TapeResult::Invalid
                                                       : TapeResult::IoError;
    }
    tapeFileOpen = true;
    std::strcpy(mountedTape, path);
    mz700::Tape::Program program{};
    direct = mz700::Tape::directProgram(machine->tape().firstHeader(), program);
    if (direct) {
        if (!machine->bootTape(entry, stack)) {
            direct = false;
            if (!machine800Selected) {
                ejectTape();
                return TapeResult::NotExecutable;
            }
            // MZ-800: direct launch is not implemented yet; keep the tape
            // mounted and boot the monitor so it can be loaded with "L".
        }
    }
    if (direct) {
        cpu->start(entry, stack);
        running = true;
    } else {
        machine->powerOn(); // keep tape mounted; start at monitor IPL
        cpu->reset();
        running = true;
        romReady = true;
    }
    return TapeResult::Ok;
}

void openBrowser(const char* status) {
    browserOpen = true;
    machine->releaseKeys();
    const char* problem = scanDirectory(browser);
    browserStatus = problem ? problem : status;
    renderPending = true;
}

void closeBrowser() {
    browserOpen = false;
    suppressGuest = true;
    machine->releaseKeys();
    machine->invalidateVideo();
    renderPending = true;
}

void resetGuest() {
    machine->powerOn();
    cpu->reset();
    running = machine800Selected ? mz800RomLoaded : true;
    romReady = running;
    browserOpen = false;
    romMenuOpen = romPickOpen = machineMenuOpen = false;
    suppressGuest = true;
    machine->releaseKeys();
    machine->invalidateVideo();
    renderPending = true;
}

constexpr uint32_t UI_UP = 1u << 0, UI_DOWN = 1u << 1, UI_PGUP = 1u << 2,
    UI_PGDN = 1u << 3, UI_ENTER = 1u << 4, UI_ESC = 1u << 5,
    UI_BS = 1u << 6, UI_F10 = 1u << 7, UI_F12 = 1u << 8, UI_F9 = 1u << 9,
    UI_F8 = 1u << 10;

void openMachineMenu(const char* status) {
    machineMenuOpen = true;
    machineMenuSel = machine800Selected ? 1u : 0u;
    machineStatus[0] = '\0';
    if (status) {
        std::strncpy(machineStatus, status, sizeof machineStatus - 1);
        machineStatus[sizeof machineStatus - 1] = '\0';
    }
    machine->releaseKeys();
    renderPending = true;
}

void closeMachineMenu() {
    machineMenuOpen = false;
    machineStatus[0] = '\0';
    suppressGuest = true;
    machine->releaseKeys();
    machine->invalidateVideo();
    renderPending = true;
}

void applyMachineSelection() {
    const bool want800 = machineMenuSel == 1;
    if (want800 && !Mz800Supported) {
        closeMachineMenu();
        return;
    }
    if (want800 && !mz800RomLoaded) {
        std::strcpy(machineStatus, "MZ-800 cannot start without its ROM");
        renderPending = true;
        return;
    }
    // MZ-800 may have been selected without a ROM that is there by now.
    if (want800 == machine800Selected && running) {
        closeMachineMenu();
        return;
    }
    machine800Selected = want800;
    saveMachineConfig();
    machine->releaseKeys();
    // Reboot so core 1 initialises the video drivers for the palette of the
    // selected machine (8 legacy BRG colours vs 16 IGRB colours).
    watchdog_reboot(0, 0, 0);
    while (true) tight_loop_contents();
}

void handleMachineMenu(uint32_t edges) {
    if (edges & UI_UP) {
        if (machineMenuSel) --machineMenuSel;
    }
    if (edges & UI_DOWN) {
        if (Mz800Supported && machineMenuSel < 1) ++machineMenuSel;
    }
    if (edges & UI_ENTER) {
        applyMachineSelection();
        return;
    }
    if (edges) renderPending = true;
}

uint32_t uiKeys() {
    uint32_t k = 0;
    if (held(0x52)) k |= UI_UP;
    if (held(0x51)) k |= UI_DOWN;
    if (held(0x4b)) k |= UI_PGUP;
    if (held(0x4e)) k |= UI_PGDN;
    if (held(0x28)) k |= UI_ENTER;
    if (held(0x29)) k |= UI_ESC;
    if (held(0x2a)) k |= UI_BS;
    if (held(0x41)) k |= UI_F8;
    if (held(0x42)) k |= UI_F9;
    if (held(0x43)) k |= UI_F10;
    if (held(0x45)) k |= UI_F12;
    return k;
}

void activateSelected() {
    if (machine800Selected && !mz800RomLoaded) {
        browserStatus = "MZ-800 ROM missing: /mz800/mz800.rom";
        renderPending = true;
        return;
    }
    if (browser.selected >= browser.count) return;
    const auto& e = browser.entries[browser.selected];
    if (e.directory) {
        if (browser.enter(e.name)) {
            const char* problem = scanDirectory(browser);
            browserStatus = problem ? problem : "";
        }
        renderPending = true;
        return;
    }
    char path[mz700::TapeBrowser::PathCapacity];
    if (!browser.selectedFilePath(path)) return;
    bool direct = false;
    uint16_t entry = 0, stack = 0;
    const auto result = mountTape(path, direct, entry, stack);
    if (result != TapeResult::Ok) {
        browserStatus = result == TapeResult::Missing ? "File not found"
            : result == TapeResult::Invalid ? "Invalid MZT/MZF"
            : result == TapeResult::NotExecutable ? "Not a machine-code tape"
            : "SD read error";
        ejectTape();
        renderPending = true;
        return;
    }
    browserOpen = false;
    suppressGuest = true;
    machine->releaseKeys();
    machine->invalidateVideo();
    renderPending = true;
}

// Up, Down, PgUp, PgDn and the parent directory, the same in both browsers.
// Returns true if the entries have to be read again.
bool browserMove(mz700::TapeBrowser& b, uint32_t edges) {
    if (edges & UI_BS) return b.parent();
    if (edges & UI_PGUP) {
        if (b.prevPage()) return true;
        b.selected = 0;
    } else if (edges & UI_PGDN) {
        if (b.nextPage()) return true;
        if (b.count) b.selected = b.count - 1;
    } else if (edges & UI_UP) {
        if (b.selected) --b.selected;
        else if (b.prevPage()) {
            b.selected = mz700::TapeBrowser::Rows - 1;
            return true;
        }
    } else if (edges & UI_DOWN) {
        if (b.selected + 1 < b.count) ++b.selected;
        else return b.nextPage();
    }
    return false;
}

void handleBrowser(uint32_t edges) {
    if (browserMove(browser, edges)) {
        const char* problem = scanDirectory(browser);
        browserStatus = problem ? problem : "";
    }
    if (edges & UI_ENTER) {
        activateSelected();
        return;
    }
    if (edges) renderPending = true;
}

void finishRomMenu(bool apply) {
    const bool doApply = apply || romDirty;
    romMenuOpen = false;
    romPickOpen = false;
    romDirty = false;
    romStatus[0] = '\0';
    if (doApply) {
        saveRomConfig();
        browserOpen = false;
        suppressGuest = true;
        machine->releaseKeys();
        applyActiveRoms();
    } else if (!browserOpen) {
        suppressGuest = true;
        machine->releaseKeys();
        machine->invalidateVideo();
    }
    renderPending = true;
}

void openRomPicker(bool ipl) {
    romPickIpl = ipl;
    romBrowser.romMode = true;
    copyPath(romBrowser.path, "0:/mz700");
    romBrowser.first = romBrowser.selected = 0;
    romPickOpen = true;
    romStatus[0] = '\0';
    if (const char* problem = scanDirectory(romBrowser)) std::strcpy(romStatus, problem);
    renderPending = true;
}

void activateRomSelected() {
    if (romBrowser.selected >= romBrowser.count) return;
    const auto& e = romBrowser.entries[romBrowser.selected];
    if (e.directory) {
        if (romBrowser.enter(e.name)) {
            if (const char* problem = scanDirectory(romBrowser)) std::strcpy(romStatus, problem);
        }
        renderPending = true;
        return;
    }
    char path[mz700::TapeBrowser::PathCapacity];
    if (!romBrowser.selectedFilePath(path)) return;
    uint8_t* dst = romPickIpl ? ipl : cgrom;
    if (!readRom(path, dst, sizeof ipl)) {
        std::strcpy(romStatus, "ROM file must be exactly 4096 bytes");
        renderPending = true;
        return;
    }
    if (romPickIpl) {
        iplFromSd = true;
        copyPath(iplSdPath, path);
        std::strcpy(romStatus, "IPL ROM loaded from SD");
    } else {
        cgromFromSd = true;
        copyPath(cgromSdPath, path);
        std::strcpy(romStatus, "CGROM loaded from SD");
    }
    romDirty = true;
    romPickOpen = false;
    renderPending = true;
}

void handleRomPicker(uint32_t edges) {
    if (browserMove(romBrowser, edges)) {
        if (const char* problem = scanDirectory(romBrowser)) std::strcpy(romStatus, problem);
    }
    if (edges & UI_ENTER) {
        activateRomSelected();
        return;
    }
    if (edges) renderPending = true;
}

void handleRomMenu(uint32_t edges) {
    if (edges & UI_UP) {
        if (romMenuSel) --romMenuSel;
    }
    if (edges & UI_DOWN) {
        if (romMenuSel + 1 < RomMenuItemCount) ++romMenuSel;
    }
    if (edges & UI_ENTER) {
        switch (romMenuSel) {
        case 0:
            openRomPicker(true);
            return;
        case 1:
            openRomPicker(false);
            return;
        case 2:
            iplFromSd = false;
            iplSdPath[0] = '\0';
            romDirty = true;
            std::strcpy(romStatus, "IPL: embedded ROM");
            break;
        case 3:
            cgromFromSd = false;
            cgromSdPath[0] = '\0';
            romDirty = true;
            std::strcpy(romStatus, "CGROM: embedded ROM");
            break;
        case 4:
            iplFromSd = cgromFromSd = false;
            iplSdPath[0] = cgromSdPath[0] = '\0';
            romDirty = true;
            std::strcpy(romStatus, "Both ROMs: embedded");
            break;
        case 5:
            finishRomMenu(true);
            return;
        case 6:
            finishRomMenu(false);
            return;
        }
    }
    if (edges) renderPending = true;
}

void inputTick() {
    tuh_task();
    ps2.tick();
    // Ctrl+Alt+Del (C+A+D): full firmware reboot, same as other MURR firmwares.
    const bool ctrl = held(0xe0) || held(0xe4);
    const bool alt = held(0xe2) || held(0xe6);
    if (ctrl && alt && held(0x4c)) {
        machine->releaseKeys();
        watchdog_reboot(0, 0, 0);
        while (true) tight_loop_contents();
    }
    const uint32_t keys = uiKeys();
    const uint32_t edges = keys & ~oldUiKeys;
    oldUiKeys = keys;
    const bool f8 = (edges & UI_F8) != 0;
    const bool f9 = (edges & UI_F9) != 0;
    const bool f10 = (edges & UI_F10) != 0;
    const bool f12 = (edges & UI_F12) != 0;
    const bool esc = (edges & UI_ESC) != 0;

    if (f12) {
        if (romReady) resetGuest();
        return;
    }
    if (f8) {
        if (machineMenuOpen) {
            closeMachineMenu();
        } else {
            browserOpen = romMenuOpen = romPickOpen = false;
            // The ROM may have been copied to the card after the start.
            if (Mz800Supported && !mz800RomLoaded) {
                if (!sdAlive()) mountSd();
                loadMz800Rom();
            }
            openMachineMenu("");
        }
        return;
    }
    if (machineMenuOpen) {
        if (esc) closeMachineMenu();
        else handleMachineMenu(edges);
        return;
    }
    if (f9) {
        if (machine800Selected) return; // MZ-800 ROM is fixed: /mz800/mz800.rom
        if (romPickOpen) {
            romPickOpen = false;
            renderPending = true;
        } else if (romMenuOpen) {
            finishRomMenu(false);
        } else {
            romMenuOpen = true;
            romMenuSel = 0;
            romDirty = false;
            romStatus[0] = '\0';
            machine->releaseKeys();
            renderPending = true;
        }
        return;
    }
    if (romPickOpen) {
        if (esc) {
            romPickOpen = false;
            renderPending = true;
        } else {
            handleRomPicker(edges);
        }
        return;
    }
    if (romMenuOpen) {
        if (esc || f10) finishRomMenu(false);
        else handleRomMenu(edges);
        return;
    }
    if (f10) {
        // With no card F10 looks for one again instead of closing.
        if (browserOpen && sdReady) closeBrowser();
        else openBrowser("");
        return;
    }
    if (browserOpen) {
        if (esc) closeBrowser();
        else handleBrowser(edges);
        return;
    }
    if (suppressGuest) {
        machine->releaseKeys();
        if (!anyGuestHeld()) suppressGuest = false;
        return;
    }
    if (running) mz::applyInput(*machine, ps2Report, usbReport, machine800Selected);
}

// ---------------------------------------------------------------------------
// Audio output: PWM on the board's PWM pins or I2S on AUDIO_DATA/CLOCK pins.
// Murmulator boards can carry either an I2S DAC module or the PWM RC filter;
// the link is probed at boot (see pico-spec testPins). Pico-PC has only PWM,
// Pimoroni Pico DV has an on-board I2S DAC only, so those boards force the
// corresponding output via AUDIO_FORCE_PWM / AUDIO_FORCE_I2S.
// ---------------------------------------------------------------------------
constexpr unsigned AudioRate = 48000;
constexpr unsigned AudioRingSize = 1024;
constexpr unsigned AudioRingMask = AudioRingSize - 1;
constexpr uint16_t AudioPwmMax = 4095;

static volatile int16_t audioRing[AudioRingSize];
static volatile uint32_t audioHead = 0, audioTail = 0;
static int16_t audioLast = 0;
static uint32_t audioUnderrun = 0;
static int32_t audioPwmErr = 0;
static int32_t audioPeriodErr = 0;
static int audioPeriod = 20;
static bool audioReady = false;
static bool audioI2sMode = false;
static repeating_timer_t audioTimer;
static i2s_config_t audioI2s;

static int audioTest0000(uint32_t pin0, uint32_t pin1, int res) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_OUT);
    sleep_ms(33);
    gpio_put(pin0, 1);
    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_down(pin1);
    sleep_ms(33);
    if (gpio_get(pin1)) res |= (1 << 5) | 1;
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    return res;
}

static int audioTest0101(uint32_t pin0, uint32_t pin1, int res) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_OUT);
    sleep_ms(33);
    gpio_put(pin0, 1);
    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_down(pin1);
    sleep_ms(33);
    if (gpio_get(pin1)) res |= (1 << 5) | 1;
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    return res;
}

static int audioTest1111(uint32_t pin0, uint32_t pin1, int res) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_OUT);
    sleep_ms(33);
    gpio_put(pin0, 0);
    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_up(pin1);
    sleep_ms(33);
    if (!gpio_get(pin1)) res |= 1;
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    return res;
}

// Returns a bitmask describing what is connected between pin0 and pin1:
// bits 4/2 = HIGH under pull-down (back-fed by external circuitry),
// bits 3/1 = HIGH under pull-up, bit 0 = active connection detected.
static int audioTestPins(uint32_t pin0, uint32_t pin1) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_IN);
    gpio_pull_down(pin0);
    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_down(pin1);
    sleep_ms(33);
    const int pin0vPD = gpio_get(pin0);
    const int pin1vPD = gpio_get(pin1);
    gpio_deinit(pin0);
    gpio_deinit(pin1);

    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_IN);
    gpio_pull_up(pin0);
    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_up(pin1);
    sleep_ms(33);
    const int pin0vPU = gpio_get(pin0);
    const int pin1vPU = gpio_get(pin1);
    gpio_deinit(pin0);
    gpio_deinit(pin1);

    int res = (pin0vPD << 4) | (pin0vPU << 3) |
              (pin1vPD << 2) | (pin1vPU << 1);

    if (pin0vPD == 1) {
        if (pin0vPU == 1) {
            if (pin1vPD == 1 && pin1vPU == 1)
                return audioTest1111(pin0, pin1, res);
            return res;
        }
        if (pin1vPD == 1 && pin1vPU == 0)
            return res | (1 << 5) | 1;
        return res;
    }
    if (pin0vPU == 1) {
        if (pin1vPD == 0 && pin1vPU == 1)
            return audioTest0101(pin0, pin1, res);
        return res;
    }
    if (pin1vPD == 0 && pin1vPU == 0)
        return audioTest0000(pin0, pin1, res);
    return res;
}

static bool audioProbeI2s(void) {
#if defined(AUDIO_FORCE_PWM)
    return false;
#elif defined(AUDIO_FORCE_I2S)
    return true;
#else
    // Drain residual charge from the PWM RC filter before probing; otherwise
    // a warm restart can read HIGH and falsely select I2S.
    gpio_init(AUDIO_DATA_PIN);
    gpio_set_dir(AUDIO_DATA_PIN, GPIO_OUT);
    gpio_put(AUDIO_DATA_PIN, 0);
    gpio_init(AUDIO_CLOCK_PIN);
    gpio_set_dir(AUDIO_CLOCK_PIN, GPIO_OUT);
    gpio_put(AUDIO_CLOCK_PIN, 0);
    sleep_ms(50);
    gpio_deinit(AUDIO_DATA_PIN);
    gpio_deinit(AUDIO_CLOCK_PIN);

    int code = audioTestPins(AUDIO_DATA_PIN, AUDIO_CLOCK_PIN);
    // HIGH under pull-down means external circuitry is back-feeding the pin;
    // that is not a floating I2S module.
    if (code & 0b10100) code = 0;
    return code != 0;
#endif
}

static bool audioStartI2s(void) {
    std::memset(&audioI2s, 0, sizeof audioI2s);
    audioI2s.sample_freq = AudioRate;
    audioI2s.channel_count = 2;
    audioI2s.data_pin = AUDIO_DATA_PIN;
    audioI2s.clock_pin_base = AUDIO_CLOCK_PIN;
    audioI2s.pio = pio1;
    audioI2s.volume = 0;
    audioI2s.dma_trans_count = 0;
    if (!i2s_init(&audioI2s)) return false;
    // Prefill the TX FIFO with silence so the I2S clocks start cleanly.
    for (unsigned i = 0; i < 8; ++i) {
        if (pio_sm_is_tx_fifo_full(audioI2s.pio, audioI2s.sm)) break;
        pio_sm_put(audioI2s.pio, audioI2s.sm, 0);
    }
    return true;
}

static void audioStartPwm(void) {
    pwm_config config = pwm_get_default_config();
    pwm_config_set_clkdiv(&config, 1.0f);
    pwm_config_set_wrap(&config, AudioPwmMax);
    gpio_set_function(PWM_PIN0, GPIO_FUNC_PWM);
    gpio_set_function(PWM_PIN1, GPIO_FUNC_PWM);
    const uint slice0 = pwm_gpio_to_slice_num(PWM_PIN0);
    const uint slice1 = pwm_gpio_to_slice_num(PWM_PIN1);
    pwm_init(slice0, &config, true);
    if (slice1 != slice0) pwm_init(slice1, &config, true);
    pwm_set_gpio_level(PWM_PIN0, 2048);
    pwm_set_gpio_level(PWM_PIN1, 2048);
}

static void __not_in_flash_func(audioWritePwm)(int16_t sample) {
    int32_t x = int32_t(sample) + 32768 + audioPwmErr;
    if (x < 0) x = 0;
    else if (x > 65535) x = 65535;
    const uint16_t out = uint16_t(x >> 4);
    audioPwmErr = x - (int32_t(out) << 4);
    pwm_set_gpio_level(PWM_PIN0, out);
    pwm_set_gpio_level(PWM_PIN1, out);
}

static bool __not_in_flash_func(audioTimerCallback)(repeating_timer_t* rt) {
    // Timer periods are whole microseconds; spread the 20.833 us sample
    // period as 20/21 us so the average rate is exactly 48 kHz.
    audioPeriodErr += 1000000 - audioPeriod * int32_t(AudioRate);
    if (audioPeriodErr >= int32_t(AudioRate)) {
        audioPeriodErr -= int32_t(AudioRate);
        rt->delay_us = -(audioPeriod + 1);
    } else {
        rt->delay_us = -audioPeriod;
    }

    int16_t sample = 0;
    if (audioTail != audioHead) {
        sample = audioRing[audioTail];
        audioTail = (audioTail + 1u) & AudioRingMask;
        audioUnderrun = 0;
    } else if (audioUnderrun < 64) {
        // Hold the last sample briefly across scheduling jitter, then go
        // silent when the machine/menu stops producing samples.
        ++audioUnderrun;
        sample = audioLast;
    }
    audioLast = sample;

    if (audioI2sMode) {
        if (!pio_sm_is_tx_fifo_full(audioI2s.pio, audioI2s.sm)) {
            const uint32_t frame =
                (uint32_t(uint16_t(sample)) << 16) | uint16_t(sample);
            pio_sm_put(audioI2s.pio, audioI2s.sm, frame);
        }
    } else {
        audioWritePwm(sample);
    }
    return true;
}

static void __not_in_flash_func(audioSinkSample)(int16_t sample) {
    if (audioReady) {
        const uint32_t next = (audioHead + 1u) & AudioRingMask;
        if (next != audioTail) {
            audioRing[audioHead] = sample;
            __dmb();
            audioHead = next;
        }
    }
#ifdef MZ_HDMI_AUDIO
    mz_hdmi_push_audio_sample(sample);
#endif
}

static void startAudio(void) {
    audioI2sMode = false;
    if (audioProbeI2s() && audioStartI2s()) {
        audioI2sMode = true;
    } else {
        audioStartPwm();
    }

    audioHead = audioTail = 0;
    audioLast = 0;
    audioUnderrun = 0;
    audioPwmErr = 0;
    audioPeriod = int(1000000u / AudioRate);
    audioPeriodErr = 0;
    if (add_repeating_timer_us(-audioPeriod, audioTimerCallback, nullptr, &audioTimer))
        audioReady = true;
}

} // namespace

extern "C" const uint8_t* __not_in_flash_func(mz_video_acquire_frame)(void) {
#if PICO_RP2040
    return &frames[0][0][0];
#else
    uint8_t next;
    if (queue_try_remove(&readyFrames, &next)) {
        const uint8_t previous = frontFrame;
        frontFrame = next;
        queue_add_blocking(&freeFrames, &previous);
    }
    return &frames[frontFrame][0][0];
#endif
}

extern "C" void tuh_hid_mount_cb(uint8_t dev, uint8_t instance,
                                  const uint8_t*, uint16_t) {
    if (!usbDev && tuh_hid_interface_protocol(dev, instance) == HID_ITF_PROTOCOL_KEYBOARD) {
        usbDev = dev;
        usbInstance = instance;
        tuh_hid_receive_report(dev, instance);
    }
}
extern "C" void tuh_hid_umount_cb(uint8_t dev, uint8_t instance) {
    if (dev == usbDev && instance == usbInstance) {
        usbDev = 0;
        usbReport = {};
    }
}
extern "C" void tuh_hid_report_received_cb(uint8_t dev, uint8_t instance,
                                            const uint8_t* data, uint16_t len) {
    if (dev != usbDev || instance != usbInstance) return;
    if (len == sizeof(hid_keyboard_report_t)) {
        hid_keyboard_report_t report;
        std::memcpy(&report, data, sizeof report);
        setReport(usbReport, report);
    }
    tuh_hid_receive_report(dev, instance);
}

int main() {
#if !PICO_RP2040
    vreg_disable_voltage_limit();
    vreg_set_voltage(VREG_VOLTAGE_1_50);
    sleep_ms(33);
    setFlashTiming(CPU_MHZ);
    set_sys_clock_khz(CPU_MHZ * 1000u, true);
#else
    hw_set_bits(&vreg_and_chip_reset_hw->vreg,
                VREG_AND_CHIP_RESET_VREG_VSEL_BITS);
    sleep_ms(10);
    set_sys_clock_khz(CPU_MHZ * 1000u, true);
#endif
    ps2.init_gpio();
    tuh_init(BOARD_TUH_RHPORT);
    romBrowser.romMode = true;

    // Mount SD and read the machine selection before core 1 starts: the
    // video driver builds its colour lookup table during graphics_init()
    // and must know whether frames carry 8 legacy MZ-700 colours or 16
    // MZ-800 IGRB palette indices.
    const char* romProblem = nullptr;
    const char* romProblem800 = nullptr;
    if (mountSd()) {
        loadMachineConfig();
        romProblem = loadRomConfig();
        romProblem800 = loadMz800Rom();
    } else {
        iplFromSd = cgromFromSd = false;
        mz800RomLoaded = false;
        std::strcpy(mz800RomStatus, "SD card not mounted");
    }
    mz_video_palette16 = machine800Selected;

#if !PICO_RP2040
    queue_init(&freeFrames, sizeof(uint8_t), 1);
    queue_init(&readyFrames, sizeof(uint8_t), 1);
    const uint8_t back = 1;
    queue_add_blocking(&freeFrames, &back);
#endif
    multicore_launch_core1(videoCore);
    multicore_fifo_pop_blocking();

    startAudio();
    machine700.setAudioSink(audioSinkSample);
#if !PICO_RP2040
    machine800.setAudioSink(audioSinkSample);
#endif

    // Built-in MZ-700 ROMs are always present; SD overrides (saved in
    // rom.cfg or dropped in as /mz700/ipl.rom + cgrom.rom) are applied when
    // available.  The MZ-800 monitor/CGROM dump is always loaded from SD.
    applyActiveRoms();
    if (machine800Selected) {
        if (!mz800RomLoaded) {
            openMachineMenu("");
            (void)romProblem800;
        } else {
            openBrowser("");
        }
    } else if (sdReady) {
        openBrowser(romProblem ? romProblem
            : Mz800Supported ? "Enter: run, Esc: monitor, F8: MZ-800"
                             : "Enter: run, Esc: monitor, F9: ROMs");
    } else {
        browserOpen = false;
        suppressGuest = true;
    }
    renderPending = true;

    uint32_t tickRemainder = 0;
    uint64_t deadline = time_us_64();
    while (true) {
        inputTick();

        if (running && !uiOpen() && romReady) {
            // CpuHz is not a multiple of 1000: carry the remainder, otherwise
            // the guest falls behind and the 48 kHz sound loses samples.
            tickRemainder += mz::CpuHz % 1000u;
            uint32_t budget = mz::CpuHz / 1000u + tickRemainder / 1000u;
            tickRemainder %= 1000u;
            while (budget) {
                const unsigned slice = budget > mz::LineTicks ? mz::LineTicks : budget;
                cpu->run(slice);
                budget -= slice;
                if (machine->takeFrame()) {
                    if (render()) renderPending = false;
                }
            }
        }
        // The menus are drawn only when something has changed in them: RP2040
        // shows the very buffer that is being drawn.
        if (renderPending && render()) renderPending = false;

        deadline += 1000;
        const uint64_t after = time_us_64();
        if (after < deadline) sleep_us(deadline - after);
        else if (after - deadline > 2000) deadline = after;
    }
}

