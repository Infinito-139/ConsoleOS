#ifndef _consoleos_core_abi_h
#define _consoleos_core_abi_h

#include <stddef.h>
#include <stdint.h>

#include "libretro.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CONSOLEOS_CORE_ABI_VERSION 2u

// Host services provided by the ConsoleOS kernel to dynamically loaded .core
// ELF modules. Cores are compiled as position-independent ARM32 ELF shared
// objects (ET_DYN) with -fPIC and loaded into an RWX arena in RAM.
typedef struct TCoreHostAPI
{
    uint32_t nAbiVersion;
    uint32_t nStructSize;

    // Heap allocation (backed by Circle / newlib)
    void *(*malloc_fn)(size_t size);
    void *(*calloc_fn)(size_t nmemb, size_t size);
    void *(*realloc_fn)(void *ptr, size_t size);
    void  (*free_fn)(void *ptr);
    void *(*memalign_fn)(size_t alignment, size_t size);

    // Executable memory arena (for ARM dynarecs such as picodrive / pcsx_rearmed)
    void *(*exec_alloc_fn)(uintptr_t size);
    void  (*exec_free_fn)(void *ptr);
    void  (*exec_reset_fn)(void);
    void  (*flush_icache_fn)(void *start, void *end);

    // Timing / CPU info
    int64_t  (*get_time_usec_fn)(void);
    uint64_t (*get_perf_counter_fn)(void);
    uint64_t (*get_core_amount_fn)(void);

    // Logging
    void (*log_fn)(int level, const char *fmt, ...);

    // Minimal C stdio / file access routed through ConsoleOS FatFS/newlib
    void  *(*fopen_fn)(const char *path, const char *mode);
    int    (*fclose_fn)(void *stream);
    size_t (*fread_fn)(void *ptr, size_t size, size_t nmemb, void *stream);
    size_t (*fwrite_fn)(const void *ptr, size_t size, size_t nmemb, void *stream);
    int    (*fseek_fn)(void *stream, long offset, int whence);
    long   (*ftell_fn)(void *stream);
    int    (*feof_fn)(void *stream);
    int    (*ferror_fn)(void *stream);
    int    (*fflush_fn)(void *stream);
    int    (*remove_fn)(const char *path);
    int    (*rename_fn)(const char *oldpath, const char *newpath);

    // Optional multi-core worker dispatch (Cores 0, 2, 3 on Pi 3B).
    void (*parallel_run_fn)(void (*task)(unsigned worker_id));
} TCoreHostAPI;

// Entry point exported by every ConsoleOS .core module (set as ELF e_entry).
// Receives the host service table and returns its libretro core API table.
typedef const struct retro_core_api *(*TCoreEntryFn)(const TCoreHostAPI *pHost);

#ifdef __cplusplus
}
#endif

#endif
