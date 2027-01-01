// SPDX-License-Identifier: GPL-3.0-or-later
// Sharp MZ-700 firmware boot/menu/platform loop for RP2040 and RP2350.
#include <cstring>
#include <pico/stdlib.h>
#include <pico/multicore.h>
#include <pico/util/queue.h>
#include <hardware/clocks.h>
#include <hardware/vreg.h>
#include <hardware/watchdog.h>
#if !PICO_RP2040
#include <hardware/regs/qmi.h>
#include <hardware/structs/qmi.h>
#include <hardware/regs/sysinfo.h>
#endif
#include "ff.h"
#include "graphics.h"
#include "ps2kbd_mrmltr.h"
#include "mz700/Cpu.h"
#include "mz700/Machine.h"
#include "MzInput.h"
#include "MzPackedVideo.h"
#include "MzTapeBrowser.h"
#include "font8x8.h"
#ifdef HDMI_DVI
#include "hdmi-dvi.h"
#endif

namespace {
using mz700::Machine;
using mz700::InputReport;

static Machine machine;
static mz700::Cpu cpu(machine);
static FATFS fs;
static uint8_t ipl[Machine::RomSize], cgrom[Machine::RomSize];
static FIL tapeFile;
static bool tapeFileOpen = false;
static char mountedTape[mz700::TapeBrowser::PathCapacity]{};
static_assert(Machine::Height == MZ_VIDEO_HEIGHT, "MZ-700 video height mismatch");
static_assert(Machine::Width / 2 == MZ_VIDEO_STRIDE, "MZ-700 video stride mismatch");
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
static bool retryRequested = true;
static mz700::TapeBrowser browser;
static const char* browserStatus = "";
static uint32_t oldUiKeys = 0;
static char errorLine1[79] = "MZ-700: SD card / ROM error";
static char errorLine2[79] = "Need /mz700/ipl.rom and cgrom.rom (4096 bytes); F10: retry";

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
    hdmi_dvi_core_loop();
}

bool held(uint8_t code) { return ps2Report.has(code) || usbReport.has(code); }
bool anyGuestHeld() {
    if (ps2Report.modifiers || usbReport.modifiers) return true;
    for (auto k : ps2Report.keys) if (k) return true;
    for (auto k : usbReport.keys) if (k) return true;
    return false;
}

void messageText(uint8_t slot, unsigned y, uint8_t color, const char* text) {
    for (unsigned x = 16; *text && x + 8 <= MZ_VIDEO_WIDTH; x += 8, ++text) {
        const uint8_t* glyph = font_8x8 + static_cast<uint8_t>(*text) * 8;
        for (unsigned j = 0; j < 8; ++j) {
            for (unsigned k = 0; k < 8; ++k) {
                if (glyph[j] & (1u << k)) {
                    auto& b = frames[slot][y + j][(x + k) / 2];
                    b |= uint8_t(color << (((x + k) & 1u) * 4));
                }
            }
        }
    }
}

void browserText(uint8_t slot, unsigned y, uint8_t color,
                 const char* prefix, const char* name) {
    char line[79];
    unsigned n = 0;
    while (*prefix && n < sizeof line - 1) line[n++] = *prefix++;
    size_t room = sizeof line - 1 - n;
    size_t len = std::strlen(name);
    if (len > room && room >= 3) {
        const size_t head = (room - 3) / 2;
        for (size_t i = 0; i < head && n < sizeof line - 1; ++i) {
            unsigned char c = name[i];
            line[n++] = (c >= 32 && c <= 126) ? char(c) : '?';
        }
        line[n++] = '.'; line[n++] = '.'; line[n++] = '.';
        name += len - (room - 3 - head);
    }
    for (; *name && n < sizeof line - 1; ++name) {
        unsigned char c = *name;
        line[n++] = (c >= 32 && c <= 126) ? char(c) : '?';
    }
    line[n] = '\0';
    messageText(slot, y, color, line);
}

bool readRom(const char* path, uint8_t* dst) {
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return false;
    UINT n = 0;
    const bool ok = f_size(&f) == Machine::RomSize &&
        f_read(&f, dst, Machine::RomSize, &n) == FR_OK && n == Machine::RomSize;
    f_close(&f);
    return ok;
}

bool readBrowserPage() {
    DIR dir;
    FILINFO info;
    for (;;) {
        browser.beginScan();
        FRESULT r = f_opendir(&dir, browser.path);
        if (r != FR_OK) {
            browser.endScan();
            return false;
        }
        while ((r = f_readdir(&dir, &info)) == FR_OK && info.fname[0]) {
            if (info.fattrib & (AM_HID | AM_SYS)) continue;
            if (!browser.offer(info.fname, (info.fattrib & AM_DIR) != 0)) break;
        }
        const FRESULT closeResult = f_closedir(&dir);
        if (r != FR_OK || closeResult != FR_OK) {
            browser.beginScan();
            browser.endScan();
            return false;
        }
        if (!browser.count && browser.first) {
            browser.first = browser.selected = 0;
            continue;
        }
        browser.endScan();
        return true;
    }
}

void drawBrowser(uint8_t slot) {
    std::memset(frames[slot], 0, sizeof frames[slot]);
    browserText(slot, 8, 7, "Dir: ", browser.path + 3);
    browserText(slot, 16, 6, "Tape: ", mountedTape[0] ? mountedTape + 3 : "(empty)");
    char page[79];
    unsigned p = 0;
    const char* title = "MZ-700 MEDIA  Page ";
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
    browserText(slot, 184, 6, "", browserStatus);
    messageText(slot, 192, 7, "Up/Down PgUp/PgDn  Enter: open/run  Bksp: parent  Esc/F10: monitor");
}

void render() {
#if PICO_RP2040
    const uint8_t slot = 0;
#else
    uint8_t slot;
    if (!queue_try_remove(&freeFrames, &slot)) return;
#endif
    if (browserOpen) {
        drawBrowser(slot);
    } else if (!romReady) {
        std::memset(frames[slot], 0, sizeof frames[slot]);
        messageText(slot, 72, 7, errorLine1);
        messageText(slot, 88, 4, errorLine2);
        messageText(slot, 192, 7, "F10: retry SD/ROM");
    } else {
        for (unsigned y = 0; y < Machine::Height; ++y) {
            if (machine.takeVideoDirty(y, slot))
                machine.renderPackedLine(y, frames[slot][y]);
        }
    }
#if !PICO_RP2040
    queue_add_blocking(&readyFrames, &slot);
#endif
}

bool tapeReadAt(void* context, uint32_t offset, uint8_t* dst, unsigned size) {
    auto* f = static_cast<FIL*>(context);
    UINT n = 0;
    return f_lseek(f, offset) == FR_OK && f_read(f, dst, size, &n) == FR_OK && n == size;
}

void ejectTape() {
    machine.tape().eject();
    if (tapeFileOpen) {
        f_close(&tapeFile);
        tapeFileOpen = false;
    }
    mountedTape[0] = '\0';
}

enum class TapeResult { Ok, Missing, Invalid, IoError, NotExecutable };

TapeResult mountTape(const char* path, bool& direct, uint16_t& entry, uint16_t& stack) {
    ejectTape();
    const FRESULT r = f_open(&tapeFile, path, FA_READ);
    if (r == FR_NO_FILE || r == FR_NO_PATH) return TapeResult::Missing;
    if (r != FR_OK) return TapeResult::IoError;
    const auto size = f_size(&tapeFile);
    if (!size || size > UINT32_MAX) {
        f_close(&tapeFile);
        return TapeResult::Invalid;
    }
    const auto mounted = machine.tape().insertFile(&tapeFile, tapeReadAt, uint32_t(size));
    if (mounted != mz700::Tape::Mount::Ok) {
        f_close(&tapeFile);
        return mounted == mz700::Tape::Mount::Invalid ? TapeResult::Invalid
                                                       : TapeResult::IoError;
    }
    tapeFileOpen = true;
    std::strcpy(mountedTape, path);
    mz700::Tape::Program program{};
    direct = mz700::Tape::directProgram(machine.tape().firstHeader(), program);
    if (direct) {
        if (!machine.bootTape(entry, stack)) {
            direct = false;
            ejectTape();
            return TapeResult::NotExecutable;
        }
        cpu.start(entry, stack);
        running = true;
    } else {
        machine.powerOn(); // keep tape mounted; start at monitor IPL
        cpu.reset();
        running = true;
    }
    return TapeResult::Ok;
}

void openBrowser(const char* status) {
    browserOpen = true;
    machine.releaseKeys();
    browserStatus = readBrowserPage() ? status : "Cannot read directory; Backspace/F10";
    renderPending = true;
}

void closeBrowser() {
    browserOpen = false;
    suppressGuest = true;
    machine.releaseKeys();
    machine.invalidateVideo();
    renderPending = true;
}

void resetGuest() {
    machine.powerOn();
    cpu.reset();
    running = true;
    browserOpen = false;
    suppressGuest = true;
    machine.releaseKeys();
    machine.invalidateVideo();
    renderPending = true;
}

constexpr uint32_t UI_UP = 1u << 0, UI_DOWN = 1u << 1, UI_PGUP = 1u << 2,
    UI_PGDN = 1u << 3, UI_ENTER = 1u << 4, UI_ESC = 1u << 5,
    UI_BS = 1u << 6, UI_F10 = 1u << 7, UI_F12 = 1u << 8;

uint32_t uiKeys() {
    uint32_t k = 0;
    if (held(0x52)) k |= UI_UP;
    if (held(0x51)) k |= UI_DOWN;
    if (held(0x4b)) k |= UI_PGUP;
    if (held(0x4e)) k |= UI_PGDN;
    if (held(0x28)) k |= UI_ENTER;
    if (held(0x29)) k |= UI_ESC;
    if (held(0x2a)) k |= UI_BS;
    if (held(0x43)) k |= UI_F10;
    if (held(0x45)) k |= UI_F12;
    return k;
}

void activateSelected() {
    if (browser.selected >= browser.count) return;
    const auto& e = browser.entries[browser.selected];
    if (e.directory) {
        if (browser.enter(e.name)) {
            browserStatus = readBrowserPage() ? "" : "Cannot read directory";
        }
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
        return;
    }
    browserOpen = false;
    suppressGuest = true;
    machine.releaseKeys();
    machine.invalidateVideo();
    renderPending = true;
}

void handleBrowser(uint32_t edges) {
    const unsigned oldSel = browser.selected;
    if (edges & UI_UP) {
        if (browser.selected) --browser.selected;
    }
    if (edges & UI_DOWN) {
        if (browser.selected + 1 < browser.count) ++browser.selected;
        else if (browser.more) browser.nextPage();
    }
    if (edges & UI_PGUP) {
        if (!browser.prevPage()) browser.selected = 0;
    }
    if (edges & UI_PGDN) {
        if (browser.nextPage()) {}
        else if (browser.count) browser.selected = browser.count - 1;
    }
    if (edges & UI_BS) {
        if (browser.parent()) {
            browserStatus = readBrowserPage() ? "" : "Cannot read directory";
        }
    }
    if (edges & UI_ENTER) {
        activateSelected();
        return;
    }
    if (oldSel != browser.selected) renderPending = true;
    else if (edges) renderPending = true;
}

void inputTick() {
    tuh_task();
    ps2.tick();
    const uint32_t keys = uiKeys();
    const uint32_t edges = keys & ~oldUiKeys;
    oldUiKeys = keys;
    const bool f10 = (edges & UI_F10) != 0;
    const bool f12 = (edges & UI_F12) != 0;
    const bool esc = (edges & UI_ESC) != 0;

    if (f12) {
        if (romReady) resetGuest();
        return;
    }
    if (!romReady) {
        if (f10) retryRequested = true;
        return;
    }
    if (f10) {
        if (browserOpen) closeBrowser();
        else openBrowser("");
        return;
    }
    if (browserOpen) {
        if (esc) closeBrowser();
        else handleBrowser(edges);
        return;
    }
    if (suppressGuest) {
        machine.releaseKeys();
        if (!anyGuestHeld()) suppressGuest = false;
        return;
    }
    if (running) mz700::applyInput(machine, ps2Report, usbReport);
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
#if !PICO_RP2040
    queue_init(&freeFrames, sizeof(uint8_t), 1);
    queue_init(&readyFrames, sizeof(uint8_t), 1);
    const uint8_t back = 1;
    queue_add_blocking(&freeFrames, &back);
#endif
    multicore_launch_core1(videoCore);
    multicore_fifo_pop_blocking();

#ifdef MZ_HDMI_AUDIO
    machine.setAudioSink(mz_hdmi_push_audio_sample);
#endif

    uint64_t lastRender = 0;
    uint64_t deadline = time_us_64();
    while (true) {
        // F10 on the ROM error screen asks for a full SD/ROM retry.
        if (!romReady && retryRequested) {
            retryRequested = false;
            f_mount(nullptr, "0:", 1);
            const bool sdReady = f_mount(&fs, "0:", 1) == FR_OK;
            if (sdReady) {
                f_mkdir("0:/mz700");
                if (readRom("0:/mz700/ipl.rom", ipl) &&
                    readRom("0:/mz700/cgrom.rom", cgrom)) {
                    machine.setRoms(ipl, cgrom);
                    machine.powerOn();
                    cpu.reset();
                    romReady = true;
                    running = true;
                    openBrowser("Enter: run MZT/MZF, Esc: monitor");
                } else {
                    std::strcpy(errorLine1, "MZ-700: missing or invalid ROM files");
                    std::strcpy(errorLine2, "Need 0:/mz700/ipl.rom and cgrom.rom, 4096 bytes each; F10: retry");
                }
            } else {
                std::strcpy(errorLine1, "MZ-700: SD card mount failed");
                std::strcpy(errorLine2, "Insert a FAT card with /mz700/ipl.rom and cgrom.rom; F10: retry");
            }
            renderPending = true;
        }

        inputTick();

        if (running && !browserOpen && romReady) {
            uint32_t budget = Machine::CpuHz / 1000u;
            while (budget) {
                const unsigned slice = budget > Machine::LineTicks ? Machine::LineTicks : budget;
                cpu.run(slice);
                budget -= slice;
                if (machine.takeFrame()) {
                    render();
                    lastRender = time_us_64();
                    renderPending = false;
                }
            }
        }
        const uint64_t now = time_us_64();
        if (!(running && !browserOpen && romReady) || renderPending) {
            if (renderPending || now - lastRender >= 20000u) {
                render();
                lastRender = now;
                renderPending = false;
            }
        }

        deadline += 1000;
        const uint64_t after = time_us_64();
        if (after < deadline) sleep_us(deadline - after);
        else if (after - deadline > 2000) deadline = after;
    }
}

