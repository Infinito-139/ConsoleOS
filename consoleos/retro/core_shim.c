#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

#include "core_abi.h"
#include "libretro.h"

/* Standard libretro symbols implemented by the core. */
extern void     retro_set_environment(retro_environment_t);
extern void     retro_set_video_refresh(retro_video_refresh_t);
extern void     retro_set_audio_sample(retro_audio_sample_t);
extern void     retro_set_audio_sample_batch(retro_audio_sample_batch_t);
extern void     retro_set_input_poll(retro_input_poll_t);
extern void     retro_set_input_state(retro_input_state_t);

extern unsigned retro_api_version(void);
extern void     retro_get_system_info(struct retro_system_info *info);
extern void     retro_get_system_av_info(struct retro_system_av_info *info);

extern void     retro_init(void);
extern void     retro_deinit(void);
extern void     retro_reset(void);
extern void     retro_run(void);
extern int      retro_load_game(const struct retro_game_info *game);
extern void     retro_unload_game(void);
extern void     retro_set_controller_port_device(unsigned port, unsigned device);
extern void    *retro_get_memory_data(unsigned id);
extern size_t   retro_get_memory_size(unsigned id);

/* Linker-provided constructor bounds from core.ld. */
typedef void (*init_fn_t)(void);
extern init_fn_t __consoleos_init_start[];
extern init_fn_t __consoleos_init_end[];

static const TCoreHostAPI *s_pHost = 0;

static const struct retro_core_api s_CoreAPI =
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
    retro_set_controller_port_device,
    retro_get_memory_data,
    retro_get_memory_size
};

__attribute__((section(".text.consoleos_core_entry"), visibility("default")))
const struct retro_core_api *consoleos_core_entry(const TCoreHostAPI *pHost)
{
    if (pHost == 0 || pHost->nAbiVersion != CONSOLEOS_CORE_ABI_VERSION)
        return 0;

    s_pHost = pHost;

    /* Run C++ static constructors now that relocations are done. */
    unsigned nTotal = (unsigned) (__consoleos_init_end - __consoleos_init_start);
    for (unsigned i = 0; i < nTotal; i++)
    {
        init_fn_t fn = __consoleos_init_start[i];
        if (fn != 0)
        {
            if (s_pHost->log_fn != 0)
                s_pHost->log_fn(RETRO_LOG_INFO, "%u/%u fn=0x%08X", i + 1u, nTotal, (unsigned) (uintptr_t) fn);
            fn();
        }
    }

    if (s_pHost->log_fn != 0)
        s_pHost->log_fn(RETRO_LOG_INFO, "DONE %u/%u", nTotal, nTotal);

    return &s_CoreAPI;
}

/* Fast basic memory primitives (circle-stdlib's libc.a expects Circle to supply them). */
void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *) dst;
    const uint8_t *s = (const uint8_t *) src;
    while (n >= 4 && (((uintptr_t) d | (uintptr_t) s) & 3u) == 0u)
    {
        *(uint32_t *) d = *(const uint32_t *) s;
        d += 4;
        s += 4;
        n -= 4;
    }
    while (n--)
        *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *) dst;
    uint8_t v = (uint8_t) c;
    if (n >= 4 && ((uintptr_t) d & 3u) == 0u)
    {
        uint32_t w = (uint32_t) v * 0x01010101u;
        while (n >= 4)
        {
            *(uint32_t *) d = w;
            d += 4;
            n -= 4;
        }
    }
    while (n--)
        *d++ = v;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *) dst;
    const uint8_t *s = (const uint8_t *) src;
    if (d == s || n == 0)
        return dst;
    if (d < s)
        return memcpy(dst, src, n);
    d += n;
    s += n;
    while (n--)
        *--d = *--s;
    return dst;
}

/* Forward heap allocations (standard and newlib reentrant) to ConsoleOS kernel heap. */
void *malloc(size_t size)
{
    return (s_pHost && s_pHost->malloc_fn) ? s_pHost->malloc_fn(size) : 0;
}

void *calloc(size_t nmemb, size_t size)
{
    return (s_pHost && s_pHost->calloc_fn) ? s_pHost->calloc_fn(nmemb, size) : 0;
}

void *realloc(void *ptr, size_t size)
{
    return (s_pHost && s_pHost->realloc_fn) ? s_pHost->realloc_fn(ptr, size) : 0;
}

void free(void *ptr)
{
    if (s_pHost && s_pHost->free_fn)
        s_pHost->free_fn(ptr);
}

void *memalign(size_t alignment, size_t size)
{
    return (s_pHost && s_pHost->memalign_fn) ? s_pHost->memalign_fn(alignment, size) : 0;
}

int posix_memalign(void **memptr, size_t alignment, size_t size)
{
    if (!memptr || alignment == 0 || (alignment & (alignment - 1u)) != 0)
        return 22; /* EINVAL */
    if (alignment <= 64u)
    {
        void *p = memalign(alignment, size);
        if (!p)
            return 12; /* ENOMEM */
        *memptr = p;
        return 0;
    }
    /* Larger alignments: over-allocate safely via malloc. */
    void *p = malloc(size + alignment);
    if (!p)
        return 12;
    uintptr_t a = ((uintptr_t) p + alignment - 1u) & ~(alignment - 1u);
    *memptr = (void *) a;
    return 0;
}

void *_malloc_r(void *reent, size_t size)
{
    (void) reent;
    return malloc(size);
}

void *_calloc_r(void *reent, size_t nmemb, size_t size)
{
    (void) reent;
    return calloc(nmemb, size);
}

void *_realloc_r(void *reent, void *ptr, size_t size)
{
    (void) reent;
    return realloc(ptr, size);
}

void _free_r(void *reent, void *ptr)
{
    (void) reent;
    free(ptr);
}

void *_memalign_r(void *reent, size_t alignment, size_t size)
{
    (void) reent;
    return memalign(alignment, size);
}

/* Newlib / libstdc++ syscall stubs for freestanding ET_DYN C++ cores. */
void *__dso_handle = 0;

int __cxa_atexit(void (*func)(void *), void *arg, void *dso_handle)
{
    (void) func;
    (void) arg;
    (void) dso_handle;
    return 0;
}

void __cxa_pure_virtual(void)
{
    for (;;) {}
}

void abort(void)
{
    if (s_pHost && s_pHost->log_fn)
        s_pHost->log_fn(RETRO_LOG_ERROR, "core abort()");
    for (;;) {}
}

void _exit(int status)
{
    (void) status;
    abort();
}

void exit(int status)
{
    (void) status;
    abort();
}

void *_sbrk(ptrdiff_t incr)
{
    (void) incr;
    return (void *) -1;
}

int _close(int fd) { (void) fd; return -1; }
int _fstat(int fd, void *st) { (void) fd; (void) st; return -1; }
int _isatty(int fd) { (void) fd; return 0; }
long _lseek(int fd, long ptr, int dir) { (void) fd; (void) ptr; (void) dir; return -1; }
int _read(int fd, void *ptr, int len) { (void) fd; (void) ptr; (void) len; return -1; }
int _write(int fd, const void *ptr, int len) { (void) fd; (void) ptr; (void) len; return len; }
int _kill(int pid, int sig) { (void) pid; (void) sig; return -1; }
int _getpid(void) { return 1; }
int _open(const char *name, int flags, int mode) { (void) name; (void) flags; (void) mode; return -1; }
int _unlink(const char *name) { (void) name; return -1; }
int _stat(const char *name, void *st) { (void) name; (void) st; return -1; }
int _gettimeofday(void *tv, void *tz)
{
    (void) tz;
    if (tv != 0 && s_pHost != 0 && s_pHost->get_time_usec_fn != 0)
    {
        struct { long tv_sec; long tv_usec; } *t = tv;
        int64_t us = s_pHost->get_time_usec_fn();
        if (us < 0)
            us = 0;
        t->tv_sec = (long) (us / 1000000LL);
        t->tv_usec = (long) (us % 1000000LL);
        return 0;
    }
    return -1;
}
int _link(const char *oldn, const char *newn) { (void) oldn; (void) newn; return -1; }
int _times(void *buf) { (void) buf; return -1; }

/* Minimal helpers routed through ConsoleOS host API. */
void consoleos_flush_icache(void *start, void *end)
{
    if (s_pHost && s_pHost->flush_icache_fn)
        s_pHost->flush_icache_fn(start, end);
}

void consoleos_parallel_run(void (*task)(unsigned worker_id))
{
    if (!task)
        return;
    if (s_pHost && s_pHost->nStructSize >= sizeof(TCoreHostAPI) && s_pHost->parallel_run_fn)
    {
        s_pHost->parallel_run_fn(task);
        return;
    }
    task(0);
}

void *consoleos_exec_alloc(uintptr_t size)
{
    return (s_pHost && s_pHost->exec_alloc_fn) ? s_pHost->exec_alloc_fn(size) : 0;
}

void consoleos_exec_reset(void)
{
    if (s_pHost && s_pHost->exec_reset_fn)
        s_pHost->exec_reset_fn();
}

const TCoreHostAPI *consoleos_get_host(void)
{
    return s_pHost;
}

void consoleos_debug_log(const char *msg)
{
    if (s_pHost && s_pHost->log_fn && msg)
        s_pHost->log_fn(RETRO_LOG_INFO, "%s", msg);
}
