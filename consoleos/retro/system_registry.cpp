#include "system_registry.h"

#include <string.h>

// Folder name under SD:/roms/<folder>/ directly selects the core in SD:/cores/.
static const TSystemDef s_Systems[] =
{
    { "atari2600", "Atari 2600",     "stella2014",   "SD:/cores/stella2014.core",   ".a26|.bin|.zip",                FALSE, FALSE },
    { "gb",        "Game Boy",       "gambatte",     "SD:/cores/gambatte.core",     ".gb|.zip",                      FALSE, FALSE },
    { "gbc",       "Game Boy Color", "gambatte",     "SD:/cores/gambatte.core",     ".gbc|.gb|.zip",                 FALSE, FALSE },
    { "gba",       "Game Boy Adv.",  "mgba",         "SD:/cores/mgba.core",         ".gba|.zip",                     FALSE, TRUE  },
    { "nes",       "Nintendo NES",   "nestopia",     "SD:/cores/nestopia.core",     ".nes|.fds|.unf|.unif|.zip",     FALSE, TRUE  },
    { "snes",      "Super Nintendo", "snes9x2010",   "SD:/cores/snes9x2010.core",   ".smc|.sfc|.swc|.fig|.zip",      FALSE, FALSE },
    { "megadrive", "Mega Drive",     "picodrive",    "SD:/cores/picodrive.core",    ".md|.gen|.bin|.smd|.zip",       FALSE, FALSE },
    { "sms",       "Master System",  "picodrive",    "SD:/cores/picodrive.core",    ".sms|.zip",                     FALSE, FALSE },
    { "sega32x",   "Sega 32X",       "picodrive",    "SD:/cores/picodrive.core",    ".32x|.bin|.zip",                FALSE, FALSE },
    { "segacd",    "Sega CD",        "picodrive",    "SD:/cores/picodrive.core",    ".cue|.chd|.iso",                TRUE,  TRUE  },
    { "psx",       "PlayStation 1",  "pcsx_rearmed", "SD:/cores/pcsx_rearmed.core", ".cue|.bin|.chd|.pbp|.iso|.m3u", TRUE,  TRUE  },
    { "n64",       "Nintendo 64",    "mupen64plus",  "SD:/cores/mupen64plus.core",  ".n64|.z64|.v64|.zip",           FALSE, FALSE }
};

static const unsigned SYSTEM_COUNT = sizeof(s_Systems) / sizeof(s_Systems[0]);

static char ToLowerChar(char c)
{
    if (c >= 'A' && c <= 'Z')
        return (char) (c + ('a' - 'A'));
    return c;
}

static int StrCmpNoCase(const char *a, const char *b)
{
    if (a == 0 || b == 0)
        return -1;
    while (*a != '\0' && *b != '\0')
    {
        char ca = ToLowerChar(*a++);
        char cb = ToLowerChar(*b++);
        if (ca != cb)
            return (int) (unsigned char) ca - (int) (unsigned char) cb;
    }
    return (int) (unsigned char) ToLowerChar(*a) - (int) (unsigned char) ToLowerChar(*b);
}

unsigned CSystemRegistry::GetCount(void)
{
    return SYSTEM_COUNT;
}

const TSystemDef *CSystemRegistry::GetByIndex(unsigned nIndex)
{
    if (nIndex >= SYSTEM_COUNT)
        return 0;
    return &s_Systems[nIndex];
}

const TSystemDef *CSystemRegistry::FindByFolderName(const char *pFolderName)
{
    if (pFolderName == 0 || pFolderName[0] == '\0')
        return 0;

    for (unsigned i = 0; i < SYSTEM_COUNT; i++)
    {
        if (StrCmpNoCase(s_Systems[i].pId, pFolderName) == 0)
            return &s_Systems[i];
    }
    return 0;
}

const TSystemDef *CSystemRegistry::FindByRomPath(const char *pRomPath)
{
    if (pRomPath == 0 || pRomPath[0] == '\0')
        return 0;

    // Match "SD:/roms/<folder>/..." case-insensitively.
    const char *pMarker = "/roms/";
    const char *pPos = strstr(pRomPath, pMarker);
    if (pPos == 0)
    {
        pPos = strstr(pRomPath, "/ROMS/");
        if (pPos == 0)
            return 0;
    }

    pPos += 6; // Skip "/roms/"
    char Folder[32];
    unsigned nLen = 0;
    while (pPos[nLen] != '\0' && pPos[nLen] != '/' && nLen < sizeof(Folder) - 1)
    {
        Folder[nLen] = pPos[nLen];
        nLen++;
    }
    Folder[nLen] = '\0';
    return FindByFolderName(Folder);
}

boolean CSystemRegistry::IsSupportedExtension(const TSystemDef *pSystem, const char *pFileName)
{
    if (pSystem == 0 || pFileName == 0 || pSystem->pExtensions == 0)
        return FALSE;

    const char *pDot = strrchr(pFileName, '.');
    if (pDot == 0)
        return FALSE;

    const char *pCur = pSystem->pExtensions;
    while (*pCur != '\0')
    {
        const char *pEnd = pCur;
        while (*pEnd != '\0' && *pEnd != '|')
            pEnd++;

        unsigned nExtLen = (unsigned) (pEnd - pCur);
        if (strlen(pDot) == nExtLen)
        {
            boolean bMatch = TRUE;
            for (unsigned i = 0; i < nExtLen; i++)
            {
                if (ToLowerChar(pDot[i]) != ToLowerChar(pCur[i]))
                {
                    bMatch = FALSE;
                    break;
                }
            }
            if (bMatch)
                return TRUE;
        }

        if (*pEnd == '|')
            pCur = pEnd + 1;
        else
            break;
    }

    return FALSE;
}
