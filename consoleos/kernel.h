#ifndef _kernel_h
#define _kernel_h

#include <circle/actled.h>
#include <circle/cputhrottle.h>
#include <circle/koptions.h>
#include <circle/devicenameservice.h>
#include <circle/2dgraphics.h>
#include <circle/bcmframebuffer.h>
#include <circle/serial.h>
#include <circle/exceptionhandler.h>
#include <circle/interrupt.h>
#include <circle/timer.h>
#include <circle/usertimer.h>
#include <circle/logger.h>
#include <circle/nulldevice.h>
#include <circle/usb/usbhcidevice.h>
#include <circle/usb/usbkeyboard.h>
#include <circle/usb/usbgamepad.h>
#include <circle/types.h>
#include <SDCard/emmc.h>
#ifdef CONSOLEOS_USE_STDLIB
#include <wrap_fatfs.h>
#else
#include <fatfs/ff.h>
#endif

#include "audio/audiomanager.h"
#include "input/inputmanager.h"
#include "menu/menumanager.h"
#include "retro/core_loader.h"
#include "retro/retro_host.h"
#include "retro/system_registry.h"
#include "video/video_worker.h"
#include "zipreader.h"

#define MAX_GAMEPADS 2

enum TShutdownMode
{
    ShutdownNone,
    ShutdownHalt,
    ShutdownReboot
};

class CKernel
{
public:
    CKernel(void);
    ~CKernel(void);

    boolean Initialize(void);
    TShutdownMode Run(void);

private:
    static void KeyboardRawHandler(
        unsigned char ucModifiers,
        const unsigned char RawKeys[6],
        void *pArg);

    static void ShutdownHandler(void);

    static void KeyboardRemovedHandler(
        CDevice *pDevice,
        void *pContext);

    static void GamePadStatusHandler(
        unsigned nDeviceIndex,
        const TGamePadState *pState);

    static void GamePadRemovedHandler(
        CDevice *pDevice,
        void *pContext);

    struct TDiagnosticLine
    {
        TLogSeverity Severity;
        char Source[LOG_MAX_SOURCE];
        char Message[LOG_MAX_MESSAGE];
    };

    static boolean VerifyZipArchiveCallback(
        void *pContext,
        unsigned nFileIndex,
        TZipVerifyResult *pResult);

    static void LaunchTestCoreCallback(void *pContext);
    static void LaunchGameCallback(void *pContext, unsigned nFileIndex);
    static void SettingsChangedCallback(void *pContext);
    static void ScanGamesCallback(void *pContext);
    static void RestartSystemCallback(void *pContext);
    static void ShutdownSystemCallback(void *pContext);
    static void CoreLoadProgressCallback(void *pContext, const char *pStage, const char *pDetail);
    static void RetroTickCallback(void *pContext);
    static void FrameTimerHandler(CUserTimer *pUserTimer, void *pParam);

    void UpdateThermalPolicy(void);
    void LoadConfig(void);
    void SaveConfig(void);

    void PollUSBDevices(void);
    void ProcessInputEvents(void);
    void LaunchTestCore(void);
    void LaunchGame(unsigned nFileIndex);
    boolean IsGamePadRegistered(CUSBGamePadDevice *pGamePad) const;
    boolean VerifyZipArchive(unsigned nFileIndex, TZipVerifyResult *pResult);
    boolean UpdateDiagnostics(void);
    void RenderDiagnosticsPanel(void);
    void RenderFullFrame(void);
    void RenderBootScreen(const char *pStatus, const char *pDetail);
    void ListRootDirectory(void);
    boolean LoadGameListCache(void);
    boolean SaveGameListCache(void);
    void ScanAndCacheGames(boolean bShowDoneInMenu);
    void ScanDirectory(
        const char *pPath,
        unsigned nDepth,
        unsigned *pTotal,
        unsigned *pDirectories,
        unsigned *pZipFiles);

private:
    // Nao alterar a ordem dos membros do Circle.
    CActLED m_ActLED;
    CKernelOptions m_Options;
    CDeviceNameService m_DeviceNameService;
    CBcmFrameBuffer *m_pFrameBuffer;
    C2DGraphics *m_pGraphics;
    CSerialDevice m_Serial;
    CExceptionHandler m_ExceptionHandler;
    CInterruptSystem m_Interrupt;
    CTimer m_Timer;
    CUserTimer m_FrameTimer;
    CLogger m_Logger;
    CCPUThrottle m_CPUThrottle;
#ifdef ARM_ALLOW_MULTI_CORE
    CVideoWorker m_VideoWorker;
#endif
    CNullDevice m_NullDevice;
    CUSBHCIDevice m_USBHCI;
    CEMMCDevice m_EMMC;
    FATFS m_FileSystem;

    CAudioManager m_Audio;

    CUSBKeyboardDevice * volatile m_pKeyboard;
    CUSBGamePadDevice * volatile m_pGamePad[MAX_GAMEPADS];

    CInputManager m_InputManager;
    CInputActionMapper m_ActionMapper;
    CCoreLoader m_CoreLoader;
    CRetroHost m_RetroHost;
    CMenuManager m_Menu;

    TDiagnosticLine m_DiagnosticLines[5];
    unsigned m_nDiagnosticCount;
    unsigned m_nLastDroppedEvents;
    unsigned m_nLastThermalTicks;
    boolean m_bThermalThrottled;
    boolean m_bZipInspected;
    boolean m_bSDMounted;
    unsigned m_nValidZipFiles;
    unsigned m_nInvalidZipFiles;
    unsigned m_nZipEntries;
    boolean m_bScreenDirty;

    volatile TShutdownMode m_ShutdownMode;

    static CKernel *s_pThis;
};

#endif
