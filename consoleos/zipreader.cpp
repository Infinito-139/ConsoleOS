#include "zipreader.h"
#include "inflate.h"

#include <stdint.h>

static const char FromZipReader[] = "ZIP";

static const DWORD ZIP_EOCD_SIGNATURE = 0x06054B50;
static const DWORD ZIP_CENTRAL_SIGNATURE = 0x02014B50;

static const unsigned ZIP_EOCD_SIZE = 22;
static const unsigned ZIP_MAX_COMMENT = 65535;
static const unsigned ZIP_MAX_EOCD_SEARCH = ZIP_EOCD_SIZE + ZIP_MAX_COMMENT;
static const unsigned ZIP_CENTRAL_SIZE = 46;
static const unsigned ZIP_MAX_ENTRIES = 128;
static const unsigned ZIP_MAX_FILENAME = 255;
static const unsigned ZIP_SEARCH_BUFFER = 512;

static DWORD s_CRC32Table[256];
static boolean s_bCRC32TableReady = FALSE;
static TInflateState s_InflateState;

struct TZipInflateIO
{
    FIL *pFile;
    DWORD Remaining;
    DWORD CRC;
    DWORD OutputSize;
    DWORD ExpectedSize;
    TZipDataCallback pCallback;
    void *pCallbackContext;
};

static int ZipInflateRead(
    void *pContext,
    uint8_t *pBuffer,
    size_t nMaxSize,
    size_t *pBytesRead)
{
    TZipInflateIO *pIO = (TZipInflateIO *) pContext;
    if (pIO == 0 || pBytesRead == 0)
        return 0;

    *pBytesRead = 0;

    if (pIO->Remaining == 0 || nMaxSize == 0)
        return 1;

    UINT Request = (UINT) nMaxSize;
    if (Request > pIO->Remaining)
        Request = (UINT) pIO->Remaining;

    UINT BytesRead = 0;
    FRESULT Result = f_read(pIO->pFile, pBuffer, Request, &BytesRead);
    if (Result != FR_OK || BytesRead != Request)
        return 0;

    pIO->Remaining -= BytesRead;
    *pBytesRead = (size_t) BytesRead;
    return 1;
}

static void LogZip(
    CLogger *pLogger,
    TLogSeverity Severity,
    const char *pMessage,
    const char *pArg = 0)
{
    if (pLogger == 0)
        return;

    if (pArg != 0)
        pLogger->Write(FromZipReader, Severity, pMessage, pArg);
    else
        pLogger->Write(FromZipReader, Severity, pMessage);
}

void CZipReader::EnsureCRC32Table(void)
{
    if (s_bCRC32TableReady)
        return;

    for (unsigned i = 0; i < 256; i++)
    {
        DWORD Value = i;

        for (unsigned Bit = 0; Bit < 8; Bit++)
        {
            Value = (Value >> 1)
                ^ ((Value & 1) ? 0xEDB88320u : 0u);
        }

        s_CRC32Table[i] = Value;
    }

    s_bCRC32TableReady = TRUE;
}

DWORD CZipReader::UpdateCRC32(DWORD CRC, const BYTE *pData, unsigned nSize)
{
    for (unsigned i = 0; i < nSize; i++)
    {
        CRC = s_CRC32Table[(CRC ^ pData[i]) & 0xFFu] ^ (CRC >> 8);
    }

    return CRC;
}

static int ZipInflateWrite(
    void *pContext,
    const uint8_t *pData,
    size_t nSize)
{
    TZipInflateIO *pIO = (TZipInflateIO *) pContext;
    if (pIO == 0)
        return 0;

    if (nSize > (size_t) (pIO->ExpectedSize - pIO->OutputSize))
        return 0;

    for (size_t i = 0; i < nSize; i++)
    {
        pIO->CRC = s_CRC32Table[(pIO->CRC ^ pData[i]) & 0xFFu] ^ (pIO->CRC >> 8);
    }

    if (!pIO->pCallback(pIO->pCallbackContext, pData, (unsigned) nSize))
        return 0;

    pIO->OutputSize += (DWORD) nSize;
    return 1;
}

CZipReader::CZipReader(CLogger *pLogger)
:
    m_pLogger(pLogger)
{
}

WORD CZipReader::Read16(const BYTE *pData)
{
    return (WORD) (
        (unsigned) pData[0] |
        ((unsigned) pData[1] << 8));
}

DWORD CZipReader::Read32(const BYTE *pData)
{
    return (DWORD) (
        (unsigned) pData[0] |
        ((unsigned) pData[1] << 8) |
        ((unsigned) pData[2] << 16) |
        ((unsigned) pData[3] << 24));
}

boolean CZipReader::ReadAt(
    FIL *pFile,
    FSIZE_t Offset,
    void *pBuffer,
    UINT nSize)
{
    if (f_lseek(pFile, Offset) != FR_OK)
        return FALSE;

    UINT nRead = 0;

    if (f_read(pFile, pBuffer, nSize, &nRead) != FR_OK)
        return FALSE;

    return nRead == nSize;
}

boolean CZipReader::FindEndRecord(
    FIL *pFile,
    FSIZE_t FileSize,
    FSIZE_t *pEndOffset,
    BYTE *pRecord)
{
    if (FileSize < ZIP_EOCD_SIZE)
        return FALSE;

    BYTE Buffer[ZIP_SEARCH_BUFFER];
    FSIZE_t SearchLimit = FileSize > ZIP_MAX_EOCD_SEARCH
        ? FileSize - ZIP_MAX_EOCD_SEARCH : 0;
    FSIZE_t Cursor = FileSize;

    while (Cursor > SearchLimit)
    {
        FSIZE_t Available = Cursor - SearchLimit;
        FSIZE_t Start = Available > sizeof(Buffer)
            ? Cursor - sizeof(Buffer) : SearchLimit;

        UINT nLength = (UINT) (Cursor - Start);

        if (!ReadAt(pFile, Start, Buffer, nLength))
            return FALSE;

        if (nLength >= ZIP_EOCD_SIZE)
        {
            int i = (int) nLength - (int) ZIP_EOCD_SIZE;

            for (; i >= 0; i--)
            {
                if (Read32(&Buffer[i]) != ZIP_EOCD_SIGNATURE)
                    continue;

                WORD CommentLength = Read16(&Buffer[i + 20]);

                uint64_t AbsoluteEnd =
                    (uint64_t) Start + (unsigned) i +
                    ZIP_EOCD_SIZE + CommentLength;

                if (AbsoluteEnd != FileSize)
                    continue;

                *pEndOffset = Start + (unsigned) i;

                for (unsigned j = 0; j < ZIP_EOCD_SIZE; j++)
                    pRecord[j] = Buffer[i + j];

                return TRUE;
            }
        }

        if (Start <= SearchLimit)
            break;

        // Tres bytes de sobreposicao entre blocos para nao partir a assinatura.
        Cursor = Start + 3;
    }

    return FALSE;
}

boolean CZipReader::Inspect(
    const char *pPath,
    unsigned *pEntryCount,
    TZipInventory *pInventory,
    unsigned nFileIndex)
{
    if (pEntryCount != 0)
        *pEntryCount = 0;

    if (pPath == 0 ||
        pPath[0] == '\0' ||
        pInventory == 0 ||
        nFileIndex >= ZIP_INVENTORY_MAX_FILES ||
        nFileIndex != pInventory->nFileCount ||
        pInventory->nEntryCount > ZIP_INVENTORY_MAX_ENTRIES)
        return FALSE;

    TZipFileRecord *pFileRecord =
        &pInventory->Files[nFileIndex];

    pFileRecord->Path[0] = '\0';
    pFileRecord->nEntryCount = 0;
    pFileRecord->bValid = FALSE;

    unsigned PathLength = 0;

    while (pPath[PathLength] != '\0')
    {
        if (PathLength >= ZIP_INVENTORY_PATH_SIZE - 1)
        {
            pFileRecord->Path[0] = '\0';
            return FALSE;
        }

        pFileRecord->Path[PathLength] = pPath[PathLength];
        PathLength++;
    }

    pFileRecord->Path[PathLength] = '\0';

    unsigned InventoryStart = pInventory->nEntryCount;
    unsigned nStored = 0;
    boolean bCapacityExceeded = FALSE;

    FIL File;
    FRESULT Result = f_open(&File, pPath, FA_READ);

    if (Result != FR_OK)
    {
        if (m_pLogger != 0)
        {
            m_pLogger->Write(
                FromZipReader,
                LogWarning,
                "Cannot open ZIP: %s (error %d)",
                pPath,
                (int) Result);
        }
        return FALSE;
    }

    boolean bValid = FALSE;
    FSIZE_t FileSize = f_size(&File);
    FSIZE_t EndOffset = 0;
    BYTE EndRecord[ZIP_EOCD_SIZE];

    if (!FindEndRecord(
            &File,
            FileSize,
            &EndOffset,
            EndRecord))
    {
        LogZip(
            m_pLogger,
            LogWarning,
            "Invalid ZIP or EOCD not found: %s",
            pPath);
    }
    else
    {
        WORD DiskNumber = Read16(&EndRecord[4]);
        WORD CentralDisk = Read16(&EndRecord[6]);
        WORD EntriesOnDisk = Read16(&EndRecord[8]);
        WORD TotalEntries = Read16(&EndRecord[10]);
        DWORD CentralSize = Read32(&EndRecord[12]);
        DWORD CentralOffset = Read32(&EndRecord[16]);

        if (DiskNumber != 0 ||
            CentralDisk != 0 ||
            EntriesOnDisk != TotalEntries)
        {
            LogZip(
                m_pLogger,
                LogWarning,
                "Multi-disk ZIP not supported: %s",
                pPath);
        }
        else if (TotalEntries == 0xFFFF ||
                 CentralSize == 0xFFFFFFFF ||
                 CentralOffset == 0xFFFFFFFF)
        {
            LogZip(
                m_pLogger,
                LogWarning,
                "ZIP64 archive not supported: %s",
                pPath);
        }
        else if (TotalEntries > ZIP_MAX_ENTRIES ||
                 (uint64_t) CentralOffset + CentralSize > EndOffset)
        {
            LogZip(
                m_pLogger,
                LogWarning,
                "ZIP central directory invalid or too large: %s",
                pPath);
        }
        else
        {
            uint64_t Position = CentralOffset;
            uint64_t CentralEnd =
                (uint64_t) CentralOffset + CentralSize;

            unsigned nListed = 0;
            bValid = TRUE;

            for (unsigned Entry = 0;
                 Entry < TotalEntries;
                 Entry++)
            {
                BYTE Header[ZIP_CENTRAL_SIZE];

                if (Position + ZIP_CENTRAL_SIZE > CentralEnd ||
                    !ReadAt(
                        &File,
                        (FSIZE_t) Position,
                        Header,
                        ZIP_CENTRAL_SIZE))
                {
                    bValid = FALSE;
                    break;
                }

                if (Read32(Header) != ZIP_CENTRAL_SIGNATURE)
                {
                    bValid = FALSE;
                    break;
                }

                WORD Flags = Read16(&Header[8]);
                WORD Method = Read16(&Header[10]);
                DWORD CRC32 = Read32(&Header[16]);
                DWORD CompressedSize = Read32(&Header[20]);
                DWORD UncompressedSize = Read32(&Header[24]);
                WORD NameLength = Read16(&Header[28]);
                WORD ExtraLength = Read16(&Header[30]);
                WORD CommentLength = Read16(&Header[32]);
                WORD StartDisk = Read16(&Header[34]);
                DWORD LocalOffset = Read32(&Header[42]);

                uint64_t NextPosition =
                    Position + ZIP_CENTRAL_SIZE +
                    NameLength + ExtraLength + CommentLength;

                if (NameLength == 0 ||
                    NameLength > ZIP_MAX_FILENAME ||
                    NextPosition > CentralEnd ||
                    StartDisk != 0 ||
                    CompressedSize == 0xFFFFFFFF ||
                    UncompressedSize == 0xFFFFFFFF ||
                    LocalOffset == 0xFFFFFFFF)
                {
                    bValid = FALSE;
                    break;
                }

                char Filename[ZIP_MAX_FILENAME + 1];

                if (!ReadAt(
                        &File,
                        (FSIZE_t) (Position + ZIP_CENTRAL_SIZE),
                        Filename,
                        NameLength))
                {
                    bValid = FALSE;
                    break;
                }

                Filename[NameLength] = '\0';

                // Ler e validar o cabecalho local da entrada.
                BYTE LocalHeader[30];

                if (!ReadAt(
                        &File,
                        (FSIZE_t) LocalOffset,
                        LocalHeader,
                        sizeof(LocalHeader)) ||
                    Read32(LocalHeader) != 0x04034B50)
                {
                    bValid = FALSE;
                    break;
                }

                WORD LocalFlags = Read16(&LocalHeader[6]);
                WORD LocalMethod = Read16(&LocalHeader[8]);
                WORD LocalNameLength = Read16(&LocalHeader[26]);
                WORD LocalExtraLength = Read16(&LocalHeader[28]);

                uint64_t DataOffset =
                    (uint64_t) LocalOffset + sizeof(LocalHeader) +
                    LocalNameLength + LocalExtraLength;

                if (LocalOffset > CentralOffset ||
                    sizeof(LocalHeader) > CentralOffset - LocalOffset ||
                    LocalNameLength != NameLength ||
                    LocalMethod != Method ||
                    LocalFlags != Flags ||
                    DataOffset > CentralOffset ||
                    CompressedSize > CentralOffset - DataOffset)
                {
                    bValid = FALSE;
                    break;
                }

                char LocalFilename[ZIP_MAX_FILENAME];

                if (!ReadAt(
                        &File,
                        (FSIZE_t) (LocalOffset + sizeof(LocalHeader)),
                        LocalFilename,
                        LocalNameLength))
                {
                    bValid = FALSE;
                    break;
                }

                for (unsigned i = 0; i < NameLength; i++)
                {
                    if (LocalFilename[i] != Filename[i])
                    {
                        bValid = FALSE;
                        break;
                    }
                }

                if (!bValid)
                    break;

                if (pInventory->nEntryCount <
                    ZIP_INVENTORY_MAX_ENTRIES)
                {
                    TZipEntryRecord *pRecord =
                        &pInventory->Entries[pInventory->nEntryCount];

                    pRecord->nFileIndex = nFileIndex;

                    for (unsigned i = 0; i < NameLength; i++)
                        pRecord->Name[i] = Filename[i];

                    pRecord->Name[NameLength] = '\0';
                    pRecord->Method = Method;
                    pRecord->CRC32 = CRC32;
                    pRecord->CompressedSize = CompressedSize;
                    pRecord->UncompressedSize = UncompressedSize;
                    pRecord->DataOffset = (DWORD) DataOffset;
                    pRecord->bEncrypted = (Flags & 1) != 0;

                    pInventory->nEntryCount++;
                    nStored++;
                }
                else
                {
                    bCapacityExceeded = TRUE;
                }

                const char *pMethodName =
                    Method == 0 ? "STORE" :
                    Method == 8 ? "DEFLATE" : "UNSUPPORTED";

                if (m_pLogger != 0)
                {
                    m_pLogger->Write(
                        FromZipReader,
                        LogNotice,
                        "ZIP: %s C:%u U:%u M:%s",
                        Filename,
                        (unsigned) CompressedSize,
                        (unsigned) UncompressedSize,
                        pMethodName);

                    m_pLogger->Write(
                        FromZipReader,
                        LogNotice,
                        "ZIP: CRC:%08X DATA:%u%s",
                        (unsigned) CRC32,
                        (unsigned) DataOffset,
                        (Flags & 1) ? " ENCRYPTED" : "");
                }

                Position = NextPosition;
                nListed++;
            }

            // A Central Directory deve terminar exatamente
            // apos a ultima entrada declarada.
            if (bValid && Position != CentralEnd)
                bValid = FALSE;

            if (!bValid)
            {
                pInventory->nEntryCount = InventoryStart;
                pFileRecord->nEntryCount = 0;
                pFileRecord->bValid = FALSE;

                LogZip(
                    m_pLogger,
                    LogWarning,
                    "Invalid ZIP central directory: %s",
                    pPath);
            }
            else
            {
                pFileRecord->nEntryCount = nStored;
                pFileRecord->bValid = TRUE;

                if (bCapacityExceeded)
                    pInventory->bTruncated = TRUE;

                if (pEntryCount != 0)
                    *pEntryCount = nListed;

                if (m_pLogger != 0)
                {
                    m_pLogger->Write(
                        FromZipReader,
                        LogNotice,
                        "ZIP inspected: %u entries, %u listed: %s",
                        (unsigned) TotalEntries,
                        nListed,
                        pPath);
                }
            }
        }
    }

    f_close(&File);
    return bValid;
}

boolean CZipReader::Extract(
    const TZipInventory *pInventory,
    unsigned nEntryIndex,
    TZipDataCallback pCallback,
    void *pContext)
{
    if (pInventory == 0 || pCallback == 0)
        return FALSE;

    if (pInventory->nFileCount > ZIP_INVENTORY_MAX_FILES
        || pInventory->nEntryCount > ZIP_INVENTORY_MAX_ENTRIES
        || nEntryIndex >= pInventory->nEntryCount)
        return FALSE;

    const TZipEntryRecord *pEntry =
        &pInventory->Entries[nEntryIndex];

    if (pEntry->nFileIndex >= pInventory->nFileCount)
        return FALSE;

    const TZipFileRecord *pFileRecord =
        &pInventory->Files[pEntry->nFileIndex];

    if (!pFileRecord->bValid)
        return FALSE;

    unsigned PathLength = 0;

    while (PathLength < ZIP_INVENTORY_PATH_SIZE
           && pFileRecord->Path[PathLength] != '\0')
    {
        PathLength++;
    }

    if (PathLength == 0 || PathLength >= ZIP_INVENTORY_PATH_SIZE)
        return FALSE;

    if (pEntry->bEncrypted)
        return FALSE;

    if (pEntry->Method == 0)
    {
        return ExtractStored(pInventory, nEntryIndex, pCallback, pContext);
    }

    if (pEntry->Method != 8)
    {
        if (m_pLogger != 0)
        {
            m_pLogger->Write(
                FromZipReader,
                LogWarning,
                "ZIP extract: unsupported method %u",
                (unsigned) pEntry->Method);
        }

        return FALSE;
    }

    FIL File;

    FRESULT Result = f_open(
        &File,
        pFileRecord->Path,
        FA_READ);

    if (Result != FR_OK)
    {
        if (m_pLogger != 0)
        {
            m_pLogger->Write(
                FromZipReader,
                LogWarning,
                "ZIP extract: open failed (%u)",
                (unsigned) Result);
        }

        return FALSE;
    }

    EnsureCRC32Table();

    boolean bSuccess = FALSE;
    TInflateResult InflateRes = InflateErrArg;

    FSIZE_t FileSize = f_size(&File);

    uint64_t DataEnd =
        (uint64_t) pEntry->DataOffset
        + (uint64_t) pEntry->CompressedSize;

    if (DataEnd <= (uint64_t) FileSize
        && f_lseek(&File, (FSIZE_t) pEntry->DataOffset) == FR_OK)
    {
        TZipInflateIO IO;
        IO.pFile = &File;
        IO.Remaining = pEntry->CompressedSize;
        IO.CRC = 0xFFFFFFFFu;
        IO.OutputSize = 0;
        IO.ExpectedSize = pEntry->UncompressedSize;
        IO.pCallback = pCallback;
        IO.pCallbackContext = pContext;

        uint32_t TotalOut = 0;

        InflateRes = InflateStream(
            &s_InflateState,
            ZipInflateRead,
            &IO,
            ZipInflateWrite,
            &IO,
            &TotalOut);

        DWORD FinalCRC = IO.CRC ^ 0xFFFFFFFFu;

        if (InflateRes == InflateOK
            && TotalOut == pEntry->UncompressedSize
            && FinalCRC == pEntry->CRC32)
        {
            bSuccess = TRUE;
        }
    }

    f_close(&File);

    if (m_pLogger != 0)
    {
        if (bSuccess)
        {
            m_pLogger->Write(
                FromZipReader,
                LogNotice,
                "ZIP inflated: entry %u, size %u",
                nEntryIndex,
                (unsigned) pEntry->UncompressedSize);
        }
        else
        {
            m_pLogger->Write(
                FromZipReader,
                LogWarning,
                "ZIP inflate failed: entry %u (%s)",
                nEntryIndex,
                InflateResultString(InflateRes));
        }
    }

    return bSuccess;
}

boolean CZipReader::ExtractStored(
    const TZipInventory *pInventory,
    unsigned nEntryIndex,
    TZipDataCallback pCallback,
    void *pContext)
{
    if (pInventory == 0 || pCallback == 0)
        return FALSE;

    if (pInventory->nFileCount > ZIP_INVENTORY_MAX_FILES
        || pInventory->nEntryCount > ZIP_INVENTORY_MAX_ENTRIES
        || nEntryIndex >= pInventory->nEntryCount)
        return FALSE;

    const TZipEntryRecord *pEntry =
        &pInventory->Entries[nEntryIndex];

    if (pEntry->nFileIndex >= pInventory->nFileCount)
        return FALSE;

    const TZipFileRecord *pFileRecord =
        &pInventory->Files[pEntry->nFileIndex];

    if (!pFileRecord->bValid)
        return FALSE;

    unsigned PathLength = 0;

    while (PathLength < ZIP_INVENTORY_PATH_SIZE
           && pFileRecord->Path[PathLength] != '\0')
    {
        PathLength++;
    }

    if (PathLength == 0 || PathLength >= ZIP_INVENTORY_PATH_SIZE)
        return FALSE;

    if (pEntry->bEncrypted || pEntry->Method != 0)
        return FALSE;

    if (pEntry->CompressedSize != pEntry->UncompressedSize)
        return FALSE;

    FIL File;

    FRESULT Result = f_open(
        &File,
        pFileRecord->Path,
        FA_READ);

    if (Result != FR_OK)
    {
        if (m_pLogger != 0)
        {
            m_pLogger->Write(
                FromZipReader,
                LogWarning,
                "ZIP extract: open failed (%u)",
                (unsigned) Result);
        }

        return FALSE;
    }

    EnsureCRC32Table();

    boolean bSuccess = FALSE;

    FSIZE_t FileSize = f_size(&File);

    uint64_t DataEnd =
        (uint64_t) pEntry->DataOffset
        + (uint64_t) pEntry->CompressedSize;

    if (DataEnd <= (uint64_t) FileSize
        && f_lseek(&File, (FSIZE_t) pEntry->DataOffset) == FR_OK)
    {
        BYTE Buffer[1024];

        DWORD CRC = 0xFFFFFFFFu;
        DWORD Remaining = pEntry->CompressedSize;

        bSuccess = TRUE;

        while (Remaining > 0)
        {
            UINT Request = Remaining > sizeof(Buffer)
                ? (UINT) sizeof(Buffer)
                : (UINT) Remaining;

            UINT BytesRead = 0;

            Result = f_read(
                &File,
                Buffer,
                Request,
                &BytesRead);

            if (Result != FR_OK || BytesRead != Request)
            {
                bSuccess = FALSE;
                break;
            }

            CRC = UpdateCRC32(CRC, Buffer, BytesRead);

            if (!pCallback(pContext, Buffer, BytesRead))
            {
                bSuccess = FALSE;
                break;
            }

            Remaining -= BytesRead;
        }

        CRC ^= 0xFFFFFFFFu;

        if (bSuccess && CRC != pEntry->CRC32)
            bSuccess = FALSE;
    }

    f_close(&File);

    if (m_pLogger != 0)
    {
        if (bSuccess)
        {
            m_pLogger->Write(
                FromZipReader,
                LogNotice,
                "ZIP extracted: entry %u, size %u",
                nEntryIndex,
                (unsigned) pEntry->UncompressedSize);
        }
        else
        {
            m_pLogger->Write(
                FromZipReader,
                LogWarning,
                "ZIP extraction failed: entry %u",
                nEntryIndex);
        }
    }

    return bSuccess;
}
