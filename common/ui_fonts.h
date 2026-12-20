#ifndef RLCD_UI_FONTS_H
#define RLCD_UI_FONTS_H

#include "u8g2.h"

/*
 * Shared face fonts, all Terminus bitmap conversions in common/fonts:
 * small labels/content = Terminus 12, medium values/WAN rates = Terminus 18,
 * large clock time/low-battery title = 2x-scaled Terminus 32 bold (64 px cell).
 * SIL OFL 1.1; see common/fonts/LICENSE.terminus-font.
 */
extern const uint8_t u8g2_font_terminus12_tr[];
extern const uint8_t u8g2_font_terminus18_tr[];
extern const uint8_t u8g2_font_terminus64b_tr[];

#define UI_FONT_SMALL  u8g2_font_terminus12_tr
#define UI_FONT_MEDIUM u8g2_font_terminus18_tr
#define UI_FONT_LARGE  u8g2_font_terminus64b_tr

/*
 * Monospace cell advance for a whole string. u8g2_GetStrWidth() uses balanced
 * glyph bearings (first/last glyph x offsets), which makes a string ending or
 * starting in Terminus '1' change its reported width; cell alignment must
 * depend only on the fixed advance per character.
 */
static inline int ui_text_advance(u8g2_t *g, const char *s)
{
    int width = 0;
    while (*s) width += u8g2_GetGlyphWidth(g, (uint8_t)*s++);
    return width;
}

#endif
