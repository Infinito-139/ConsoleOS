#ifndef _arcadeos_ui_font_h
#define _arcadeos_ui_font_h

#include <stdint.h>

#define UI_FONT_FIRST_CHAR 32u
#define UI_FONT_LAST_CHAR  126u

struct TUIGlyph
{
    uint32_t nDataOffset;
    uint8_t  nWidth;
    uint8_t  nHeight;
    int8_t   nBearingX;
    int8_t   nBearingY;
    uint8_t  nAdvanceX;
};

struct TUIFont
{
    uint8_t        nLineHeight;
    uint8_t        nAscent;
    const TUIGlyph *pGlyphs;
    const uint8_t  *pData;
};

extern const TUIFont UIFontSmall;   // Noto Sans Regular 18 px
extern const TUIFont UIFontMedium;  // Noto Sans Bold 23 px
extern const TUIFont UIFontLarge;   // Noto Sans Bold 30 px
extern const TUIFont UIFontXL;      // Noto Sans Bold 44 px

#endif
