#ifndef _arcadeos_gamedb_h
#define _arcadeos_gamedb_h

#include <circle/types.h>

#define GAMEDB_FLAG_CLONE    0x01u
#define GAMEDB_FLAG_VERTICAL 0x02u
#define GAMEDB_FLAG_GOOD     0x04u
#define GAMEDB_FLAG_FIGHT6   0x08u

struct TGameDBRecord
{
    unsigned nNameOff;
    unsigned nDescOff;
    unsigned nMfgOff;
    unsigned nCatOff;
    unsigned short nYear;
    unsigned char nPlayers;
    unsigned char nFlags;
};

struct TGameMetadata
{
    const char *pName;
    const char *pTitle;
    const char *pManufacturer;
    const char *pCategory;
    unsigned nYear;
    unsigned nPlayers;
    boolean bClone;
    boolean bVertical;
    boolean bGood;
    boolean bFight6;
};

class CGameDB
{
public:
    // Looks up metadata by ZIP path (e.g. "SD:/roms/mk2.zip") or romname ("mk2").
    static boolean Lookup(const char *pPathOrName, TGameMetadata *pOut);

    // Returns display title from DB, or falls back to base filename if missing.
    static const char *GetDisplayTitle(const char *pPathOrName, char *pFallbackBuf, unsigned nBufSize);

    static unsigned GetCount(void);
};

extern const unsigned g_GameDBCount;
extern const char g_GameDBStrings[];
extern const TGameDBRecord g_GameDBRecords[];

#endif
