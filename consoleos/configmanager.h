#ifndef _arcadeos_configmanager_h
#define _arcadeos_configmanager_h

#include <circle/types.h>

#include "audio/audiomanager.h"
#include "video/video_blit.h"

#define ARCADE_PAD_MAP_COUNT 10u

enum TPadMapIndex
{
    PadMapB = 0,
    PadMapA,
    PadMapY,
    PadMapX,
    PadMapL1,
    PadMapR1,
    PadMapL2,
    PadMapR2,
    PadMapSelect,
    PadMapStart
};

struct TArcadeConfig
{
    TAudioOutput AudioOutput;
    boolean bAudioMuted;
    boolean bSwapRB;
    TVideoFilter VideoFilter;
    unsigned PadMap[2][ARCADE_PAD_MAP_COUNT];
};

class CConfigManager
{
public:
    static void SetDefaultPadMap(unsigned pMap[ARCADE_PAD_MAP_COUNT]);
    static void SetDefaults(TArcadeConfig *pConfig);
    static boolean Load(TArcadeConfig *pConfig, const char *pPath = "SD:/consoleos.cfg");
    static boolean Save(const TArcadeConfig *pConfig, const char *pPath = "SD:/consoleos.cfg");
};

#endif
