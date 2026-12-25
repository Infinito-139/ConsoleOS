#ifndef _consoleos_core_loader_h
#define _consoleos_core_loader_h

#include <circle/logger.h>
#include <circle/types.h>

#include "core_abi.h"
#include "libretro.h"

class CCoreLoader
{
public:
    CCoreLoader(CLogger *pLogger);
    ~CCoreLoader(void);

    // Loads a position-independent ARM32 ELF module (SD:/cores/<name>.core)
    // into an RWX RAM arena, applies R_ARM_RELATIVE relocations, flushes
    // caches/TLB, invokes its entry point with the ConsoleOS host API, and
    // returns the core's libretro API table.
    typedef void (*TCoreProgressFn)(void *pCtx, const char *pStage, const char *pDetail);

    const retro_core_api *LoadCore(
        const char *pCorePath,
        TCoreProgressFn pProgress = 0,
        void *pProgressCtx = 0);

    // Unloads the currently active core reference and resets the dynarec pool.
    void UnloadCore(void);

    // Returns the path of the currently loaded core, or empty string if none.
    const char *GetLoadedPath(void) const;
    const char *GetLastError(void) const;

    // Resets the shared RWX dynarec pool (safe only when no core code runs).
    static void ResetExecPool(void);

    // Builds/returns the global host API table passed to loaded cores.
    static const TCoreHostAPI *GetHostAPI(void);

    // Sets the global logger used by core host logging callbacks.
    static void SetHostLogger(CLogger *pLogger);

private:
    boolean EnsureArena(unsigned nRequiredSize);
    static void MakeRegionRWX(void *pAddr, unsigned nSize);
    static void FlushCodeRegion(void *pAddr, unsigned nSize);

private:
    CLogger *m_pLogger;
    u8 *m_pArenaRaw;
    u8 *m_pArena;
    unsigned m_nArenaSize;
    unsigned m_nLoadedSize;
    const retro_core_api *m_pLoadedAPI;
    char m_LoadedPath[128];
    char m_LastError[96];
};

#endif
