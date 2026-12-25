#ifndef _arcadeos_test_core_h
#define _arcadeos_test_core_h

#include "libretro.h"

// Built-in interactive 60 Hz libretro core used to verify the complete
// video (RGB565), audio (48 kHz S16LE), and P1/P2 input pipeline before
// linking libmame2003_plus_libretro.a.
const retro_core_api *GetRetroTestCoreAPI(void);

#endif
