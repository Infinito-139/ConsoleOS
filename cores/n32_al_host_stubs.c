/* Host (Linux x86_64) compatibility stub for Flatpak RetroArch (avoids GLIBC_2.43 libm sqrtf) */
#if defined(__x86_64__)
float sqrtf(float x)
{
    float r;
    __asm__("sqrtss %1, %0" : "=x"(r) : "x"(x));
    return r;
}
#endif
