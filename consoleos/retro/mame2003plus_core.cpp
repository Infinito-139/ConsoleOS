#include "mame2003plus_core.h"

#ifdef ARCADEOS_HAS_MAME2003PLUS

#include <circle/memorymap.h>
#include <circle/synchronize.h>
#include <circle/timer.h>
#include <malloc.h>
#include <stdint.h>
#include <string.h>

// 16 MB executable RWX arena for bare-metal SLJIT ARM32 JIT (ADSP-2105, SH-2,
// SH-3, MIPS3). Circle marks heap sections as Execute-Never (XN, bit 4), so we
// clear bit 4 on the 1 MB L1 descriptors covering this aligned arena and flush
// TLB/caches once on initialization.
static const uint32_t JIT_POOL_SIZE = 16u * 1024u * 1024u;
static uint8_t *s_pJitPool = 0;
static uint32_t s_nJitOffset = 0;

static void EnsureJitPool(void)
{
    if (s_pJitPool != 0)
        return;

    uint8_t *pMem = (uint8_t *) memalign(0x100000u, JIT_POOL_SIZE);
    if (pMem == 0)
        return;

    volatile u32 *pPT = (volatile u32 *) MEM_PAGE_TABLE1;
    u32 nStartIdx = ((u32) (uintptr) pMem) >> 20;
    u32 nCount = JIT_POOL_SIZE >> 20;

    for (u32 i = 0; i < nCount; i++)
    {
        u32 nDesc = pPT[nStartIdx + i];
        pPT[nStartIdx + i] = nDesc & ~0x10u; // Clear XN (Execute-Never)
    }

    CleanAndInvalidateDataCacheRange((u32) (uintptr) &pPT[nStartIdx], nCount * sizeof(u32));
    DataSyncBarrier();
    // Invalidate unified TLB, instruction cache, and branch target cache.
    asm volatile ("mcr p15, 0, %0, c8, c7, 0" : : "r" (0) : "memory");
    InvalidateInstructionCache();
    FlushBranchTargetCache();
    DataSyncBarrier();
    InstructionSyncBarrier();

    s_pJitPool = pMem;
    s_nJitOffset = 0;
}

extern "C" void *sljit_malloc_exec(uintptr_t nSize)
{
    EnsureJitPool();
    if (s_pJitPool == 0 || nSize == 0)
        return 0;

    uintptr_t nAligned = (nSize + 15u) & ~(uintptr_t) 15u;
    if (nAligned > JIT_POOL_SIZE - s_nJitOffset)
        return 0;

    void *pPtr = s_pJitPool + s_nJitOffset;
    s_nJitOffset += (uint32_t) nAligned;
    return pPtr;
}

extern "C" void sljit_free_exec(void *pPtr)
{
    (void) pPtr;
}

extern "C" void arcadeos_jit_reset(void)
{
    s_nJitOffset = 0;
}

void ResetMame2003PlusJitPool(void)
{
    arcadeos_jit_reset();
}

extern "C" {
int64_t cpu_features_get_time_usec(void)
{
    CTimer *pTimer = CTimer::Get();
    return (pTimer != 0) ? (int64_t) pTimer->GetClockTicks() : 0;
}

uint64_t cpu_features_get_perf_counter(void)
{
    CTimer *pTimer = CTimer::Get();
    return (pTimer != 0) ? (uint64_t) pTimer->GetClockTicks() : 0;
}

uint64_t cpu_features_get_core_amount(void)
{
    return 1;
}

uint64_t cpu_features_get_thread_count(void)
{
    return 1;
}
}

extern "C" {
void     retro_set_environment(retro_environment_t);
void     retro_set_video_refresh(retro_video_refresh_t);
void     retro_set_audio_sample(retro_audio_sample_t);
void     retro_set_audio_sample_batch(retro_audio_sample_batch_t);
void     retro_set_input_poll(retro_input_poll_t);
void     retro_set_input_state(retro_input_state_t);

unsigned retro_api_version(void);
void     retro_get_system_info(struct retro_system_info *info);
void     retro_get_system_av_info(struct retro_system_av_info *info);

void     retro_init(void);
void     retro_deinit(void);
void     retro_reset(void);
void     retro_run(void);
int      retro_load_game(const struct retro_game_info *game);
void     retro_unload_game(void);
void     retro_set_controller_port_device(unsigned port, unsigned device);
}

static const retro_core_api s_Mame2003PlusAPI =
{
    retro_set_environment,
    retro_set_video_refresh,
    retro_set_audio_sample,
    retro_set_audio_sample_batch,
    retro_set_input_poll,
    retro_set_input_state,
    retro_api_version,
    retro_get_system_info,
    retro_get_system_av_info,
    retro_init,
    retro_deinit,
    retro_reset,
    retro_run,
    retro_load_game,
    retro_unload_game,
    retro_set_controller_port_device
};

const retro_core_api *GetMame2003PlusCoreAPI(void)
{
    return &s_Mame2003PlusAPI;
}

#endif // ARCADEOS_HAS_MAME2003PLUS
