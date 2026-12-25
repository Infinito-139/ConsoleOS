#ifndef _arcadeos_png_loader_h
#define _arcadeos_png_loader_h

#include <circle/2dgraphics.h>
#include <circle/types.h>

#define PNG_THUMB_MAX_W 640u
#define PNG_THUMB_MAX_H 480u

struct TThumbImage
{
    boolean bValid;
    unsigned nWidth;
    unsigned nHeight;
    u16 *pPixels; // RGB565 (pointing to static storage inside png_loader.cpp)
};

// Loads a PNG thumbnail from SD:/thumbnails/ matching a game's title or romname
// (supports libretro-thumbnails/MAME naming: Named_Snaps, Named_Titles, Named_Boxarts).
// Handles non-interlaced PNG color types 0, 2, 3 (PLTE+tRNS), 4, and 6.
class CPngLoader
{
public:
    static boolean LoadThumbnailForGame(
        const char *pTitle,
        const char *pRomPath,
        u16 BgColorRGB565,
        TThumbImage *pOut);

    static void DrawFit(
        C2DGraphics &Graphics,
        const TThumbImage &Img,
        unsigned nX,
        unsigned nY,
        unsigned nW,
        unsigned nH);
};

#endif
