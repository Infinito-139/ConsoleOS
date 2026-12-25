#ifndef _arcadeos_mame2003plus_core_h
#define _arcadeos_mame2003plus_core_h

#include "libretro.h"

#ifdef ARCADEOS_HAS_MAME2003PLUS
const retro_core_api *GetMame2003PlusCoreAPI(void);
void ResetMame2003PlusJitPool(void);
#endif

#endif
