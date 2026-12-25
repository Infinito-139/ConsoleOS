#include <stddef.h>
#include <stdint.h>

/* Minimal HD Pack stubs (HD texture packs are disabled on bare-metal ConsoleOS). */
int  S9xHdPackActive(void) { return 0; }
int  S9xHdPackScale(void) { return 1; }
void S9xHdPackInit(const char *rom_path) { (void) rom_path; }
void S9xHdPackDeinit(void) {}
void S9xHdPackFrameBegin(void) {}
void S9xHdPackWrapRenderers(void) {}
void S9xHdPackComposite(uint16_t *screen, unsigned pitch, unsigned width, unsigned height)
{
    (void) screen;
    (void) pitch;
    (void) width;
    (void) height;
}
