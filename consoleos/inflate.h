#ifndef _arcadeos_inflate_h
#define _arcadeos_inflate_h

#include <stddef.h>
#include <stdint.h>

#define INFLATE_WINDOW_SIZE 32768u
#define INFLATE_INBUF_SIZE  1024u
#define INFLATE_MAX_BITS    15u
#define INFLATE_MAX_LITLEN  288u
#define INFLATE_MAX_DIST    32u
#define INFLATE_MAX_LCODES  (286u + 30u)

enum TInflateResult
{
    InflateOK = 0,
    InflateErrArg,
    InflateErrInput,
    InflateErrOutput,
    InflateErrEOF,
    InflateErrBlockType,
    InflateErrStoredLength,
    InflateErrHuffman,
    InflateErrSymbol,
    InflateErrDistance
};

typedef int (*TInflateReadCallback)(
    void *pContext,
    uint8_t *pBuffer,
    size_t nMaxSize,
    size_t *pBytesRead);

typedef int (*TInflateWriteCallback)(
    void *pContext,
    const uint8_t *pData,
    size_t nSize);

struct TInflateHuffman
{
    int16_t Count[INFLATE_MAX_BITS + 1];
    int16_t Symbol[INFLATE_MAX_LITLEN];
};

// Kept as an explicit struct so callers can place it in static/.bss memory
// instead of allocating ~35 KB on the bare-metal stack.
struct TInflateState
{
    TInflateReadCallback pRead;
    void *pReadContext;
    TInflateWriteCallback pWrite;
    void *pWriteContext;

    uint8_t InBuf[INFLATE_INBUF_SIZE];
    size_t InPos;
    size_t InLen;

    uint32_t BitBuf;
    unsigned BitCount;

    uint8_t Window[INFLATE_WINDOW_SIZE];
    uint32_t WinPos;
    uint32_t FlushPos;
    uint32_t WinFilled;

    uint32_t TotalOut;

    TInflateHuffman LitLen;
    TInflateHuffman Dist;
};

TInflateResult InflateStream(
    TInflateState *pState,
    TInflateReadCallback pRead,
    void *pReadContext,
    TInflateWriteCallback pWrite,
    void *pWriteContext,
    uint32_t *pTotalOut);

const char *InflateResultString(TInflateResult Result);

#endif
