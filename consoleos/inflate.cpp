#include "inflate.h"

static const uint16_t s_LengthBase[29] =
{
    3, 4, 5, 6, 7, 8, 9, 10,
    11, 13, 15, 17,
    19, 23, 27, 31,
    35, 43, 51, 59,
    67, 83, 99, 115,
    131, 163, 195, 227,
    258
};

static const uint8_t s_LengthExtra[29] =
{
    0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 1, 1,
    2, 2, 2, 2,
    3, 3, 3, 3,
    4, 4, 4, 4,
    5, 5, 5, 5,
    0
};

static const uint16_t s_DistBase[30] =
{
    1, 2, 3, 4,
    5, 7, 9, 13,
    17, 25, 33, 49,
    65, 97, 129, 193,
    257, 385, 513, 769,
    1025, 1537, 2049, 3073,
    4097, 6145, 8193, 12289,
    16385, 24577
};

static const uint8_t s_DistExtra[30] =
{
    0, 0, 0, 0,
    1, 1, 2, 2,
    3, 3, 4, 4,
    5, 5, 6, 6,
    7, 7, 8, 8,
    9, 9, 10, 10,
    11, 11, 12, 12,
    13, 13
};

static const uint8_t s_CodeLengthOrder[19] =
{
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

static TInflateResult ReadByte(TInflateState *pState, uint8_t *pOut)
{
    if (pState->InPos >= pState->InLen)
    {
        size_t BytesRead = 0;

        if (!pState->pRead(
                pState->pReadContext,
                pState->InBuf,
                sizeof(pState->InBuf),
                &BytesRead))
        {
            return InflateErrInput;
        }

        if (BytesRead == 0)
            return InflateErrEOF;

        pState->InPos = 0;
        pState->InLen = BytesRead;
    }

    *pOut = pState->InBuf[pState->InPos++];
    return InflateOK;
}

static TInflateResult ReadBits(
    TInflateState *pState,
    unsigned nBits,
    uint32_t *pOut)
{
    uint32_t Value = pState->BitBuf;
    unsigned Count = pState->BitCount;

    while (Count < nBits)
    {
        uint8_t Byte = 0;
        TInflateResult Res = ReadByte(pState, &Byte);
        if (Res != InflateOK)
            return Res;

        Value |= (uint32_t) Byte << Count;
        Count += 8;
    }

    *pOut = Value & ((1u << nBits) - 1u);
    pState->BitBuf = Value >> nBits;
    pState->BitCount = Count - nBits;
    return InflateOK;
}

static TInflateResult ReadBit(TInflateState *pState, uint32_t *pOut)
{
    if (pState->BitCount == 0)
    {
        uint8_t Byte = 0;
        TInflateResult Res = ReadByte(pState, &Byte);
        if (Res != InflateOK)
            return Res;

        pState->BitBuf = Byte;
        pState->BitCount = 8;
    }

    *pOut = pState->BitBuf & 1u;
    pState->BitBuf >>= 1;
    pState->BitCount--;
    return InflateOK;
}

static void AlignToByte(TInflateState *pState)
{
    unsigned Drop = pState->BitCount & 7u;
    pState->BitBuf >>= Drop;
    pState->BitCount -= Drop;
}

static TInflateResult ReadAlignedBytes(
    TInflateState *pState,
    uint8_t *pDest,
    unsigned nBytes)
{
    for (unsigned i = 0; i < nBytes; i++)
    {
        if (pState->BitCount >= 8)
        {
            pDest[i] = (uint8_t) (pState->BitBuf & 0xFFu);
            pState->BitBuf >>= 8;
            pState->BitCount -= 8;
        }
        else
        {
            TInflateResult Res = ReadByte(pState, &pDest[i]);
            if (Res != InflateOK)
                return Res;
        }
    }

    return InflateOK;
}

static TInflateResult FlushOutput(TInflateState *pState)
{
    if (pState->WinPos > pState->FlushPos)
    {
        size_t nSize = (size_t) (pState->WinPos - pState->FlushPos);

        if (!pState->pWrite(
                pState->pWriteContext,
                &pState->Window[pState->FlushPos],
                nSize))
        {
            return InflateErrOutput;
        }

        pState->FlushPos = pState->WinPos;
    }

    return InflateOK;
}

static TInflateResult EmitByte(TInflateState *pState, uint8_t Value)
{
    if (pState->TotalOut == 0xFFFFFFFFu)
        return InflateErrOutput;

    pState->Window[pState->WinPos++] = Value;
    pState->TotalOut++;

    if (pState->WinFilled < INFLATE_WINDOW_SIZE)
        pState->WinFilled++;

    if (pState->WinPos == INFLATE_WINDOW_SIZE)
    {
        TInflateResult Res = FlushOutput(pState);
        if (Res != InflateOK)
            return Res;

        pState->WinPos = 0;
        pState->FlushPos = 0;
    }

    return InflateOK;
}

static TInflateResult BuildHuffman(
    TInflateHuffman *pTable,
    const uint8_t *pLengths,
    unsigned nNumSymbols)
{
    for (unsigned len = 0; len <= INFLATE_MAX_BITS; len++)
        pTable->Count[len] = 0;

    for (unsigned sym = 0; sym < nNumSymbols; sym++)
    {
        uint8_t Len = pLengths[sym];
        if (Len > INFLATE_MAX_BITS)
            return InflateErrHuffman;

        pTable->Count[Len]++;
    }

    if (pTable->Count[0] == (int16_t) nNumSymbols)
        return InflateOK;

    int Left = 1;
    for (unsigned len = 1; len <= INFLATE_MAX_BITS; len++)
    {
        Left <<= 1;
        Left -= pTable->Count[len];
        if (Left < 0)
            return InflateErrHuffman;
    }

    int16_t Offset[INFLATE_MAX_BITS + 1];
    Offset[1] = 0;
    for (unsigned len = 1; len < INFLATE_MAX_BITS; len++)
        Offset[len + 1] = (int16_t) (Offset[len] + pTable->Count[len]);

    for (unsigned sym = 0; sym < nNumSymbols; sym++)
    {
        uint8_t Len = pLengths[sym];
        if (Len != 0)
            pTable->Symbol[Offset[Len]++] = (int16_t) sym;
    }

    return InflateOK;
}

static TInflateResult DecodeSymbol(
    TInflateState *pState,
    const TInflateHuffman *pTable,
    int *pSymbol)
{
    int Code = 0;
    int First = 0;
    int Index = 0;

    for (unsigned len = 1; len <= INFLATE_MAX_BITS; len++)
    {
        uint32_t Bit = 0;
        TInflateResult Res = ReadBit(pState, &Bit);
        if (Res != InflateOK)
            return Res;

        Code |= (int) Bit;
        int Count = pTable->Count[len];

        if (Code - Count < First)
        {
            *pSymbol = pTable->Symbol[Index + (Code - First)];
            return InflateOK;
        }

        Index += Count;
        First += Count;
        First <<= 1;
        Code <<= 1;
    }

    return InflateErrSymbol;
}

static TInflateResult DecodeStoredBlock(TInflateState *pState)
{
    AlignToByte(pState);

    uint8_t Header[4];
    TInflateResult Res = ReadAlignedBytes(pState, Header, 4);
    if (Res != InflateOK)
        return Res;

    uint16_t Len = (uint16_t) Header[0] | ((uint16_t) Header[1] << 8);
    uint16_t NLen = (uint16_t) Header[2] | ((uint16_t) Header[3] << 8);

    if ((uint16_t) (Len ^ NLen) != 0xFFFFu)
        return InflateErrStoredLength;

    for (unsigned i = 0; i < Len; i++)
    {
        uint8_t Byte = 0;
        Res = ReadAlignedBytes(pState, &Byte, 1);
        if (Res != InflateOK)
            return Res;

        Res = EmitByte(pState, Byte);
        if (Res != InflateOK)
            return Res;
    }

    return InflateOK;
}

static TInflateResult BuildFixedHuffmanTables(TInflateState *pState)
{
    uint8_t Lengths[INFLATE_MAX_LITLEN];

    unsigned sym = 0;
    for (; sym < 144; sym++) Lengths[sym] = 8;
    for (; sym < 256; sym++) Lengths[sym] = 9;
    for (; sym < 280; sym++) Lengths[sym] = 7;
    for (; sym < 288; sym++) Lengths[sym] = 8;

    TInflateResult Res = BuildHuffman(&pState->LitLen, Lengths, 288);
    if (Res != InflateOK)
        return Res;

    for (sym = 0; sym < 32; sym++) Lengths[sym] = 5;

    return BuildHuffman(&pState->Dist, Lengths, 32);
}

static TInflateResult BuildDynamicHuffmanTables(TInflateState *pState)
{
    uint32_t Value = 0;

    TInflateResult Res = ReadBits(pState, 5, &Value);
    if (Res != InflateOK) return Res;
    unsigned HLit = Value + 257u;

    Res = ReadBits(pState, 5, &Value);
    if (Res != InflateOK) return Res;
    unsigned HDist = Value + 1u;

    Res = ReadBits(pState, 4, &Value);
    if (Res != InflateOK) return Res;
    unsigned HCLen = Value + 4u;

    if (HLit > 286u || HDist > 30u)
        return InflateErrHuffman;

    uint8_t CodeLengths[19];
    for (unsigned i = 0; i < 19; i++)
        CodeLengths[i] = 0;

    for (unsigned i = 0; i < HCLen; i++)
    {
        Res = ReadBits(pState, 3, &Value);
        if (Res != InflateOK) return Res;
        CodeLengths[s_CodeLengthOrder[i]] = (uint8_t) Value;
    }

    // Reuse pState->LitLen temporarily for the code-length Huffman table.
    Res = BuildHuffman(&pState->LitLen, CodeLengths, 19);
    if (Res != InflateOK)
        return Res;

    uint8_t Lengths[INFLATE_MAX_LCODES];
    unsigned Total = HLit + HDist;
    unsigned Index = 0;

    while (Index < Total)
    {
        int Symbol = 0;
        Res = DecodeSymbol(pState, &pState->LitLen, &Symbol);
        if (Res != InflateOK)
            return Res;

        if (Symbol < 16)
        {
            Lengths[Index++] = (uint8_t) Symbol;
        }
        else
        {
            uint8_t RepeatValue = 0;
            unsigned RepeatCount = 0;

            if (Symbol == 16)
            {
                if (Index == 0)
                    return InflateErrHuffman;

                RepeatValue = Lengths[Index - 1];
                Res = ReadBits(pState, 2, &Value);
                if (Res != InflateOK) return Res;
                RepeatCount = 3u + Value;
            }
            else if (Symbol == 17)
            {
                Res = ReadBits(pState, 3, &Value);
                if (Res != InflateOK) return Res;
                RepeatCount = 3u + Value;
            }
            else if (Symbol == 18)
            {
                Res = ReadBits(pState, 7, &Value);
                if (Res != InflateOK) return Res;
                RepeatCount = 11u + Value;
            }
            else
            {
                return InflateErrHuffman;
            }

            if (Index + RepeatCount > Total)
                return InflateErrHuffman;

            while (RepeatCount-- > 0)
                Lengths[Index++] = RepeatValue;
        }
    }

    // End-of-block symbol (256) must have a non-zero code length.
    if (Lengths[256] == 0)
        return InflateErrHuffman;

    Res = BuildHuffman(&pState->LitLen, Lengths, HLit);
    if (Res != InflateOK)
        return Res;

    return BuildHuffman(&pState->Dist, &Lengths[HLit], HDist);
}

static TInflateResult DecodeHuffmanBlock(TInflateState *pState)
{
    for (;;)
    {
        int Symbol = 0;
        TInflateResult Res = DecodeSymbol(pState, &pState->LitLen, &Symbol);
        if (Res != InflateOK)
            return Res;

        if (Symbol < 256)
        {
            Res = EmitByte(pState, (uint8_t) Symbol);
            if (Res != InflateOK)
                return Res;
        }
        else if (Symbol == 256)
        {
            return InflateOK;
        }
        else
        {
            Symbol -= 257;
            if (Symbol < 0 || Symbol >= 29)
                return InflateErrSymbol;

            uint32_t Extra = 0;
            unsigned LenExtraBits = s_LengthExtra[Symbol];
            if (LenExtraBits > 0)
            {
                Res = ReadBits(pState, LenExtraBits, &Extra);
                if (Res != InflateOK)
                    return Res;
            }

            unsigned Length = s_LengthBase[Symbol] + Extra;

            int DistSymbol = 0;
            Res = DecodeSymbol(pState, &pState->Dist, &DistSymbol);
            if (Res != InflateOK)
                return Res;

            if (DistSymbol < 0 || DistSymbol >= 30)
                return InflateErrDistance;

            unsigned DistExtraBits = s_DistExtra[DistSymbol];
            Extra = 0;
            if (DistExtraBits > 0)
            {
                Res = ReadBits(pState, DistExtraBits, &Extra);
                if (Res != InflateOK)
                    return Res;
            }

            unsigned Distance = s_DistBase[DistSymbol] + Extra;
            if (Distance == 0 || Distance > pState->WinFilled)
                return InflateErrDistance;

            for (unsigned i = 0; i < Length; i++)
            {
                uint32_t SrcPos =
                    (pState->WinPos + INFLATE_WINDOW_SIZE - Distance)
                    & (INFLATE_WINDOW_SIZE - 1u);

                Res = EmitByte(pState, pState->Window[SrcPos]);
                if (Res != InflateOK)
                    return Res;
            }
        }
    }
}

TInflateResult InflateStream(
    TInflateState *pState,
    TInflateReadCallback pRead,
    void *pReadContext,
    TInflateWriteCallback pWrite,
    void *pWriteContext,
    uint32_t *pTotalOut)
{
    if (pTotalOut != 0)
        *pTotalOut = 0;

    if (pState == 0 || pRead == 0 || pWrite == 0)
        return InflateErrArg;

    pState->pRead = pRead;
    pState->pReadContext = pReadContext;
    pState->pWrite = pWrite;
    pState->pWriteContext = pWriteContext;

    pState->InPos = 0;
    pState->InLen = 0;
    pState->BitBuf = 0;
    pState->BitCount = 0;
    pState->WinPos = 0;
    pState->FlushPos = 0;
    pState->WinFilled = 0;
    pState->TotalOut = 0;

    uint32_t BFinal = 0;
    TInflateResult Res = InflateOK;

    do
    {
        Res = ReadBits(pState, 1, &BFinal);
        if (Res != InflateOK)
            return Res;

        uint32_t BType = 0;
        Res = ReadBits(pState, 2, &BType);
        if (Res != InflateOK)
            return Res;

        if (BType == 0)
        {
            Res = DecodeStoredBlock(pState);
        }
        else if (BType == 1)
        {
            Res = BuildFixedHuffmanTables(pState);
            if (Res == InflateOK)
                Res = DecodeHuffmanBlock(pState);
        }
        else if (BType == 2)
        {
            Res = BuildDynamicHuffmanTables(pState);
            if (Res == InflateOK)
                Res = DecodeHuffmanBlock(pState);
        }
        else
        {
            Res = InflateErrBlockType;
        }

        if (Res != InflateOK)
            return Res;
    }
    while (BFinal == 0);

    Res = FlushOutput(pState);
    if (Res != InflateOK)
        return Res;

    if (pTotalOut != 0)
        *pTotalOut = pState->TotalOut;

    return InflateOK;
}

const char *InflateResultString(TInflateResult Result)
{
    switch (Result)
    {
    case InflateOK:              return "OK";
    case InflateErrArg:          return "BAD ARG";
    case InflateErrInput:        return "IO ERROR";
    case InflateErrOutput:       return "OUT ERROR";
    case InflateErrEOF:          return "UNEXPECTED EOF";
    case InflateErrBlockType:    return "BAD BLOCK TYPE";
    case InflateErrStoredLength: return "BAD STORED LEN";
    case InflateErrHuffman:      return "BAD HUFFMAN";
    case InflateErrSymbol:       return "BAD SYMBOL";
    case InflateErrDistance:     return "BAD DISTANCE";
    default:                     return "UNKNOWN";
    }
}
