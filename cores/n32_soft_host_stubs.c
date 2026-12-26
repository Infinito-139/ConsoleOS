#include <stdint.h>
#include <stddef.h>

/* Host (Linux x86_64) stub for ConsoleOS bare-metal 3-worker dispatch */
void consoleos_parallel_run(void (*task)(unsigned worker_id))
{
    if (!task) return;
    task(0);
    task(1);
    task(2);
}

/* Minimal savestate stubs (used by parallel-n64/mupen64plus-core/src/main/savestates.c) */
void n64video_state_save(void *out) { (void)out; }
void n64video_state_load(const void *in) { (void)in; }
void n64video_combined_save(uint32_t *out) { (void)out; }
void n64video_combined_load(const uint32_t *in) { (void)in; }
void n64video_hidden_save(uint8_t *packed, void *images) { (void)packed; (void)images; }
void n64video_hidden_load(const uint8_t *packed, const void *images) { (void)packed; (void)images; }
void n64video_noise_save(void *out) { (void)out; }
void n64video_noise_load(const void *in) { (void)in; }

/* Avoid GLIBC_2.43 libm dependency for sqrtf so the .so loads inside Flatpak RetroArch */
#if defined(__x86_64__)
float sqrtf(float x)
{
    float r;
    __asm__("sqrtss %1, %0" : "=x"(r) : "x"(x));
    return r;
}
#endif
