#ifndef _consoleos_system_registry_h
#define _consoleos_system_registry_h

#include <circle/types.h>

// Maps a ROM subfolder under SD:/roms/<folder>/ directly to its libretro core
// module under SD:/cores/<core>.core.
struct TSystemDef
{
    const char *pId;            // Short ID & ROM folder name (e.g. "snes")
    const char *pDisplayName;   // Human-readable name (e.g. "Super Nintendo")
    const char *pCoreName;      // Core identifier (e.g. "snes9x2010")
    const char *pCorePath;      // Full SD path (e.g. "SD:/cores/snes9x2010.core")
    const char *pExtensions;    // Pipe-separated lowercase extensions (e.g. ".smc|.sfc|.zip")
    boolean     bNeedFullPath;  // TRUE for CD/disc systems or large ROMs
    boolean     bHasBios;       // TRUE if system commonly uses SD:/bios/
};

class CSystemRegistry
{
public:
    static unsigned GetCount(void);
    static const TSystemDef *GetByIndex(unsigned nIndex);
    static const TSystemDef *FindByFolderName(const char *pFolderName);
    static const TSystemDef *FindByRomPath(const char *pRomPath);
    static boolean IsSupportedExtension(const TSystemDef *pSystem, const char *pFileName);
};

#endif
