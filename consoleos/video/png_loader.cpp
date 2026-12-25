#include "png_loader.h"
#include "../inflate.h"

#ifdef ARCADEOS_HAS_MAME2003PLUS
#include <wrap_fatfs.h>
#else
#include <fatfs/ff.h>
#endif

#include <string.h>

static const unsigned MAX_PNG_BYTES = 1024u * 1024u;
static const unsigned MAX_SRC_SCANLINE = 2048u * 4u + 1u;

static u8 s_PngBuf[MAX_PNG_BYTES];
static u8 s_RowPrev[MAX_SRC_SCANLINE];
static u8 s_RowCur[MAX_SRC_SCANLINE];
static u16 s_ThumbPixels[PNG_THUMB_MAX_W * PNG_THUMB_MAX_H];
static TInflateState s_PngInflate;

static inline u32 ReadBE32(const u8 *p)
{
    return ((u32) p[0] << 24) | ((u32) p[1] << 16) | ((u32) p[2] << 8) | (u32) p[3];
}

static inline u16 PackRGB565(u32 r, u32 g, u32 b)
{
    return (u16) (((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | ((b & 0xF8u) >> 3));
}

static inline u16 BlendOverBg(u32 r, u32 g, u32 b, u32 a, u32 bgR, u32 bgG, u32 bgB)
{
    if (a >= 255u) return PackRGB565(r, g, b);
    if (a == 0u)   return PackRGB565(bgR, bgG, bgB);
    u32 inv = 255u - a;
    u32 rr = (r * a + bgR * inv) / 255u;
    u32 gg = (g * a + bgG * inv) / 255u;
    u32 bb = (b * a + bgB * inv) / 255u;
    return PackRGB565(rr, gg, bb);
}

static inline u8 PaethPredictor(int a, int b, int c)
{
    int p = a + b - c;
    int pa = (p >= a) ? (p - a) : (a - p);
    int pb = (p >= b) ? (p - b) : (b - p);
    int pc = (p >= c) ? (p - c) : (c - p);
    if (pa <= pb && pa <= pc) return (u8) a;
    if (pb <= pc) return (u8) b;
    return (u8) c;
}

struct TIdatChunk
{
    u32 nOff;
    u32 nLen;
};

struct TPngReadCtx
{
    const TIdatChunk *pChunks;
    unsigned nChunkCount;
    unsigned nCurChunk;
    u32 nCurPos;
    boolean bSkippedZlib;
    u8 nSkipLeft;
};

static int PngIdatRead(void *pContext, uint8_t *pBuffer, size_t nMaxSize, size_t *pBytesRead)
{
    TPngReadCtx *pCtx = (TPngReadCtx *) pContext;
    size_t nTotal = 0;

    while (nTotal < nMaxSize)
    {
        while (pCtx->nCurChunk < pCtx->nChunkCount
               && pCtx->nCurPos >= pCtx->pChunks[pCtx->nCurChunk].nLen)
        {
            pCtx->nCurChunk++;
            pCtx->nCurPos = 0;
        }
        if (pCtx->nCurChunk >= pCtx->nChunkCount)
            break;

        const TIdatChunk &Ch = pCtx->pChunks[pCtx->nCurChunk];
        u32 nAvail = Ch.nLen - pCtx->nCurPos;
        const u8 *pSrc = s_PngBuf + Ch.nOff + pCtx->nCurPos;

        if (!pCtx->bSkippedZlib)
        {
            u32 nDrop = (nAvail < pCtx->nSkipLeft) ? nAvail : pCtx->nSkipLeft;
            pCtx->nCurPos += nDrop;
            pCtx->nSkipLeft = (u8) (pCtx->nSkipLeft - nDrop);
            if (pCtx->nSkipLeft == 0)
                pCtx->bSkippedZlib = TRUE;
            continue;
        }

        size_t nCopy = nMaxSize - nTotal;
        if (nCopy > nAvail) nCopy = nAvail;
        memcpy(pBuffer + nTotal, pSrc, nCopy);
        pCtx->nCurPos += (u32) nCopy;
        nTotal += nCopy;
    }

    *pBytesRead = nTotal;
    return 1;
}

struct TPngWriteCtx
{
    unsigned nSrcW;
    unsigned nSrcH;
    unsigned nDstW;
    unsigned nDstH;
    u8 nBitDepth;
    u8 nColorType;
    unsigned nBpp;        // bytes per pixel for filter predictor
    unsigned nRowBytes;   // raw bytes per scanline (excluding filter byte)
    unsigned nCurRowPos;
    unsigned nCurSrcY;
    unsigned nNextDstY;
    boolean bHasError;

    u8 Palette[256][3];
    u8 PaletteAlpha[256];
    unsigned nPaletteCount;

    u32 nBgR, nBgG, nBgB;
    u16 SrcXMap[PNG_THUMB_MAX_W];
};

static void DecodeAndStoreRow(TPngWriteCtx *pCtx)
{
    unsigned nFilter = s_RowCur[0];
    u8 *pCur = s_RowCur + 1;
    const u8 *pPrev = s_RowPrev + 1;
    unsigned nLen = pCtx->nRowBytes;
    unsigned nBpp = pCtx->nBpp;

    switch (nFilter)
    {
    case 0: break;
    case 1: // Sub
        for (unsigned i = nBpp; i < nLen; i++)
            pCur[i] = (u8) (pCur[i] + pCur[i - nBpp]);
        break;
    case 2: // Up
        if (pCtx->nCurSrcY > 0)
        {
            for (unsigned i = 0; i < nLen; i++)
                pCur[i] = (u8) (pCur[i] + pPrev[i]);
        }
        break;
    case 3: // Average
        for (unsigned i = 0; i < nLen; i++)
        {
            unsigned a = (i >= nBpp) ? pCur[i - nBpp] : 0u;
            unsigned b = (pCtx->nCurSrcY > 0) ? pPrev[i] : 0u;
            pCur[i] = (u8) (pCur[i] + ((a + b) >> 1));
        }
        break;
    case 4: // Paeth
        for (unsigned i = 0; i < nLen; i++)
        {
            int a = (i >= nBpp) ? pCur[i - nBpp] : 0;
            int b = (pCtx->nCurSrcY > 0) ? pPrev[i] : 0;
            int c = (pCtx->nCurSrcY > 0 && i >= nBpp) ? pPrev[i - nBpp] : 0;
            pCur[i] = (u8) (pCur[i] + PaethPredictor(a, b, c));
        }
        break;
    default:
        pCtx->bHasError = TRUE;
        return;
    }

    // Emit all destination rows mapped to this source row (handles both up/down scale)
    while (pCtx->nNextDstY < pCtx->nDstH)
    {
        unsigned nWantSrcY = (pCtx->nNextDstY * pCtx->nSrcH) / pCtx->nDstH;
        if (nWantSrcY > pCtx->nCurSrcY)
            break;

        u16 *pDst = s_ThumbPixels + pCtx->nNextDstY * pCtx->nDstW;
        for (unsigned dx = 0; dx < pCtx->nDstW; dx++)
        {
            unsigned sx = pCtx->SrcXMap[dx];
            u32 r = 0, g = 0, b = 0, a = 255;

            if (pCtx->nColorType == 2 && pCtx->nBitDepth == 8) // RGB
            {
                const u8 *px = pCur + sx * 3u;
                r = px[0]; g = px[1]; b = px[2];
            }
            else if (pCtx->nColorType == 6 && pCtx->nBitDepth == 8) // RGBA
            {
                const u8 *px = pCur + sx * 4u;
                r = px[0]; g = px[1]; b = px[2]; a = px[3];
            }
            else if (pCtx->nColorType == 3) // Indexed palette (1/2/4/8-bit)
            {
                unsigned idx = 0;
                if (pCtx->nBitDepth == 8)
                    idx = pCur[sx];
                else if (pCtx->nBitDepth == 4)
                    idx = (pCur[sx >> 1] >> ((1u - (sx & 1u)) * 4u)) & 0x0Fu;
                else if (pCtx->nBitDepth == 2)
                    idx = (pCur[sx >> 2] >> ((3u - (sx & 3u)) * 2u)) & 0x03u;
                else if (pCtx->nBitDepth == 1)
                    idx = (pCur[sx >> 3] >> (7u - (sx & 7u))) & 0x01u;

                if (idx < pCtx->nPaletteCount)
                {
                    r = pCtx->Palette[idx][0];
                    g = pCtx->Palette[idx][1];
                    b = pCtx->Palette[idx][2];
                    a = pCtx->PaletteAlpha[idx];
                }
            }
            else if (pCtx->nColorType == 0) // Grayscale
            {
                unsigned v = 0;
                if (pCtx->nBitDepth == 8)
                    v = pCur[sx];
                else if (pCtx->nBitDepth == 4)
                    v = ((pCur[sx >> 1] >> ((1u - (sx & 1u)) * 4u)) & 0x0Fu) * 17u;
                else if (pCtx->nBitDepth == 2)
                    v = ((pCur[sx >> 2] >> ((3u - (sx & 3u)) * 2u)) & 0x03u) * 85u;
                else if (pCtx->nBitDepth == 1)
                    v = ((pCur[sx >> 3] >> (7u - (sx & 7u))) & 0x01u) ? 255u : 0u;
                r = g = b = v;
            }
            else if (pCtx->nColorType == 4 && pCtx->nBitDepth == 8) // Gray+Alpha
            {
                const u8 *px = pCur + sx * 2u;
                r = g = b = px[0];
                a = px[1];
            }

            pDst[dx] = BlendOverBg(r, g, b, a, pCtx->nBgR, pCtx->nBgG, pCtx->nBgB);
        }
        pCtx->nNextDstY++;
    }

    memcpy(s_RowPrev + 1, pCur, nLen);
    pCtx->nCurSrcY++;
}

static int PngWriteCallback(void *pContext, const uint8_t *pData, size_t nSize)
{
    TPngWriteCtx *pCtx = (TPngWriteCtx *) pContext;
    if (pCtx->bHasError)
        return 0;

    unsigned nStride = pCtx->nRowBytes + 1u;
    size_t nPos = 0;

    while (nPos < nSize && pCtx->nCurSrcY < pCtx->nSrcH)
    {
        size_t nNeed = nStride - pCtx->nCurRowPos;
        size_t nAvail = nSize - nPos;
        size_t nTake = (nAvail < nNeed) ? nAvail : nNeed;
        memcpy(s_RowCur + pCtx->nCurRowPos, pData + nPos, nTake);
        pCtx->nCurRowPos += (unsigned) nTake;
        nPos += nTake;

        if (pCtx->nCurRowPos == nStride)
        {
            DecodeAndStoreRow(pCtx);
            pCtx->nCurRowPos = 0;
            if (pCtx->bHasError)
                return 0;
        }
    }

    return 1;
}

static boolean DecodePngFile(const char *pPath, u16 BgColorRGB565, TThumbImage *pOut)
{
    FIL File;
    if (f_open(&File, pPath, FA_READ) != FR_OK)
        return FALSE;

    FSIZE_t nFileSize = f_size(&File);
    if (nFileSize < 33 || nFileSize > MAX_PNG_BYTES)
    {
        f_close(&File);
        return FALSE;
    }

    UINT nRead = 0;
    FRESULT Res = f_read(&File, s_PngBuf, (UINT) nFileSize, &nRead);
    f_close(&File);
    if (Res != FR_OK || nRead != (UINT) nFileSize)
        return FALSE;

    static const u8 s_Sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    if (memcmp(s_PngBuf, s_Sig, 8) != 0)
        return FALSE;

    TIdatChunk Chunks[64];
    unsigned nChunkCount = 0;
    boolean bHasIHDR = FALSE;
    u32 nSrcW = 0, nSrcH = 0;
    u8 nBitDepth = 0, nColorType = 0, nInterlace = 0;

    static TPngWriteCtx s_WriteCtx;
    memset(&s_WriteCtx, 0, sizeof(s_WriteCtx));
    for (unsigned i = 0; i < 256; i++)
        s_WriteCtx.PaletteAlpha[i] = 255;

    u32 nPos = 8;
    while (nPos + 12 <= nRead)
    {
        u32 nLen = ReadBE32(s_PngBuf + nPos);
        const u8 *pType = s_PngBuf + nPos + 4;
        u32 nDataOff = nPos + 8;
        if (nDataOff + nLen + 4 > nRead)
            break;

        if (memcmp(pType, "IHDR", 4) == 0 && nLen >= 13)
        {
            nSrcW = ReadBE32(s_PngBuf + nDataOff);
            nSrcH = ReadBE32(s_PngBuf + nDataOff + 4);
            nBitDepth = s_PngBuf[nDataOff + 8];
            nColorType = s_PngBuf[nDataOff + 9];
            nInterlace = s_PngBuf[nDataOff + 12];
            bHasIHDR = TRUE;
        }
        else if (memcmp(pType, "PLTE", 4) == 0)
        {
            unsigned nCnt = nLen / 3u;
            if (nCnt > 256u) nCnt = 256u;
            for (unsigned i = 0; i < nCnt; i++)
            {
                s_WriteCtx.Palette[i][0] = s_PngBuf[nDataOff + i * 3u];
                s_WriteCtx.Palette[i][1] = s_PngBuf[nDataOff + i * 3u + 1u];
                s_WriteCtx.Palette[i][2] = s_PngBuf[nDataOff + i * 3u + 2u];
            }
            s_WriteCtx.nPaletteCount = nCnt;
        }
        else if (memcmp(pType, "tRNS", 4) == 0 && nColorType == 3)
        {
            unsigned nCnt = (nLen <= 256u) ? nLen : 256u;
            for (unsigned i = 0; i < nCnt; i++)
                s_WriteCtx.PaletteAlpha[i] = s_PngBuf[nDataOff + i];
        }
        else if (memcmp(pType, "IDAT", 4) == 0)
        {
            if (nChunkCount < 64u)
            {
                Chunks[nChunkCount].nOff = nDataOff;
                Chunks[nChunkCount].nLen = nLen;
                nChunkCount++;
            }
        }
        else if (memcmp(pType, "IEND", 4) == 0)
        {
            break;
        }

        nPos = nDataOff + nLen + 4;
    }

    if (!bHasIHDR || nChunkCount == 0 || nSrcW == 0 || nSrcH == 0 || nInterlace != 0)
        return FALSE;

    unsigned nChannels = 0;
    switch (nColorType)
    {
    case 0: nChannels = 1; break;
    case 2: nChannels = 3; break;
    case 3: nChannels = 1; break;
    case 4: nChannels = 2; break;
    case 6: nChannels = 4; break;
    default: return FALSE;
    }

    if (nBitDepth != 8 && !(nBitDepth == 1 || nBitDepth == 2 || nBitDepth == 4))
        return FALSE;
    if ((nColorType == 2 || nColorType == 4 || nColorType == 6) && nBitDepth != 8)
        return FALSE;

    unsigned nBitsPerPixel = nChannels * nBitDepth;
    unsigned nRowBytes = (nSrcW * nBitsPerPixel + 7u) / 8u;
    if (nRowBytes + 1u > MAX_SRC_SCANLINE)
        return FALSE;

    // Fit decoded thumbnail into PNG_THUMB_MAX_W x PNG_THUMB_MAX_H preserving aspect ratio.
    unsigned nDstW = nSrcW;
    unsigned nDstH = nSrcH;
    if (nDstW > PNG_THUMB_MAX_W)
    {
        nDstH = (nDstH * PNG_THUMB_MAX_W) / nDstW;
        nDstW = PNG_THUMB_MAX_W;
    }
    if (nDstH > PNG_THUMB_MAX_H)
    {
        nDstW = (nDstW * PNG_THUMB_MAX_H) / nDstH;
        nDstH = PNG_THUMB_MAX_H;
    }
    if (nDstW == 0) nDstW = 1;
    if (nDstH == 0) nDstH = 1;

    s_WriteCtx.nSrcW = nSrcW;
    s_WriteCtx.nSrcH = nSrcH;
    s_WriteCtx.nDstW = nDstW;
    s_WriteCtx.nDstH = nDstH;
    s_WriteCtx.nBitDepth = nBitDepth;
    s_WriteCtx.nColorType = nColorType;
    s_WriteCtx.nBpp = (nBitsPerPixel >= 8u) ? (nBitsPerPixel / 8u) : 1u;
    s_WriteCtx.nRowBytes = nRowBytes;
    s_WriteCtx.nBgR = ((BgColorRGB565 >> 11) & 0x1Fu) * 255u / 31u;
    s_WriteCtx.nBgG = ((BgColorRGB565 >> 5) & 0x3Fu) * 255u / 63u;
    s_WriteCtx.nBgB = (BgColorRGB565 & 0x1Fu) * 255u / 31u;

    for (unsigned dx = 0; dx < nDstW; dx++)
        s_WriteCtx.SrcXMap[dx] = (u16) ((dx * nSrcW) / nDstW);

    memset(s_RowPrev, 0, nRowBytes + 1u);

    TPngReadCtx ReadCtx;
    ReadCtx.pChunks = Chunks;
    ReadCtx.nChunkCount = nChunkCount;
    ReadCtx.nCurChunk = 0;
    ReadCtx.nCurPos = 0;
    ReadCtx.bSkippedZlib = FALSE;
    ReadCtx.nSkipLeft = 2; // standard zlib header (CMF + FLG)

    uint32_t nOut = 0;
    TInflateResult InfRes = InflateStream(
        &s_PngInflate,
        PngIdatRead,
        &ReadCtx,
        PngWriteCallback,
        &s_WriteCtx,
        &nOut);

    if (InfRes != InflateOK || s_WriteCtx.bHasError || s_WriteCtx.nNextDstY == 0)
        return FALSE;

    pOut->bValid = TRUE;
    pOut->nWidth = nDstW;
    pOut->nHeight = s_WriteCtx.nNextDstY;
    pOut->pPixels = s_ThumbPixels;
    return TRUE;
}

static void SanitizeLibretroName(const char *pIn, char *pOut, unsigned nOutSize, boolean bStripParens)
{
    if (pOut == 0 || nOutSize == 0)
        return;

    pOut[0] = '\0';
    if (pIn == 0)
        return;

    unsigned nOut = 0;
    for (unsigned i = 0; pIn[i] != '\0' && nOut + 1 < nOutSize; i++)
    {
        char c = pIn[i];
        if (bStripParens && c == '(')
            break;

        // Official libretro-thumbnails forbidden filename replacement rule
        if (c == '&' || c == '*' || c == '/' || c == ':' || c == '`'
            || c == '<' || c == '>' || c == '?' || c == '\\' || c == '|' || c == '"')
        {
            c = '_';
        }
        pOut[nOut++] = c;
    }

    while (nOut > 0 && pOut[nOut - 1] == ' ')
        nOut--;
    pOut[nOut] = '\0';
}

static void ExtractBaseNoExt(const char *pPath, char *pOut, unsigned nOutSize)
{
    if (pOut == 0 || nOutSize == 0)
        return;
    pOut[0] = '\0';
    if (pPath == 0)
        return;

    const char *pBase = pPath;
    for (unsigned i = 0; pPath[i] != '\0'; i++)
    {
        if (pPath[i] == '/' || pPath[i] == '\\')
            pBase = &pPath[i + 1];
    }

    unsigned nLen = strlen(pBase);
    if (nLen > 4 && pBase[nLen - 4] == '.')
        nLen -= 4;
    if (nLen >= nOutSize)
        nLen = nOutSize - 1;
    memcpy(pOut, pBase, nLen);
    pOut[nLen] = '\0';
}

static void BuildThumbPath(const char *pName, char *pOut, unsigned nOutSize)
{
    static const char Prefix[] = "SD:/thumbnails/";
    static const char Suffix[] = ".png";

    pOut[0] = '\0';
    unsigned nPos = 0;
    for (unsigned i = 0; Prefix[i] != '\0' && nPos + 1 < nOutSize; i++)
        pOut[nPos++] = Prefix[i];
    for (unsigned i = 0; pName[i] != '\0' && nPos + 1 < nOutSize; i++)
        pOut[nPos++] = pName[i];
    for (unsigned i = 0; Suffix[i] != '\0' && nPos + 1 < nOutSize; i++)
        pOut[nPos++] = Suffix[i];
    pOut[nPos] = '\0';
}

boolean CPngLoader::LoadThumbnailForGame(
    const char *pTitle,
    const char *pRomPath,
    u16 BgColorRGB565,
    TThumbImage *pOut)
{
    if (pOut == 0)
        return FALSE;

    pOut->bValid = FALSE;
    pOut->nWidth = 0;
    pOut->nHeight = 0;
    pOut->pPixels = 0;

    char Name[192];
    char Path[224];

    // 1. Exact libretro-thumbnails name (from mame2003-plus.xml title)
    if (pTitle != 0 && pTitle[0] != '\0')
    {
        SanitizeLibretroName(pTitle, Name, sizeof(Name), FALSE);
        if (Name[0] != '\0')
        {
            BuildThumbPath(Name, Path, sizeof(Path));
            if (DecodePngFile(Path, BgColorRGB565, pOut))
                return TRUE;
        }
    }

    // 2. Fallback: ROM short name (e.g. SD:/thumbnails/mk2.png)
    if (pRomPath != 0 && pRomPath[0] != '\0')
    {
        ExtractBaseNoExt(pRomPath, Name, sizeof(Name));
        if (Name[0] != '\0')
        {
            BuildThumbPath(Name, Path, sizeof(Path));
            if (DecodePngFile(Path, BgColorRGB565, pOut))
                return TRUE;
        }
    }

    // 3. Fallback: title without revision parentheses
    if (pTitle != 0 && pTitle[0] != '\0')
    {
        SanitizeLibretroName(pTitle, Name, sizeof(Name), TRUE);
        if (Name[0] != '\0')
        {
            BuildThumbPath(Name, Path, sizeof(Path));
            if (DecodePngFile(Path, BgColorRGB565, pOut))
                return TRUE;
        }
    }

    return FALSE;
}

void CPngLoader::DrawFit(
    C2DGraphics &Graphics,
    const TThumbImage &Img,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH)
{
    if (!Img.bValid || Img.pPixels == 0 || Img.nWidth == 0 || Img.nHeight == 0
        || nW == 0 || nH == 0)
        return;

    u16 *pBuf = (u16 *) Graphics.GetBuffer();
    if (pBuf == 0)
        return;

    unsigned nScreenW = Graphics.GetWidth();
    unsigned nScreenH = Graphics.GetHeight();

    // Preserve thumbnail aspect ratio inside (nX, nY, nW, nH)
    unsigned nDrawW = nW;
    unsigned nDrawH = (nW * Img.nHeight) / Img.nWidth;
    if (nDrawH > nH)
    {
        nDrawH = nH;
        nDrawW = (nH * Img.nWidth) / Img.nHeight;
    }
    if (nDrawW == 0) nDrawW = 1;
    if (nDrawH == 0) nDrawH = 1;

    unsigned nOffX = nX + (nW - nDrawW) / 2u;
    unsigned nOffY = nY + (nH - nDrawH) / 2u;

    for (unsigned y = 0; y < nDrawH; y++)
    {
        unsigned dy = nOffY + y;
        if (dy >= nScreenH)
            break;

        unsigned sy = (y * Img.nHeight) / nDrawH;
        const u16 *pSrcRow = Img.pPixels + sy * Img.nWidth;
        u16 *pDstRow = pBuf + dy * nScreenW + nOffX;

        for (unsigned x = 0; x < nDrawW; x++)
        {
            if (nOffX + x >= nScreenW)
                break;
            unsigned sx = (x * Img.nWidth) / nDrawW;
            pDstRow[x] = pSrcRow[sx];
        }
    }
}
