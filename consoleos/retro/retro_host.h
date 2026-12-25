#ifndef _arcadeos_retro_host_h
#define _arcadeos_retro_host_h

#include <circle/2dgraphics.h>
#include <circle/logger.h>
#include <circle/timer.h>
#include <circle/usertimer.h>
#include <circle/types.h>
#include <circle/usb/usbhcidevice.h>

#include "../audio/audiomanager.h"
#include "../configmanager.h"
#include "../input/inputmanager.h"
#include "../video/ui_draw.h"
#include "../video/video_blit.h"
#include "../video/video_worker.h"
#include "libretro.h"

#define RETRO_MAX_PORTS 2

struct TRetroSessionStats
{
    unsigned nFramesRun;
    unsigned nAudioFrames;
    unsigned nFps;
    unsigned nCoreUs;
    unsigned nBlitUs;
    unsigned nVsyncUs;
    unsigned nCoreWidth;
    unsigned nCoreHeight;
    char CoreName[48];
};

// Callback invoked once per frame so CKernel can pump USB hotplug / LEDs.
typedef void (*TRetroTickCallback)(void *pContext);

class CRetroHost
{
public:
    CRetroHost(
        C2DGraphics *pGraphics,
        CAudioManager *pAudio,
        CInputManager *pInput,
        CTimer *pTimer,
        CLogger *pLogger);
    ~CRetroHost(void);

    boolean RunCore(
        const retro_core_api *pCore,
        const char *pGamePath,
        TRetroTickCallback pTickCallback,
        void *pTickContext,
        TRetroSessionStats *pOutStats);

    const char *GetLastError(void) const;

    void RequestExit(void);

    void SetGraphics(C2DGraphics *pGraphics);

    void SetSwapRB(boolean bSwapRB);
    boolean GetSwapRB(void) const;

    void SetVideoFilter(TVideoFilter Filter);
    TVideoFilter GetVideoFilter(void) const;
    const char *GetVideoFilterName(void) const;

    void SetPadMap(unsigned nPort, const unsigned pMap[ARCADE_PAD_MAP_COUNT]);
    const unsigned *GetPadMap(unsigned nPort) const;
    void ResetPadMaps(void);

    void SetFrameTimer(CUserTimer *pFrameTimer);
    void SetPadStyle(TPadGlyphStyle Style);

#ifdef ARM_ALLOW_MULTI_CORE
    void SetVideoWorker(CVideoWorker *pWorker);
#endif

    // Pushes live raw events from CInputManager into the P1/P2 joypad state matrix.
    void SetPortIsKnownGamePad(unsigned nPort, boolean bIsKnown);
    void HandleInputEvent(const TInputEvent *pEvent);

private:
    static int EnvCallback(unsigned cmd, void *data);
    static void VideoCallback(const void *data, unsigned width, unsigned height, size_t pitch);
    static void AudioSampleCallback(int16_t left, int16_t right);
    static size_t AudioBatchCallback(const int16_t *data, size_t frames);
    static void InputPollCallback(void);
    static int16_t InputStateCallback(unsigned port, unsigned device, unsigned index, unsigned id);
    static void LogCallback(enum retro_log_level level, const char *fmt, ...);

    void ConvertAndBlitFrame(
        const void *pData,
        unsigned nWidth,
        unsigned nHeight,
        size_t nPitchBytes);
    void DrawExitBarDirect(u8 *pPageBase, unsigned nPitchBytes, unsigned nDstW);
    void ClearInputState(void);
    boolean IsStartPressed(void) const;
    boolean IsSelectPressed(void) const;
    unsigned UpdateHoldMenus(unsigned nNowTicks);
    unsigned RunOverlayMenu(unsigned nMenuType, TRetroTickCallback pTickCallback, void *pTickContext);
    int SelectStartDisc(const char *pGamePath, TRetroTickCallback pTickCallback, void *pTickContext);
    void DrawOverlayCard(
        u8 *pPageBase,
        unsigned nPitchBytes,
        unsigned nDstW,
        unsigned nDstH,
        const char *pTitle,
        const char * const *ppItems,
        unsigned nCount,
        unsigned nSelected,
        const char *pStatusLine = 0,
        boolean bStatusHighlight = FALSE,
        boolean bUseLarge = FALSE,
        unsigned nOverrideCardW = 0u,
        unsigned nOverrideCardX = 0u,
        unsigned nOverrideCardY = 0u);
    void SleepUntilUs(unsigned nTargetTicks);
    boolean UpdateExitHold(unsigned nNowTicks);

private:
    C2DGraphics *m_pGraphics;
    CAudioManager *m_pAudio;
    CInputManager *m_pInput;
    CTimer *m_pTimer;
    CUserTimer *m_pFrameTimer;
    CLogger *m_pLogger;

    enum retro_pixel_format m_PixelFormat;
    struct retro_system_av_info m_AVInfo;

    volatile boolean m_bExitRequested;
    boolean m_bEscapePressed;
    boolean m_bStartHoldActive;
    unsigned m_nStartHoldStartTicks;
    unsigned m_nStartHoldMs;
    boolean m_bSelectHoldActive;
    unsigned m_nSelectHoldStartTicks;
    boolean m_bWaitStartRelease;
    boolean m_bWaitSelectRelease;
    boolean m_bRawConfirmDown;
    boolean m_bRawBackDown;
    boolean m_bKeyConfirmDown;
    unsigned m_nInjectKey;
    unsigned m_nInjectFramesLeft;
    unsigned m_nLastRawButton;
    boolean m_bFrameSubmitted;
    unsigned m_nFBPage;
    unsigned m_nVPageCount;
    boolean m_bSwapRB;
    TVideoFilter m_VideoFilter;
    boolean m_bFight6;
    TPadGlyphStyle m_PadStyle;
    unsigned m_PadMap[RETRO_MAX_PORTS][ARCADE_PAD_MAP_COUNT];
    boolean m_bExitBarWasDrawn;
    boolean m_bNeedClearBothPages;
#ifdef ARM_ALLOW_MULTI_CORE
    CVideoWorker *m_pVideoWorker;
#endif
    unsigned m_nLastWidth;
    unsigned m_nLastHeight;
    unsigned m_nLastBlitUs;
    unsigned m_nAvgCoreUs;
    unsigned m_nAvgBlitUs;
    unsigned m_nPeakCoreUs;
    unsigned m_nPeakBlitUs;
    unsigned m_nCurrentFps;
    unsigned m_nAudioFramesTotal;

    // 16-bit bitmask indexed by RETRO_DEVICE_ID_JOYPAD_* for P1 and P2.
    boolean m_bPortKnownGamePad[RETRO_MAX_PORTS];
    u16 m_PadState[RETRO_MAX_PORTS];
    u16 m_KeyPadState;
    u16 m_AxisPadState[RETRO_MAX_PORTS];
    int m_AxisDirX[RETRO_MAX_PORTS];
    int m_AxisDirY[RETRO_MAX_PORTS];
    char m_LastError[96];

    static CRetroHost *s_pInstance;
};

#endif
