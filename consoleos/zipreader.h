#ifndef _zipreader_h
#define _zipreader_h

#include <circle/logger.h>
#include <circle/types.h>
#ifdef ARCADEOS_HAS_MAME2003PLUS
#include <wrap_fatfs.h>
#else
#include <fatfs/ff.h>
#endif

#define ZIP_INVENTORY_MAX_FILES   512
#define ZIP_INVENTORY_MAX_ENTRIES 128
#define ZIP_INVENTORY_PATH_SIZE   512
#define ZIP_INVENTORY_NAME_SIZE   256

struct TZipFileRecord
{
    char Path[ZIP_INVENTORY_PATH_SIZE];
    unsigned nEntryCount;
    boolean bValid;
};

struct TZipEntryRecord
{
    unsigned nFileIndex;
    char Name[ZIP_INVENTORY_NAME_SIZE];
    WORD Method;
    DWORD CRC32;
    DWORD CompressedSize;
    DWORD UncompressedSize;
    DWORD DataOffset;
    boolean bEncrypted;
};

struct TZipInventory
{
    TZipFileRecord Files[ZIP_INVENTORY_MAX_FILES];
    TZipEntryRecord Entries[ZIP_INVENTORY_MAX_ENTRIES];

    unsigned nFileCount;
    unsigned nEntryCount;

    boolean bTruncated;
};

typedef boolean (*TZipDataCallback)(
    void *pContext,
    const BYTE *pData,
    unsigned nSize);

class CZipReader
{
public:
    explicit CZipReader(CLogger *pLogger);

    boolean Inspect(
        const char *pPath,
        unsigned *pEntryCount,
        TZipInventory *pInventory,
        unsigned nFileIndex);

    // Streams entry bytes (STORE method 0 or DEFLATE method 8) to pCallback
    // BEFORE verifying the final CRC-32. Callers must discard streamed data
    // if this returns FALSE.
    boolean Extract(
        const TZipInventory *pInventory,
        unsigned nEntryIndex,
        TZipDataCallback pCallback,
        void *pContext);

    // Streams stored (method 0) entry bytes to pCallback BEFORE verifying
    // the final CRC-32. Callers must discard streamed data if this returns FALSE.
    boolean ExtractStored(
        const TZipInventory *pInventory,
        unsigned nEntryIndex,
        TZipDataCallback pCallback,
        void *pContext);

private:
    static WORD Read16(const BYTE *pData);
    static DWORD Read32(const BYTE *pData);

    static void EnsureCRC32Table(void);
    static DWORD UpdateCRC32(DWORD CRC, const BYTE *pData, unsigned nSize);

    static boolean ReadAt(
        FIL *pFile,
        FSIZE_t Offset,
        void *pBuffer,
        UINT nSize);

    boolean FindEndRecord(
        FIL *pFile,
        FSIZE_t FileSize,
        FSIZE_t *pEndOffset,
        BYTE *pRecord);

private:
    CLogger *m_pLogger;
};

#endif
