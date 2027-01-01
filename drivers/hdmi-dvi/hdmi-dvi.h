#ifndef HDMI_DVI_H
#define HDMI_DVI_H

#include <stdbool.h>
#include <stdint.h>

// One encoded row is sent twice by libdvi. MZ-700 uses a 640x200 raster.
#define TEXTMODE_COLS 80
#define TEXTMODE_ROWS 30

#ifdef MZ_HDMI_640
#define DVI_FRAME_WIDTH   640
#define DVI_FRAME_HEIGHT  240
#else
#define DVI_FRAME_WIDTH   800
#define DVI_FRAME_HEIGHT  300
#endif

static inline void graphics_set_flashmode(bool flash_line, bool flash_frame) {
    (void)flash_line; (void)flash_frame;
}
static inline void graphics_set_bgcolor(uint32_t color888) {
    (void)color888;
}

// RP2040: РїСѓР±Р»РёРєР°С†РёСЏ РІРёРґРµРѕРїР°РјСЏС‚Рё Рё СЂРµРіРёСЃС‚СЂРѕРІ РљРѕСЂРІРµС‚Р° РґР»СЏ РїСЂСЏРјРѕРіРѕ
// РїРѕСЃС‚СЂРѕС‡РЅРѕРіРѕ СЂРµРЅРґРµСЂРёРЅРіР° РЅР° core1 Р±РµР· РїРѕР»РЅРѕСЌРєСЂР°РЅРЅРѕРіРѕ framebuffer.
void graphics_set_korvet_source(
        const uint8_t* plane0, const uint8_t* plane1,
        const uint8_t* plane2, const uint8_t* symbols,
        const uint8_t* attrs, const uint8_t* font,
        const uint8_t* palette, const uint8_t* lut,
        bool wide_char_mode, bool show_border);

// Р¦РёРєР» РєРѕРґРёСЂРѕРІР°РЅРёСЏ СЃС‚СЂРѕРє. Р—Р°РЅРёРјР°РµС‚ СЏРґСЂРѕ С†РµР»РёРєРѕРј Рё РЅРµ РІРѕР·РІСЂР°С‰Р°РµС‚СЃСЏ.
void hdmi_dvi_core_loop(void);

// РџРµСЂРµРґР°С‚СЊ РѕРґРёРЅ СЃС‚РµСЂРµРѕРѕС‚СЃС‡С‘С‚ 16+16 Р±РёС‚ РІ HDMI audio ring.
// Р”Рѕ РёРЅРёС†РёР°Р»РёР·Р°С†РёРё DVI РѕС‚СЃС‡С‘С‚ Р±РµР·РѕРїР°СЃРЅРѕ РѕС‚Р±СЂР°СЃС‹РІР°РµС‚СЃСЏ.
void hdmi_dvi_push_audio_sample(int16_t left, int16_t right);

// Mono PCM at exactly 48 kHz, duplicated to both HDMI channels.
void mz_hdmi_push_audio_sample(int16_t sample);
void mz_hdmi_audio_stats(uint32_t* missing, uint32_t* dropped, uint32_t* fill);

#endif // HDMI_DVI_H

