#ifndef _arcadeos_ui_draw_h
#define _arcadeos_ui_draw_h

#include <circle/2dgraphics.h>
#include <circle/types.h>
#include <string.h>

#include "ui_font.h"
#include "ui_palette.h"

// Helpers de desenho para a interface ArcadeOS estilo Pandora Box.
// Paleta azul MAME (#00ADEF), cantos arredondados com anti-aliasing (4x4),
// sombras suaves, brilho superior sutil e fontes TTF anti-aliased (4-bit alpha).

static inline u16 UILogicalToRGB565(T2DColor c)
{
    u32 r = ((u32) c >> 16) & 0xFFu;
    u32 g = ((u32) c >> 8)  & 0xFFu;
    u32 b = (u32) c         & 0xFFu;
    return (u16) (((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | ((b & 0xF8u) >> 3));
}

static inline u16 UIDrawBlendRGB565(u16 c0, u16 c1, unsigned nNum, unsigned nDen)
{
    if (nDen == 0 || nNum == 0) return c0;
    if (nNum >= nDen) return c1;
    unsigned nInv = nDen - nNum;

    unsigned r0 = (c0 >> 11) & 0x1Fu;
    unsigned g0 = (c0 >> 5) & 0x3Fu;
    unsigned b0 = c0 & 0x1Fu;

    unsigned r1 = (c1 >> 11) & 0x1Fu;
    unsigned g1 = (c1 >> 5) & 0x3Fu;
    unsigned b1 = c1 & 0x1Fu;

    unsigned r = (r0 * nInv + r1 * nNum) / nDen;
    unsigned g = (g0 * nInv + g1 * nNum) / nDen;
    unsigned b = (b0 * nInv + b1 * nNum) / nDen;
    return (u16) ((r << 11) | (g << 5) | b);
}

// Fast 4-bit alpha (0..15) RGB565 blend for anti-aliased text & corners.
static inline u16 UIDrawBlend15(u16 dst, u16 fg, unsigned a)
{
    if (a == 0u)  return dst;
    if (a >= 15u) return fg;
    unsigned inv = 15u - a;
    unsigned r = (((dst >> 11) & 0x1Fu) * inv + ((fg >> 11) & 0x1Fu) * a + 7u) / 15u;
    unsigned g = (((dst >> 5)  & 0x3Fu) * inv + ((fg >> 5)  & 0x3Fu) * a + 7u) / 15u;
    unsigned b = (( dst        & 0x1Fu) * inv + ( fg        & 0x1Fu) * a + 7u) / 15u;
    return (u16) ((r << 11) | (g << 5) | b);
}

// Fast 4x4 subpixel coverage (0..16) for a pixel inside a rounded rect corner.
// (dx, dy) are distances inward from the nearest outer corner edge in [0..r-1].
static inline unsigned UICornerCoverage16(unsigned x, unsigned y, unsigned w, unsigned h, unsigned r)
{
    if (r == 0u)
        return 16u;

    int cx = -1;
    int cy = -1;
    if (x < r)
        cx = (int) (r - 1u - x);
    else if (x + r >= w)
        cx = (int) (x - (w - r));

    if (y < r)
        cy = (int) (r - 1u - y);
    else if (y + r >= h)
        cy = (int) (y - (h - r));

    if (cx < 0 || cy < 0)
        return 16u;

    // Sample 4x4 grid centered around (cx, cy) against radius^2 in 4x units.
    // Center of circle is at (-0.5, -0.5) relative to corner pixel (0,0).
    int r4 = (int) (r * 4u);
    int r2 = r4 * r4;
    int bx = cx * 4 + 2; // 4x coords of pixel corner shifted by +0.5
    int by = cy * 4 + 2;

    unsigned hits = 0;
    for (int sy = 0; sy < 4; sy++)
    {
        int dy = by + sy - 1;
        int dy2 = dy * dy;
        for (int sx = 0; sx < 4; sx++)
        {
            int dx = bx + sx - 1;
            if (dx * dx + dy2 <= r2)
                hits++;
        }
    }
    return hits;
}

// Coverage (0..16) for a crisp ~1px anti-aliased rounded border.
static inline unsigned UIOutlineCoverage16(unsigned x, unsigned y, unsigned w, unsigned h, unsigned r)
{
    if (r == 0u)
        return (x == 0u || y == 0u || x + 1u == w || y + 1u == h) ? 16u : 0u;

    int cx = -1;
    int cy = -1;
    if (x < r)
        cx = (int) (r - 1u - x);
    else if (x + r >= w)
        cx = (int) (x - (w - r));

    if (y < r)
        cy = (int) (r - 1u - y);
    else if (y + r >= h)
        cy = (int) (y - (h - r));

    if (cx < 0 || cy < 0)
        return (x == 0u || y == 0u || x + 1u == w || y + 1u == h) ? 16u : 0u;

    int rOut = (int) (r * 4u);
    int rIn  = (r > 1u) ? (int) ((r - 1u) * 4u - 1) : 0;
    int rOut2 = rOut * rOut;
    int rIn2  = rIn * rIn;
    int bx = cx * 4 + 2;
    int by = cy * 4 + 2;

    unsigned hits = 0;
    for (int sy = 0; sy < 4; sy++)
    {
        int dy = by + sy - 1;
        int dy2 = dy * dy;
        for (int sx = 0; sx < 4; sx++)
        {
            int dx = bx + sx - 1;
            int d2 = dx * dx + dy2;
            if (d2 <= rOut2 && d2 >= rIn2)
                hits++;
        }
    }
    return hits;
}

static inline void UIRawRoundRect(
    u8 *pBase,
    unsigned nPitchBytes,
    unsigned nScreenW,
    unsigned nScreenH,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius,
    u16 rawColor)
{
    if (pBase == 0 || nW == 0 || nH == 0 || nX >= nScreenW || nY >= nScreenH)
        return;
    if (nX + nW > nScreenW) nW = nScreenW - nX;
    if (nY + nH > nScreenH) nH = nScreenH - nY;
    if (nRadius * 2u > nW) nRadius = nW / 2u;
    if (nRadius * 2u > nH) nRadius = nH / 2u;

    for (unsigned y = 0; y < nH; y++)
    {
        u16 *pRow = (u16 *) (pBase + (nY + y) * nPitchBytes) + nX;
        if (nRadius == 0u || (y >= nRadius && y + nRadius < nH))
        {
            for (unsigned x = 0; x < nW; x++)
                pRow[x] = rawColor;
        }
        else
        {
            // Left anti-aliased corner
            for (unsigned x = 0; x < nRadius; x++)
            {
                unsigned cov = UICornerCoverage16(x, y, nW, nH, nRadius);
                if (cov == 16u) pRow[x] = rawColor;
                else if (cov > 0u) pRow[x] = UIDrawBlendRGB565(pRow[x], rawColor, cov, 16u);
            }
            // Fast solid middle span
            for (unsigned x = nRadius; x + nRadius < nW; x++)
                pRow[x] = rawColor;
            // Right anti-aliased corner
            for (unsigned x = nW - nRadius; x < nW; x++)
            {
                unsigned cov = UICornerCoverage16(x, y, nW, nH, nRadius);
                if (cov == 16u) pRow[x] = rawColor;
                else if (cov > 0u) pRow[x] = UIDrawBlendRGB565(pRow[x], rawColor, cov, 16u);
            }
        }
    }
}

static inline void UIRawRoundRectAlpha(
    u8 *pBase,
    unsigned nPitchBytes,
    unsigned nScreenW,
    unsigned nScreenH,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius,
    u16 rawColor,
    unsigned nAlpha16)
{
    if (pBase == 0 || nW == 0 || nH == 0 || nAlpha16 == 0 || nX >= nScreenW || nY >= nScreenH)
        return;
    if (nX + nW > nScreenW) nW = nScreenW - nX;
    if (nY + nH > nScreenH) nH = nScreenH - nY;
    if (nRadius * 2u > nW) nRadius = nW / 2u;
    if (nRadius * 2u > nH) nRadius = nH / 2u;

    for (unsigned y = 0; y < nH; y++)
    {
        u16 *pRow = (u16 *) (pBase + (nY + y) * nPitchBytes) + nX;
        if (nRadius == 0u || (y >= nRadius && y + nRadius < nH))
        {
            for (unsigned x = 0; x < nW; x++)
                pRow[x] = UIDrawBlendRGB565(pRow[x], rawColor, nAlpha16, 16u);
        }
        else
        {
            for (unsigned x = 0; x < nW; x++)
            {
                unsigned cov = UICornerCoverage16(x, y, nW, nH, nRadius);
                if (cov > 0u)
                {
                    unsigned a = (cov * nAlpha16) >> 4;
                    if (a > 0u)
                        pRow[x] = UIDrawBlendRGB565(pRow[x], rawColor, a, 16u);
                }
            }
        }
    }
}

static inline void UIRawRoundShadow(
    u8 *pBase,
    unsigned nPitchBytes,
    unsigned nScreenW,
    unsigned nScreenH,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius)
{
    u16 cShadow = UILogicalToRGB565(COLOR2D(0, 12, 34));
    UIRawRoundRectAlpha(pBase, nPitchBytes, nScreenW, nScreenH,
                        nX + 2u, nY + 4u, nW, nH, nRadius + 1u, cShadow, 4u);
    UIRawRoundRectAlpha(pBase, nPitchBytes, nScreenW, nScreenH,
                        nX + 1u, nY + 2u, nW, nH, nRadius, cShadow, 6u);
}

static inline void UIRawRoundGradientV(
    u8 *pBase,
    unsigned nPitchBytes,
    unsigned nScreenW,
    unsigned nScreenH,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius,
    u16 rawTop,
    u16 rawBot)
{
    if (pBase == 0 || nW == 0 || nH == 0 || nX >= nScreenW || nY >= nScreenH)
        return;
    if (nX + nW > nScreenW) nW = nScreenW - nX;
    if (nY + nH > nScreenH) nH = nScreenH - nY;
    if (nRadius * 2u > nW) nRadius = nW / 2u;
    if (nRadius * 2u > nH) nRadius = nH / 2u;

    unsigned nDen = (nH > 1u) ? (nH - 1u) : 1u;
    for (unsigned y = 0; y < nH; y++)
    {
        u16 col = UIDrawBlendRGB565(rawTop, rawBot, y, nDen);
        u16 *pRow = (u16 *) (pBase + (nY + y) * nPitchBytes) + nX;
        if (nRadius == 0u || (y >= nRadius && y + nRadius < nH))
        {
            for (unsigned x = 0; x < nW; x++)
                pRow[x] = col;
        }
        else
        {
            for (unsigned x = 0; x < nRadius; x++)
            {
                unsigned cov = UICornerCoverage16(x, y, nW, nH, nRadius);
                if (cov == 16u) pRow[x] = col;
                else if (cov > 0u) pRow[x] = UIDrawBlendRGB565(pRow[x], col, cov, 16u);
            }
            for (unsigned x = nRadius; x + nRadius < nW; x++)
                pRow[x] = col;
            for (unsigned x = nW - nRadius; x < nW; x++)
            {
                unsigned cov = UICornerCoverage16(x, y, nW, nH, nRadius);
                if (cov == 16u) pRow[x] = col;
                else if (cov > 0u) pRow[x] = UIDrawBlendRGB565(pRow[x], col, cov, 16u);
            }
        }
    }
}

static inline void UIRawRoundOutline(
    u8 *pBase,
    unsigned nPitchBytes,
    unsigned nScreenW,
    unsigned nScreenH,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius,
    u16 rawColor)
{
    if (pBase == 0 || nW == 0 || nH == 0 || nX >= nScreenW || nY >= nScreenH)
        return;
    if (nX + nW > nScreenW) nW = nScreenW - nX;
    if (nY + nH > nScreenH) nH = nScreenH - nY;
    if (nRadius * 2u > nW) nRadius = nW / 2u;
    if (nRadius * 2u > nH) nRadius = nH / 2u;

    for (unsigned y = 0; y < nH; y++)
    {
        u16 *pRow = (u16 *) (pBase + (nY + y) * nPitchBytes) + nX;
        if (y == 0u || y + 1u == nH)
        {
            for (unsigned x = nRadius; x + nRadius < nW; x++)
                pRow[x] = rawColor;
            for (unsigned x = 0; x < nRadius; x++)
            {
                unsigned cov = UIOutlineCoverage16(x, y, nW, nH, nRadius);
                if (cov > 0u) pRow[x] = UIDrawBlendRGB565(pRow[x], rawColor, cov, 16u);
            }
            for (unsigned x = nW - nRadius; x < nW; x++)
            {
                unsigned cov = UIOutlineCoverage16(x, y, nW, nH, nRadius);
                if (cov > 0u) pRow[x] = UIDrawBlendRGB565(pRow[x], rawColor, cov, 16u);
            }
        }
        else if (y < nRadius || y + nRadius >= nH)
        {
            for (unsigned x = 0; x < nRadius; x++)
            {
                unsigned cov = UIOutlineCoverage16(x, y, nW, nH, nRadius);
                if (cov > 0u) pRow[x] = UIDrawBlendRGB565(pRow[x], rawColor, cov, 16u);
            }
            for (unsigned x = nW - nRadius; x < nW; x++)
            {
                unsigned cov = UIOutlineCoverage16(x, y, nW, nH, nRadius);
                if (cov > 0u) pRow[x] = UIDrawBlendRGB565(pRow[x], rawColor, cov, 16u);
            }
        }
        else
        {
            pRow[0] = rawColor;
            pRow[nW - 1u] = rawColor;
        }
    }
}

// Subtle 1px inner ice-cyan sheen along the top edge of cards/buttons/dialogs.
static inline void UIRawRoundTopHighlight(
    u8 *pBase,
    unsigned nPitchBytes,
    unsigned nScreenW,
    unsigned nScreenH,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius)
{
    if (pBase == 0 || nH < 4u || nW <= nRadius * 2u + 4u)
        return;
    unsigned y = nY + 1u;
    if (y >= nScreenH)
        return;
    u16 cSheen = UILogicalToRGB565(COLOR2D(196, 244, 255));
    unsigned x0 = nX + nRadius;
    unsigned x1 = nX + nW - nRadius;
    if (x1 > nScreenW) x1 = nScreenW;
    u16 *pRow = (u16 *) (pBase + y * nPitchBytes);
    for (unsigned x = x0; x < x1; x++)
        pRow[x] = UIDrawBlendRGB565(pRow[x], cSheen, 5u, 16u);
}

static inline void UIDrawArcadeBackground(C2DGraphics &Graphics)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0)
    {
        Graphics.ClearScreen(UI_COLOR_BG);
        return;
    }

    unsigned nW = Graphics.GetWidth();
    unsigned nH = Graphics.GetHeight();
    u16 cTop = UILogicalToRGB565(COLOR2D(0, 62, 136));
    u16 cBot = UILogicalToRGB565(UI_COLOR_BG);
    u16 cDiag = UILogicalToRGB565(COLOR2D(0, 96, 178));
    unsigned nDen = (nH > 1u) ? (nH - 1u) : 1u;

    for (unsigned y = 0; y < nH; y++)
    {
        u16 rowBase = UIDrawBlendRGB565(cTop, cBot, y, nDen);
        u16 rowDiag = UIDrawBlendRGB565(rowBase, cDiag, 3u, 16u);
        u16 *pRow = (u16 *) (pBuf + y * nW * 2u);
        unsigned nModY = y % 36u;
        for (unsigned x = 0; x < nW; x++)
        {
            unsigned nD = (x + nModY) % 36u;
            pRow[x] = (nD == 0u || nD == 1u) ? rowDiag : rowBase;
        }
    }
}

static inline void UIDrawGradientV(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    T2DColor cTop,
    T2DColor cBot)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0)
    {
        Graphics.DrawRect(nX, nY, nW, nH, cTop);
        return;
    }
    unsigned nSW = Graphics.GetWidth();
    UIRawRoundGradientV(pBuf, nSW * 2u, nSW, Graphics.GetHeight(),
                        nX, nY, nW, nH, 0u,
                        UILogicalToRGB565(cTop), UILogicalToRGB565(cBot));
}

static inline void UIDrawRoundRect(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius,
    T2DColor Color)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0)
    {
        Graphics.DrawRect(nX, nY, nW, nH, Color);
        return;
    }
    unsigned nSW = Graphics.GetWidth();
    UIRawRoundRect(pBuf, nSW * 2u, nSW, Graphics.GetHeight(),
                   nX, nY, nW, nH, nRadius, UILogicalToRGB565(Color));
}

static inline void UIDrawRoundShadow(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0)
        return;
    unsigned nSW = Graphics.GetWidth();
    UIRawRoundShadow(pBuf, nSW * 2u, nSW, Graphics.GetHeight(),
                     nX, nY, nW, nH, nRadius);
}

static inline void UIDrawRoundTopHighlight(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0)
        return;
    unsigned nSW = Graphics.GetWidth();
    UIRawRoundTopHighlight(pBuf, nSW * 2u, nSW, Graphics.GetHeight(),
                           nX, nY, nW, nH, nRadius);
}

static inline void UIDrawRoundGradientV(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius,
    T2DColor cTop,
    T2DColor cBot)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0)
    {
        Graphics.DrawRect(nX, nY, nW, nH, cTop);
        return;
    }
    unsigned nSW = Graphics.GetWidth();
    UIRawRoundGradientV(pBuf, nSW * 2u, nSW, Graphics.GetHeight(),
                        nX, nY, nW, nH, nRadius,
                        UILogicalToRGB565(cTop), UILogicalToRGB565(cBot));
}

static inline void UIDrawRoundOutline(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    unsigned nRadius,
    T2DColor Color)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0)
    {
        Graphics.DrawRectOutline(nX, nY, nW, nH, Color);
        return;
    }
    unsigned nSW = Graphics.GetWidth();
    UIRawRoundOutline(pBuf, nSW * 2u, nSW, Graphics.GetHeight(),
                      nX, nY, nW, nH, nRadius, UILogicalToRGB565(Color));
}

// ---------- Anti-aliased proportional TTF text rendering ----------

static inline unsigned UIMeasureText(const TUIFont &Font, const char *pText)
{
    if (pText == 0)
        return 0;

    unsigned nW = 0;
    for (unsigned i = 0; pText[i] != '\0'; i++)
    {
        unsigned char c = (unsigned char) pText[i];
        if (c < UI_FONT_FIRST_CHAR || c > UI_FONT_LAST_CHAR)
            c = '?';
        nW += Font.pGlyphs[c - UI_FONT_FIRST_CHAR].nAdvanceX;
    }
    return nW;
}

static inline void UIRawTextAA(
    u8 *pBase,
    unsigned nPitchBytes,
    unsigned nScreenW,
    unsigned nScreenH,
    int nX,
    int nY,
    u16 rawColor,
    const char *pText,
    const TUIFont &Font,
    C2DGraphics::TTextAlign Align = C2DGraphics::AlignLeft)
{
    if (pBase == 0 || pText == 0 || pText[0] == '\0')
        return;

    int nCurX = nX;
    if (Align == C2DGraphics::AlignCenter)
        nCurX = nX - (int) (UIMeasureText(Font, pText) / 2u);
    else if (Align == C2DGraphics::AlignRight)
        nCurX = nX - (int) UIMeasureText(Font, pText);

    for (unsigned i = 0; pText[i] != '\0'; i++)
    {
        unsigned char c = (unsigned char) pText[i];
        if (c < UI_FONT_FIRST_CHAR || c > UI_FONT_LAST_CHAR)
            c = '?';
        const TUIGlyph &g = Font.pGlyphs[c - UI_FONT_FIRST_CHAR];

        if (g.nWidth > 0u && g.nHeight > 0u)
        {
            const uint8_t *pAlpha = Font.pData + g.nDataOffset;
            unsigned nPixelIdx = 0;
            int gx0 = nCurX + (int) g.nBearingX;
            int gy0 = nY + (int) g.nBearingY;

            for (unsigned py = 0; py < g.nHeight; py++)
            {
                int dy = gy0 + (int) py;
                if (dy < 0 || dy >= (int) nScreenH)
                {
                    nPixelIdx += g.nWidth;
                    continue;
                }
                u16 *pRow = (u16 *) (pBase + (unsigned) dy * nPitchBytes);
                for (unsigned px = 0; px < g.nWidth; px++, nPixelIdx++)
                {
                    uint8_t packed = pAlpha[nPixelIdx >> 1];
                    unsigned a = (nPixelIdx & 1u) ? (packed & 0x0Fu) : (packed >> 4);
                    if (a == 0u)
                        continue;
                    int dx = gx0 + (int) px;
                    if (dx >= 0 && dx < (int) nScreenW)
                        pRow[dx] = UIDrawBlend15(pRow[dx], rawColor, a);
                }
            }
        }

        nCurX += (int) g.nAdvanceX;
    }
}

static inline void UIDrawTextAA(
    C2DGraphics &Graphics,
    int nX,
    int nY,
    T2DColor Color,
    const char *pText,
    const TUIFont &Font,
    C2DGraphics::TTextAlign Align = C2DGraphics::AlignLeft)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0)
        return;
    unsigned nSW = Graphics.GetWidth();
    UIRawTextAA(pBuf, nSW * 2u, nSW, Graphics.GetHeight(),
                nX, nY, UILogicalToRGB565(Color), pText, Font, Align);
}

static inline void UIDrawTextAAFit(
    C2DGraphics &Graphics,
    int nX,
    int nY,
    unsigned nMaxW,
    T2DColor Color,
    const char *pText,
    const TUIFont &Font,
    C2DGraphics::TTextAlign Align = C2DGraphics::AlignLeft)
{
    if (pText == 0 || pText[0] == '\0' || nMaxW == 0u)
        return;

    if (UIMeasureText(Font, pText) <= nMaxW)
    {
        UIDrawTextAA(Graphics, nX, nY, Color, pText, Font, Align);
        return;
    }

    unsigned nEllipsisW = UIMeasureText(Font, "...");
    if (nMaxW <= nEllipsisW)
        return;

    char Buf[128];
    unsigned nOut = 0;
    unsigned nW = 0;
    unsigned nLimit = nMaxW - nEllipsisW;
    for (unsigned i = 0; pText[i] != '\0' && nOut + 4u < sizeof(Buf); i++)
    {
        unsigned char c = (unsigned char) pText[i];
        if (c < UI_FONT_FIRST_CHAR || c > UI_FONT_LAST_CHAR)
            c = '?';
        unsigned adv = Font.pGlyphs[c - UI_FONT_FIRST_CHAR].nAdvanceX;
        if (nW + adv > nLimit)
            break;
        Buf[nOut++] = pText[i];
        nW += adv;
    }
    Buf[nOut++] = '.';
    Buf[nOut++] = '.';
    Buf[nOut++] = '.';
    Buf[nOut] = '\0';

    UIDrawTextAA(Graphics, nX, nY, Color, Buf, Font, Align);
}

static inline const TUIFont &UIFontForScale(unsigned nScale)
{
    if (nScale >= 3u) return UIFontXL;
    if (nScale == 2u) return UIFontLarge;
    return UIFontSmall;
}

static inline void UIDrawTextScaled(
    C2DGraphics &Graphics,
    int nX,
    int nY,
    T2DColor Color,
    const char *pText,
    unsigned nScale,
    C2DGraphics::TTextAlign Align = C2DGraphics::AlignLeft)
{
    UIDrawTextAA(Graphics, nX, nY, Color, pText, UIFontForScale(nScale), Align);
}

static inline void UIDrawTextFit(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nMaxW,
    T2DColor Color,
    const char *pText,
    unsigned nScale,
    C2DGraphics::TTextAlign Align = C2DGraphics::AlignLeft)
{
    UIDrawTextAAFit(Graphics, (int) nX, (int) nY, nMaxW, Color, pText, UIFontForScale(nScale), Align);
}

static inline void UIRawPill(
    u8 *pBase,
    unsigned nPitchBytes,
    unsigned nScreenW,
    unsigned nScreenH,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    u16 rawBg,
    u16 rawBorder,
    u16 rawText,
    const char *pText,
    const TUIFont &Font)
{
    unsigned nR = (nH >= 20u) ? 7u : 5u;
    UIRawRoundRect(pBase, nPitchBytes, nScreenW, nScreenH, nX, nY, nW, nH, nR, rawBg);
    UIRawRoundTopHighlight(pBase, nPitchBytes, nScreenW, nScreenH, nX, nY, nW, nH, nR);
    UIRawRoundOutline(pBase, nPitchBytes, nScreenW, nScreenH, nX, nY, nW, nH, nR, rawBorder);
    int nTextY = (int) nY + (int) ((nH > Font.nLineHeight) ? ((nH - Font.nLineHeight) / 2u) : 0u);
    UIRawTextAA(pBase, nPitchBytes, nScreenW, nScreenH,
                (int) (nX + nW / 2u), nTextY, rawText, pText, Font, C2DGraphics::AlignCenter);
}

static inline void UIDrawPill(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    T2DColor BgColor,
    T2DColor BorderColor,
    T2DColor TextColor,
    const char *pText,
    unsigned nScale)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0)
        return;
    unsigned nSW = Graphics.GetWidth();
    UIRawPill(pBuf, nSW * 2u, nSW, Graphics.GetHeight(),
              nX, nY, nW, nH,
              UILogicalToRGB565(BgColor),
              UILogicalToRGB565(BorderColor),
              UILogicalToRGB565(TextColor),
              pText, UIFontForScale(nScale));
}

enum TPadGlyphStyle
{
    PadStyleXbox = 0,
    PadStylePlayStation,
    PadStyleNintendo
};

static inline void UIGetPadLabels(
    TPadGlyphStyle Style,
    const char **ppConfirm,
    const char **ppBack,
    const char **ppSelect)
{
    switch (Style)
    {
    case PadStylePlayStation:
        if (ppConfirm) *ppConfirm = "X";
        if (ppBack)    *ppBack    = "O";
        if (ppSelect)  *ppSelect  = "SHARE";
        break;
    case PadStyleNintendo:
        if (ppConfirm) *ppConfirm = "B";
        if (ppBack)    *ppBack    = "A";
        if (ppSelect)  *ppSelect  = "-";
        break;
    case PadStyleXbox:
    default:
        if (ppConfirm) *ppConfirm = "A";
        if (ppBack)    *ppBack    = "B";
        if (ppSelect)  *ppSelect  = "SELECT";
        break;
    }
}

// Draws a rounded pill with optional PlayStation vector Cross/Circle glyphs.
static inline void UIRawPadGlyphPill(
    u8 *pBase,
    unsigned nPitchBytes,
    unsigned nScreenW,
    unsigned nScreenH,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    u16 rawBg,
    u16 rawBorder,
    u16 rawText,
    TPadGlyphStyle Style,
    unsigned nRole, // 0=Confirm, 1=Back, 2=Select
    const TUIFont &Font)
{
    if (Style == PadStylePlayStation && (nRole == 0u || nRole == 1u))
    {
        unsigned nR = (nH >= 20u) ? (nH / 2u) : 8u;
        UIRawRoundRect(pBase, nPitchBytes, nScreenW, nScreenH, nX, nY, nW, nH, nR, rawBg);
        UIRawRoundTopHighlight(pBase, nPitchBytes, nScreenW, nScreenH, nX, nY, nW, nH, nR);
        UIRawRoundOutline(pBase, nPitchBytes, nScreenW, nScreenH, nX, nY, nW, nH, nR, rawBorder);

        int cx = (int) (nX + nW / 2u);
        int cy = (int) (nY + nH / 2u);
        int rad = (int) ((nH >= 24u) ? 5u : 4u);
        if (nRole == 0u)
        {
            // PlayStation Cross (X)
            for (int d = -rad; d <= rad; d++)
            {
                for (int t = 0; t <= 1; t++)
                {
                    int x1 = cx + d;
                    int y1 = cy + d + t - (t ? 1 : 0);
                    int x2 = cx + d;
                    int y2 = cy - d;
                    if (y1 >= 0 && y1 < (int) nScreenH && x1 >= 0 && x1 < (int) nScreenW)
                    {
                        u16 *pR1 = (u16 *) (pBase + (unsigned) y1 * nPitchBytes);
                        pR1[x1] = rawText;
                        if (x1 + 1 < (int) nScreenW) pR1[x1 + 1] = rawText;
                    }
                    if (y2 >= 0 && y2 < (int) nScreenH && x2 >= 0 && x2 < (int) nScreenW)
                    {
                        u16 *pR2 = (u16 *) (pBase + (unsigned) y2 * nPitchBytes);
                        pR2[x2] = rawText;
                        if (x2 + 1 < (int) nScreenW) pR2[x2 + 1] = rawText;
                    }
                }
            }
        }
        else
        {
            // PlayStation Circle (O)
            int rOut = rad + 1;
            int rOut2 = rOut * rOut;
            int rIn2 = (rad - 1) * (rad - 1);
            for (int dy = -rOut; dy <= rOut; dy++)
            {
                int py = cy + dy;
                if (py < 0 || py >= (int) nScreenH) continue;
                u16 *pRow = (u16 *) (pBase + (unsigned) py * nPitchBytes);
                for (int dx = -rOut; dx <= rOut; dx++)
                {
                    int px = cx + dx;
                    if (px < 0 || px >= (int) nScreenW) continue;
                    int d2 = dx * dx + dy * dy;
                    if (d2 <= rOut2 && d2 >= rIn2)
                        pRow[px] = rawText;
                }
            }
        }
        return;
    }

    const char *pLbl = "";
    UIGetPadLabels(Style, (nRole == 0u) ? &pLbl : 0, (nRole == 1u) ? &pLbl : 0, (nRole == 2u) ? &pLbl : 0);
    UIRawPill(pBase, nPitchBytes, nScreenW, nScreenH, nX, nY, nW, nH, rawBg, rawBorder, rawText, pLbl, Font);
}

static inline void UIDrawPadGlyphPill(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    T2DColor BgColor,
    T2DColor BorderColor,
    T2DColor TextColor,
    TPadGlyphStyle Style,
    unsigned nRole,
    unsigned nScale)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0)
        return;
    unsigned nSW = Graphics.GetWidth();
    UIRawPadGlyphPill(pBuf, nSW * 2u, nSW, Graphics.GetHeight(),
                      nX, nY, nW, nH,
                      UILogicalToRGB565(BgColor),
                      UILogicalToRGB565(BorderColor),
                      UILogicalToRGB565(TextColor),
                      Style, nRole, UIFontForScale(nScale));
}

// Fast 1-pass deep-blue backdrop dimming for in-game overlays (called once on open).
static inline void UIRawDimBackdrop(
    u8 *pBase,
    unsigned nPitchBytes,
    unsigned nScreenW,
    unsigned nScreenH,
    u16 rawTint,
    unsigned nAlpha16)
{
    if (pBase == 0 || nAlpha16 == 0u)
        return;
    for (unsigned y = 0; y < nScreenH; y++)
    {
        u16 *pRow = (u16 *) (pBase + y * nPitchBytes);
        for (unsigned x = 0; x < nScreenW; x++)
            pRow[x] = UIDrawBlendRGB565(pRow[x], rawTint, nAlpha16, 16u);
    }
}

// Word-wraps text cleanly across up to 2 lines and returns total height drawn.
static inline unsigned UIDrawTextAAWrap2Lines(
    C2DGraphics &Graphics,
    int nX,
    int nY,
    unsigned nMaxW,
    T2DColor Color,
    const char *pText,
    const TUIFont &Font)
{
    if (pText == 0 || pText[0] == '\0' || nMaxW == 0u)
        return 0;

    if (UIMeasureText(Font, pText) <= nMaxW)
    {
        UIDrawTextAA(Graphics, nX, nY, Color, pText, Font);
        return Font.nLineHeight;
    }

    char Line1[128];
    unsigned nLastSpace = 0;
    unsigned nW = 0;
    unsigned i = 0;
    while (pText[i] != '\0' && i + 1u < sizeof(Line1))
    {
        unsigned char c = (unsigned char) pText[i];
        if (c < UI_FONT_FIRST_CHAR || c > UI_FONT_LAST_CHAR)
            c = '?';
        unsigned adv = Font.pGlyphs[c - UI_FONT_FIRST_CHAR].nAdvanceX;
        if (nW + adv > nMaxW)
            break;
        if (pText[i] == ' ')
            nLastSpace = i;
        Line1[i] = pText[i];
        nW += adv;
        i++;
    }

    unsigned nSplit = (nLastSpace > 0u) ? nLastSpace : i;
    if (nSplit >= sizeof(Line1))
        nSplit = sizeof(Line1) - 1u;
    memcpy(Line1, pText, nSplit);
    Line1[nSplit] = '\0';

    const char *pLine2 = pText + nSplit;
    while (*pLine2 == ' ')
        pLine2++;

    UIDrawTextAA(Graphics, nX, nY, Color, Line1, Font);
    if (pLine2[0] != '\0')
    {
        UIDrawTextAAFit(Graphics, nX, nY + (int) Font.nLineHeight, nMaxW, Color, pLine2, Font);
        return Font.nLineHeight * 2u;
    }
    return Font.nLineHeight;
}

// Stylized geometric MAME-inspired emblem beside the ARCADE OS header logo.
static inline void UIDrawArcadeEmblem(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nSize)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0 || nSize < 20u)
        return;
    unsigned nSW = Graphics.GetWidth();
    unsigned nSH = Graphics.GetHeight();
    unsigned nPitch = nSW * 2u;
    unsigned nR = nSize / 4u;

    UIRawRoundShadow(pBuf, nPitch, nSW, nSH, nX, nY, nSize, nSize, nR);
    UIRawRoundGradientV(pBuf, nPitch, nSW, nSH, nX, nY, nSize, nSize, nR,
                        UILogicalToRGB565(UI_COLOR_ACCENT),
                        UILogicalToRGB565(COLOR2D(0, 92, 178)));
    UIRawRoundTopHighlight(pBuf, nPitch, nSW, nSH, nX, nY, nSize, nSize, nR);
    UIRawRoundOutline(pBuf, nPitch, nSW, nSH, nX, nY, nSize, nSize, nR,
                      UILogicalToRGB565(UI_COLOR_AMBER));

    // Twin slanted chevrons reminiscent of the classic arcade MAME logo.
    u16 cWhite = UILogicalToRGB565(UI_COLOR_TEXT);
    u16 cIce   = UILogicalToRGB565(UI_COLOR_AMBER);
    unsigned y0 = nY + nSize / 4u;
    unsigned y1 = nY + nSize - nSize / 4u;
    unsigned nMid = nSize / 2u;
    for (unsigned y = y0; y < y1; y++)
    {
        unsigned t = y - y0;
        unsigned nH = (y1 > y0) ? (y1 - y0) : 1u;
        int nSlant = (int) ((t * (nSize / 3u)) / nH);
        int xL = (int) (nX + nMid) - nSlant - 1;
        int xR = (int) (nX + nMid) + (int) (nSize / 6u) - nSlant;
        if (y >= nSH)
            break;
        u16 *pRow = (u16 *) (pBuf + y * nPitch);
        for (int dx = 0; dx < (int) (nSize / 6u) + 1; dx++)
        {
            int px = xL + dx;
            if (px >= (int) nX + 3 && px < (int) (nX + nSize - 3) && px < (int) nSW)
                pRow[px] = cWhite;
        }
        for (int dx = 0; dx < (int) (nSize / 8u) + 1; dx++)
        {
            int px = xR + dx;
            if (px >= (int) nX + 3 && px < (int) (nX + nSize - 3) && px < (int) nSW)
                pRow[px] = cIce;
        }
    }
}

// Vector arcade cabinet placeholder drawn when a game has no PNG thumbnail.
static inline void UIDrawArcadeCabinetPlaceholder(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH,
    const char *pNum,
    const char *pMfg)
{
    u8 *pBuf = (u8 *) Graphics.GetBuffer();
    if (pBuf == 0 || nW < 120u || nH < 120u)
        return;
    unsigned nSW = Graphics.GetWidth();
    unsigned nSH = Graphics.GetHeight();
    unsigned nPitch = nSW * 2u;

    // Subtle concentric CRT glow behind the cabinet silhouette.
    unsigned nGlowW = (nW * 76u) / 100u;
    unsigned nGlowH = (nH * 76u) / 100u;
    unsigned nGlowX = nX + (nW - nGlowW) / 2u;
    unsigned nGlowY = nY + (nH - nGlowH) / 2u;
    UIRawRoundRectAlpha(pBuf, nPitch, nSW, nSH, nGlowX, nGlowY, nGlowW, nGlowH, 16u,
                        UILogicalToRGB565(UI_COLOR_ACCENT), 2u);

    // Cabinet dimensions centered in banner area.
    unsigned nCabH = (nH * 78u) / 100u;
    if (nCabH > 230u) nCabH = 230u;
    unsigned nCabW = (nCabH * 66u) / 100u;
    if (nCabW > nW - 40u) nCabW = nW - 40u;
    unsigned nCabX = nX + (nW - nCabW) / 2u;
    unsigned nCabY = nY + (nH - nCabH) / 2u;

    u16 cBody   = UILogicalToRGB565(COLOR2D(0, 56, 122));
    u16 cDark   = UILogicalToRGB565(COLOR2D(0, 28, 68));
    u16 cBorder = UILogicalToRGB565(UI_COLOR_BORDER);
    u16 cAccent = UILogicalToRGB565(UI_COLOR_ACCENT);
    u16 cIce    = UILogicalToRGB565(UI_COLOR_AMBER);

    // Cabinet body + shadow
    UIRawRoundShadow(pBuf, nPitch, nSW, nSH, nCabX, nCabY, nCabW, nCabH, 10u);
    UIRawRoundGradientV(pBuf, nPitch, nSW, nSH, nCabX, nCabY, nCabW, nCabH, 10u, cBody, cDark);
    UIRawRoundTopHighlight(pBuf, nPitch, nSW, nSH, nCabX, nCabY, nCabW, nCabH, 10u);
    UIRawRoundOutline(pBuf, nPitch, nSW, nSH, nCabX, nCabY, nCabW, nCabH, 10u, cBorder);

    // Glowing marquee bar
    unsigned nMqH = (nCabH * 14u) / 100u;
    unsigned nMqX = nCabX + 10u;
    unsigned nMqY = nCabY + 10u;
    unsigned nMqW = nCabW - 20u;
    UIRawRoundGradientV(pBuf, nPitch, nSW, nSH, nMqX, nMqY, nMqW, nMqH, 5u, cIce, cAccent);
    UIRawRoundOutline(pBuf, nPitch, nSW, nSH, nMqX, nMqY, nMqW, nMqH, 5u, UILogicalToRGB565(UI_COLOR_TEXT));

    // CRT screen bezel
    unsigned nScX = nCabX + 12u;
    unsigned nScY = nMqY + nMqH + 8u;
    unsigned nScW = nCabW - 24u;
    unsigned nScH = (nCabH * 42u) / 100u;
    UIRawRoundGradientV(pBuf, nPitch, nSW, nSH, nScX, nScY, nScW, nScH, 7u,
                        UILogicalToRGB565(COLOR2D(0, 74, 152)),
                        UILogicalToRGB565(COLOR2D(0, 32, 78)));
    // Subtle scanlines inside screen bezel
    u16 cScan = UILogicalToRGB565(COLOR2D(0, 16, 44));
    for (unsigned sy = nScY + 4u; sy + 3u < nScY + nScH; sy += 4u)
    {
        if (sy < nSH)
        {
            u16 *pRow = (u16 *) (pBuf + sy * nPitch);
            for (unsigned sx = nScX + 5u; sx + 5u < nScX + nScW && sx < nSW; sx++)
                pRow[sx] = UIDrawBlendRGB565(pRow[sx], cScan, 5u, 16u);
        }
    }
    UIRawRoundOutline(pBuf, nPitch, nSW, nSH, nScX, nScY, nScW, nScH, 7u, cBorder);

    // Game index centered inside the mini CRT screen
    UIDrawTextAA(
        Graphics,
        (int) (nScX + nScW / 2u),
        (int) (nScY + ((nScH > UIFontXL.nLineHeight) ? ((nScH - UIFontXL.nLineHeight) / 2u) : 0u)),
        UI_COLOR_AMBER,
        pNum,
        UIFontXL,
        C2DGraphics::AlignCenter);

    // Control deck strip + mini joystick & buttons
    unsigned nDeckY = nScY + nScH + 8u;
    unsigned nDeckH = 22u;
    if (nDeckY + nDeckH < nCabY + nCabH - 8u)
    {
        UIRawRoundRect(pBuf, nPitch, nSW, nSH, nCabX + 8u, nDeckY, nCabW - 16u, nDeckH, 5u, cDark);
        UIRawRoundOutline(pBuf, nPitch, nSW, nSH, nCabX + 8u, nDeckY, nCabW - 16u, nDeckH, 5u, cAccent);
        // Joystick ball
        UIRawRoundRect(pBuf, nPitch, nSW, nSH, nCabX + 24u, nDeckY + 5u, 10u, 10u, 5u, cIce);
        // Two arcade buttons
        UIRawRoundRect(pBuf, nPitch, nSW, nSH, nCabX + nCabW - 48u, nDeckY + 6u, 9u, 9u, 4u, cAccent);
        UIRawRoundRect(pBuf, nPitch, nSW, nSH, nCabX + nCabW - 34u, nDeckY + 6u, 9u, 9u, 4u, UILogicalToRGB565(UI_COLOR_TEXT));
    }

    // Manufacturer text tucked below the cabinet
    if (pMfg != 0 && pMfg[0] != '\0' && nCabY + nCabH + 4u + UIFontSmall.nLineHeight < nY + nH)
    {
        UIDrawTextAAFit(
            Graphics,
            (int) (nX + nW / 2u),
            (int) (nCabY + nCabH + 4u),
            nW - 24u,
            UI_COLOR_TEXT_DIM,
            pMfg,
            UIFontSmall,
            C2DGraphics::AlignCenter);
    }
}

#endif
