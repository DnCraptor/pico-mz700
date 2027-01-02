// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define MZ_VIDEO_WIDTH 640u
#define MZ_VIDEO_HEIGHT 200u
#define MZ_VIDEO_STRIDE (MZ_VIDEO_WIDTH / 2u)

#ifdef __cplusplus
extern "C" {
#endif
// Selected at boot from /mz700/machine.cfg before core 1 initializes the
// video driver.  false = legacy MZ-700 3-bit BRG frame codes, true = MZ-800
// 4-bit IGRB palette indices.
extern bool mz_video_palette16;

// MZ-800 16-colour IGRB palette (display.c of the MZ-800 reference).
static const uint32_t mz_igrb_rgb888[16] = {
    0x000000, 0x4040ac, 0xd03400, 0xb40c8c,
    0x406c00, 0x24ccff, 0xe8d430, 0xd0d0d0,
    0x848484, 0x008ce8, 0xff0000, 0xf054cc,
    0x54ff54, 0x80ffff, 0xffff28, 0xffffff,
};
// The same palette quantised to the 6-bit RGB222 format used by VGA,
// composite and the HDMI palette encoder.
static const uint8_t mz_igrb_rgb222[16] = {
    0, 22, 48, 34, 20, 15, 60, 63,
    42, 11, 48, 55, 29, 47, 60, 63,
};
#ifdef __cplusplus
}
#endif

// Two pixels per byte, left in the low nibble.
static inline void mz_pack_line(uint8_t* dst, const uint8_t* src) {
    for (unsigned x = 0; x < MZ_VIDEO_STRIDE; ++x)
        dst[x] = (uint8_t)((src[2*x] & 15u) | ((src[2*x+1] & 15u) << 4));
}
static inline uint16_t mz_rgb222_pair(uint8_t packed) {
    static const uint8_t rgb8[8] = {0,3,48,51,12,15,60,63};
    if (mz_video_palette16)
        return (uint16_t)(mz_igrb_rgb222[packed & 15u] |
                          (mz_igrb_rgb222[(packed >> 4) & 15u] << 8));
    return (uint16_t)(rgb8[packed & 7u] | (rgb8[(packed >> 4) & 7u] << 8));
}

#ifdef __cplusplus
extern "C" {
#endif
// Called only by core 1, once before generating each output frame.
const uint8_t* mz_video_acquire_frame(void);
#ifdef __cplusplus
}
#endif
