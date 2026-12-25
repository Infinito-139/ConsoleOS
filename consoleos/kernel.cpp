#include "kernel.h"
#include "configmanager.h"
#include "metadata/gamedb.h"
#include "retro/mame2003plus_core.h"
#include "retro/test_core.h"
#include "video/ui_draw.h"
#include "video/ui_palette.h"
#include "zipreader.h"

#include <circle/bcmpropertytags.h>
#include <circle/string.h>
#include <circle/util.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>

static const char FromKernel[] = "ConsoleOS";

static const unsigned SCAN_MAX_ENTRIES = 2048;
static const unsigned SCAN_MAX_DEPTH = 3;
static const unsigned SCAN_PATH_SIZE = 512;
static const char GAMELIST_CACHE_PATH[] = "SD:/gamelist.cache";
static char s_ScanStatusMsg[64];

class CPanicScreenDevice : public CDevice
{
public:
    CPanicScreenDevice(void) : m_pGraphics(0), m_pFB(0), m_nRow(0) {}
    void SetTarget(C2DGraphics *pGraphics, CBcmFrameBuffer *pFB)
    {
        m_pGraphics = pGraphics;
        m_pFB = pFB;
    }
    int Write(const void *pBuffer, size_t nCount) override
    {
        if (m_pFB == 0 || pBuffer == 0 || nCount == 0)
            return (int) nCount;

        // Only hijack the screen on fatal kernel panics / assertions / exceptions.
        const char *pText = (const char *) pBuffer;
        boolean bFatal = (m_nRow > 0
                       || strstr(pText, "assert") != 0
                       || strstr(pText, "ABORT") != 0
                       || strstr(pText, "Abort") != 0
                       || strstr(pText, "abort") != 0
                       || strstr(pText, "EXCEPTION") != 0
                       || strstr(pText, "Exception") != 0
                       || strstr(pText, "panic") != 0
                       || strstr(pText, "PANIC") != 0
                       || strstr(pText, "UNDEFINED") != 0
                       || strstr(pText, "Undefined") != 0
                       || strstr(pText, "Stack") != 0
                       || strstr(pText, "stack") != 0);
        if (!bFatal)
            return (int) nCount;

        u8 *pBase = (u8 *) (uintptr) m_pFB->GetBuffer();
        unsigned nW = m_pFB->GetWidth();
        unsigned nH = m_pFB->GetHeight();
        unsigned nPitch = m_pFB->GetPitch();
        if (pBase == 0 || nW < 320 || nH < 240 || nPitch == 0)
            return (int) nCount;

        unsigned nPages = m_pFB->GetVirtHeight() / nH;
        if (nPages == 0) nPages = 1;
        if (nPages > 3) nPages = 3;

        // Draw directly into ALL virtual pages (zero mailbox, zero VSync, IRQ-safe).
        if (m_nRow == 0)
        {
            for (unsigned p = 0; p < nPages; p++)
            {
                u8 *pPage = pBase + p * nH * nPitch;
                for (unsigned y = 0; y < nH; y++)
                {
                    u16 *pRow = (u16 *) (pPage + y * nPitch);
                    for (unsigned x = 0; x < nW; x++)
                        pRow[x] = 0x6000u; // Dark red
                }
                UIRawTextAA(pPage, nPitch, nW, nH, 16, 12, 0xFFE0u, "CONSOLEOS PANIC / EXCEPTION", UIFontSmall);
            }
            m_nRow = 1;
        }

        char Line[110];
        unsigned nPos = 0;
        auto FlushLine = [&](void)
        {
            Line[nPos] = '\0';
            if (nPos > 0 && m_nRow < 28)
            {
                unsigned nY = 16u + m_nRow * 22u;
                if (nY + 20u < nH)
                {
                    for (unsigned p = 0; p < nPages; p++)
                    {
                        u8 *pPage = pBase + p * nH * nPitch;
                        UIRawTextAA(pPage, nPitch, nW, nH, 16, (int) nY, 0xFFFFu, Line, UIFontSmall);
                    }
                }
                m_nRow++;
            }
            nPos = 0;
        };

        for (size_t i = 0; i < nCount; i++)
        {
            char c = pText[i];
            if (c == '\r')
                continue;
            if (c == '\n' || nPos >= sizeof(Line) - 1)
            {
                FlushLine();
                if (c == '\n')
                    continue;
            }
            Line[nPos++] = c;
        }
        if (nPos > 0)
            FlushLine();

        return (int) nCount;
    }

private:
    C2DGraphics *m_pGraphics;
    CBcmFrameBuffer *m_pFB;
    unsigned m_nRow;
};

static CPanicScreenDevice s_PanicScreen;

CKernel *CKernel::s_pThis = 0;

static TZipInventory s_ZipInventory;
static char s_ScanDirPaths[SCAN_MAX_DEPTH + 1][SCAN_PATH_SIZE];
static char s_ScanZipPath[SCAN_PATH_SIZE];
static FILINFO s_ScanFileInfo;

static void AppendStr(char *pDest, unsigned nDestSize, const char *pText)
{
    if (pDest == 0 || nDestSize == 0 || pText == 0)
        return;

    unsigned nLen = strlen(pDest);
    for (unsigned i = 0; pText[i] != '\0' && nLen + 1 < nDestSize; i++)
        pDest[nLen++] = pText[i];
    pDest[nLen] = '\0';
}

static void AppendUint(char *pDest, unsigned nDestSize, unsigned nValue)
{
    char Digits[16];
    unsigned nDigits = 0;
    do
    {
        Digits[nDigits++] = '0' + (char) (nValue % 10u);
        nValue /= 10u;
    }
    while (nValue != 0 && nDigits < sizeof(Digits));

    char Text[17];
    unsigned nOut = 0;
    while (nDigits > 0)
        Text[nOut++] = Digits[--nDigits];
    Text[nOut] = '\0';
    AppendStr(pDest, nDestSize, Text);
}

static boolean JoinPath(
    char *pDest,
    unsigned nDestSize,
    const char *pDir,
    const char *pName)
{
    if (pDest == 0 || nDestSize == 0 || pDir == 0 || pName == 0)
        return FALSE;

    unsigned nLength = 0;

    while (pDir[nLength] != '\0')
    {
        if (nLength >= nDestSize - 1)
        {
            pDest[0] = '\0';
            return FALSE;
        }

        pDest[nLength] = pDir[nLength];
        nLength++;
    }

    if (nLength > 0 && pDest[nLength - 1] != '/')
    {
        if (nLength >= nDestSize - 1)
        {
            pDest[0] = '\0';
            return FALSE;
        }

        pDest[nLength++] = '/';
    }

    for (unsigned i = 0; pName[i] != '\0'; i++)
    {
        if (nLength >= nDestSize - 1)
        {
            pDest[0] = '\0';
            return FALSE;
        }

        pDest[nLength++] = pName[i];
    }

    pDest[nLength] = '\0';
    return TRUE;
}

#ifdef ARCADEOS_SELFTEST
struct TZipTestContext
{
    unsigned nBytes;
};

static boolean CountZipData(
    void *pContext,
    const BYTE *pData,
    unsigned nSize)
{
    if (pContext == 0 || (nSize > 0 && pData == 0))
        return FALSE;

    TZipTestContext *pTest = (TZipTestContext *) pContext;

    if (nSize > 0xFFFFFFFFu - pTest->nBytes)
        return FALSE;

    pTest->nBytes += nSize;
    return TRUE;
}

static void RunStoredZipExtractionTest(CLogger *pLogger)
{
    if (pLogger == 0)
        return;

    unsigned FileIndex = ZIP_INVENTORY_MAX_FILES;

    for (unsigned i = 0; i < s_ZipInventory.nFileCount; i++)
    {
        if (strcmp(
                s_ZipInventory.Files[i].Path,
                "SD:/roms/stored-test.zip") == 0)
        {
            FileIndex = i;
            break;
        }
    }

    if (FileIndex >= s_ZipInventory.nFileCount)
    {
        pLogger->Write(FromKernel, LogWarning, "ZIP STORED TEST: archive not found");
        return;
    }

    unsigned EntryIndex = ZIP_INVENTORY_MAX_ENTRIES;

    for (unsigned i = 0; i < s_ZipInventory.nEntryCount; i++)
    {
        const TZipEntryRecord *pEntry = &s_ZipInventory.Entries[i];
        if (pEntry->nFileIndex == FileIndex
            && strcmp(pEntry->Name, "stored-test.txt") == 0)
        {
            EntryIndex = i;
            break;
        }
    }

    if (EntryIndex >= s_ZipInventory.nEntryCount)
    {
        pLogger->Write(FromKernel, LogWarning, "ZIP STORED TEST: entry not found");
        return;
    }

    const TZipEntryRecord *pEntry = &s_ZipInventory.Entries[EntryIndex];
    if (pEntry->UncompressedSize != 72 || pEntry->CRC32 != 0xEE6439F7)
    {
        pLogger->Write(FromKernel, LogWarning, "ZIP STORED TEST: unexpected metadata");
        return;
    }

    CZipReader ZipReader(pLogger);
    TZipTestContext Context;
    Context.nBytes = 0;

    boolean bExtracted = ZipReader.ExtractStored(
        &s_ZipInventory,
        EntryIndex,
        CountZipData,
        &Context);

    if (bExtracted && Context.nBytes == 72)
    {
        pLogger->Write(
            FromKernel,
            LogNotice,
            "ZIP STORED TEST: PASS bytes=%u",
            Context.nBytes);
    }
    else
    {
        pLogger->Write(
            FromKernel,
            LogError,
            "ZIP STORED TEST: FAIL bytes=%u",
            Context.nBytes);
    }
}
#endif // ARCADEOS_SELFTEST

CKernel::CKernel(void)
:
    m_pFrameBuffer(0),
    m_pGraphics(0),
    m_Timer(&m_Interrupt),
    m_FrameTimer(&m_Interrupt, FrameTimerHandler, this),
    m_Logger(m_Options.GetLogLevel(), &m_Timer),
    m_CPUThrottle(CPUSpeedMaximum),
#ifdef ARM_ALLOW_MULTI_CORE
    m_VideoWorker(CMemorySystem::Get(), &m_Timer),
#endif
    m_USBHCI(&m_Interrupt, &m_Timer, TRUE),
    m_EMMC(&m_Interrupt, &m_Timer, &m_ActLED),
    m_Audio(&m_Interrupt, &m_Timer, &m_Logger),
    m_pKeyboard(0),
    m_CoreLoader(&m_Logger),
    m_RetroHost(0, &m_Audio, &m_InputManager, &m_Timer, &m_Logger),
    m_nDiagnosticCount(0),
    m_nLastDroppedEvents(0),
    m_nLastThermalTicks(0),
    m_bThermalThrottled(FALSE),
    m_bZipInspected(FALSE),
    m_bSDMounted(FALSE),
    m_nValidZipFiles(0),
    m_nInvalidZipFiles(0),
    m_nZipEntries(0),
    m_bScreenDirty(TRUE),
    m_ShutdownMode(ShutdownNone)
{
    s_pThis = this;

    s_ZipInventory.nFileCount = 0;
    s_ZipInventory.nEntryCount = 0;
    s_ZipInventory.bTruncated = FALSE;

    for (unsigned i = 0; i < MAX_GAMEPADS; i++)
    {
        m_pGamePad[i] = 0;
    }

    m_ActLED.Blink(5);
}

CKernel::~CKernel(void)
{
    s_pThis = 0;
}

boolean CKernel::Initialize(void)
{
    boolean bOK = TRUE;

    if (bOK)
    {
        unsigned nW = m_Options.GetWidth();
        unsigned nH = m_Options.GetHeight();
        if (nW == 0 || nH == 0)
        {
            CBcmPropertyTags Tags;
            TPropertyTagDisplayDimensions Dims;
            if (Tags.GetTag(PROPTAG_GET_DISPLAY_DIMENSIONS, &Dims, sizeof(Dims))
                && Dims.nWidth >= 640 && Dims.nWidth <= 4096
                && Dims.nHeight >= 480 && Dims.nHeight <= 2160)
            {
                nW = Dims.nWidth;
                nH = Dims.nHeight;
            }
            else
            {
                nW = 640;
                nH = 480;
            }
        }

        // Allocate 3 vertical hardware pages for genuine VSync triple buffering.
        m_pFrameBuffer = new CBcmFrameBuffer(nW, nH, 16, nW, 3u * nH, 0, TRUE);
        bOK = (m_pFrameBuffer != 0) && m_pFrameBuffer->Initialize();

        if (bOK)
        {
            unsigned nPageBytes = m_pFrameBuffer->GetPitch() * m_pFrameBuffer->GetHeight();
            if (nPageBytes == 0u
                || m_pFrameBuffer->GetVirtHeight() < m_pFrameBuffer->GetHeight() * 3u
                || m_pFrameBuffer->GetSize() < nPageBytes * 3u)
            {
                // Fallback to double buffering if VideoCore clamped the 3-page request.
                delete m_pFrameBuffer;
                m_pFrameBuffer = new CBcmFrameBuffer(nW, nH, 16, nW, 2u * nH, 0, TRUE);
                bOK = (m_pFrameBuffer != 0) && m_pFrameBuffer->Initialize();
            }
        }

        if (bOK)
        {
            m_pGraphics = new C2DGraphics(m_pFrameBuffer);
            bOK = (m_pGraphics != 0) && m_pGraphics->Initialize();
        }

        if (bOK)
            m_RetroHost.SetGraphics(m_pGraphics);
    }

    if (bOK)
    {
        // Force explicit RGB pixel order on VideoCore IV (0=BGR, 1=RGB).
        CBcmPropertyTags Tags;
        TPropertyTagSimple PixelOrder;
        PixelOrder.nValue = 1;
        Tags.GetTag(0x00048006u /* PROPTAG_SET_PIXEL_ORDER */, &PixelOrder, sizeof(PixelOrder));
    }

    if (bOK)
    {
        s_PanicScreen.SetTarget(m_pGraphics, m_pFrameBuffer);
        bOK = m_Logger.Initialize(&s_PanicScreen);
    }

    if (bOK)
        bOK = m_Interrupt.Initialize();

    if (bOK)
        bOK = m_Timer.Initialize();

    if (bOK)
    {
        if (m_FrameTimer.Initialize())
            m_RetroHost.SetFrameTimer(&m_FrameTimer);
    }

#ifdef ARM_ALLOW_MULTI_CORE
    if (bOK)
    {
        if (m_VideoWorker.Start())
        {
            m_RetroHost.SetVideoWorker(&m_VideoWorker);
            m_Logger.Write(FromKernel, LogNotice, "VideoWorker active on Core 1");
        }
        else
        {
            m_Logger.Write(FromKernel, LogWarning, "VideoWorker failed; using single-core blit");
        }
    }
#endif

    if (bOK)
        bOK = m_USBHCI.Initialize();

    if (bOK)
    {
        // Audio falha graciosamente caso o monitor nao aceite HDMI audio;
        // usuario pode alternar para PWM (P2) em CONFIGURACOES.
        m_Audio.Initialize(AudioOutputHDMI);
    }

    return bOK;
}

void CKernel::RenderBootScreen(const char *pStatus, const char *pDetail)
{
    if (m_pGraphics == 0)
        return;

    unsigned nW = m_pGraphics->GetWidth();
    unsigned nH = m_pGraphics->GetHeight();
    unsigned nTitleScale = (nW >= 1100) ? 3u : 2u;
    unsigned nSubScale = (nH >= 700) ? 2u : 1u;

    UIDrawArcadeBackground(*m_pGraphics);

    unsigned nCardW = (nW > 120) ? (nW - 120) : nW;
    if (nCardW > 760) nCardW = 760;
    unsigned nCardH = (nH >= 700) ? 240u : 176u;
    unsigned nCardX = (nW - nCardW) / 2;
    unsigned nCardY = (nH - nCardH) / 2;

    UIDrawRoundShadow(*m_pGraphics, nCardX, nCardY, nCardW, nCardH, 12u);
    UIDrawRoundGradientV(*m_pGraphics, nCardX, nCardY, nCardW, nCardH, 12u, UI_COLOR_PANEL, UI_COLOR_PANEL_DARK);
    UIDrawRoundTopHighlight(*m_pGraphics, nCardX, nCardY, nCardW, nCardH, 12u);
    UIDrawRoundOutline(*m_pGraphics, nCardX, nCardY, nCardW, nCardH, 12u, UI_COLOR_BORDER);

    const TUIFont &TitleFont = (nTitleScale >= 3u) ? UIFontXL : UIFontLarge;
    const TUIFont &SubFont   = (nSubScale >= 2u) ? UIFontMedium : UIFontSmall;

    unsigned nTitleY = nCardY + ((nH >= 700) ? 38u : 24u);
    UIDrawTextAA(
        *m_pGraphics,
        (int) (nW / 2 + 2),
        (int) (nTitleY + 2),
        COLOR2D(0, 28, 66),
        "CONSOLE OS",
        TitleFont,
        C2DGraphics::AlignCenter);
    UIDrawTextAA(
        *m_pGraphics,
        (int) (nW / 2),
        (int) nTitleY,
        UI_COLOR_ACCENT,
        "CONSOLE OS",
        TitleFont,
        C2DGraphics::AlignCenter);

    unsigned nLineY = nTitleY + TitleFont.nLineHeight + ((nH >= 700) ? 22u : 14u);
    m_pGraphics->DrawRect(nCardX + 48, nLineY, nCardW - 96, 1, UI_COLOR_BORDER);

    unsigned nStatusY = nLineY + ((nH >= 700) ? 22u : 14u);
    UIDrawTextAA(
        *m_pGraphics,
        (int) (nW / 2),
        (int) nStatusY,
        UI_COLOR_AMBER,
        pStatus,
        SubFont,
        C2DGraphics::AlignCenter);

    if (pDetail != 0 && pDetail[0] != '\0')
    {
        unsigned nDetailY = nStatusY + SubFont.nLineHeight + ((nH >= 700) ? 14u : 8u);
        UIDrawTextAAFit(
            *m_pGraphics,
            (int) (nW / 2),
            (int) nDetailY,
            nCardW - 48,
            UI_COLOR_TEXT_DIM,
            pDetail,
            UIFontSmall,
            C2DGraphics::AlignCenter);
    }

    if (m_pFrameBuffer != 0)
    {
#ifdef ARM_ALLOW_MULTI_CORE
        CVideoWorker::LockMailbox();
#endif
        m_pFrameBuffer->SetVirtualOffset(0, 0);
#ifdef ARM_ALLOW_MULTI_CORE
        CVideoWorker::UnlockMailbox();
#endif
    }
    m_pGraphics->UpdateDisplay();
}

TShutdownMode CKernel::Run(void)
{
    RenderBootScreen("STARTING...", "Preparing system");

    m_Logger.Write(
        FromKernel,
        LogNotice,
        "CPU: %u MHz (max %u MHz) | %u C",
        m_CPUThrottle.GetClockRate() / 1000000u,
        m_CPUThrottle.GetMaxClockRate() / 1000000u,
        m_CPUThrottle.GetTemperature());

    m_Logger.Write(FromKernel, LogNotice, "ConsoleOS started (RGB565 triple-buffer, dynamic cores)");

    if (!m_EMMC.Initialize())
    {
        m_Logger.Write(FromKernel, LogWarning, "SD card initialization failed");
        RenderBootScreen("NO SD CARD", "Insert SD card and restart");
        m_Timer.MsDelay(1000);
    }
    else
    {
        FRESULT Result = f_mount(&m_FileSystem, "SD:", 1);

        if (Result == FR_OK)
        {
            m_bSDMounted = TRUE;
            m_Logger.Write(FromKernel, LogNotice, "FAT filesystem mounted on SD:");

            LoadConfig();

            f_mkdir("SD:/cores");
            f_mkdir("SD:/bios");
            f_mkdir("SD:/roms");
            f_mkdir("SD:/saves");
            f_mkdir("SD:/thumbnails");
            for (unsigned s = 0; s < CSystemRegistry::GetCount(); s++)
            {
                const TSystemDef *pSys = CSystemRegistry::GetByIndex(s);
                if (pSys == 0)
                    continue;

                char DirPath[96];
                DirPath[0] = '\0';
                AppendStr(DirPath, sizeof(DirPath), "SD:/roms/");
                AppendStr(DirPath, sizeof(DirPath), pSys->pId);
                f_mkdir(DirPath);

                DirPath[0] = '\0';
                AppendStr(DirPath, sizeof(DirPath), "SD:/saves/");
                AppendStr(DirPath, sizeof(DirPath), pSys->pId);
                f_mkdir(DirPath);
            }

            if (!LoadGameListCache())
            {
                ScanAndCacheGames(FALSE);
            }

#ifdef ARCADEOS_SELFTEST
            RunStoredZipExtractionTest(&m_Logger);
#endif
        }
        else
        {
            m_Logger.Write(
                FromKernel,
                LogError,
                "FAT mount failed: error %d",
                (int) Result);
            RenderBootScreen("SD CARD ERROR", "Check SD card and restart");
            m_Timer.MsDelay(1200);
        }
    }

    m_Menu.SetZipInventory(&s_ZipInventory);
    m_Menu.SetZipVerifyCallback(VerifyZipArchiveCallback, this);
    m_Menu.SetAudioManager(&m_Audio);
    m_Menu.SetRetroHost(&m_RetroHost);
    m_Menu.SetLaunchTestCoreCallback(LaunchTestCoreCallback, this);
    m_Menu.SetSettingsChangedCallback(SettingsChangedCallback, this);
    m_Menu.SetScanGamesCallback(ScanGamesCallback, this);
    m_Menu.SetRestartCallback(RestartSystemCallback, this);
    m_Menu.SetShutdownCallback(ShutdownSystemCallback, this);
    m_Menu.SetLaunchGameCallback(LaunchGameCallback, this);

    UpdateDiagnostics();
    m_bScreenDirty = TRUE;

    while (m_ShutdownMode == ShutdownNone)
    {
        PollUSBDevices();

        boolean bWasTonePlaying = m_Audio.IsTonePlaying();
        m_Audio.Update();
        if (bWasTonePlaying && !m_Audio.IsTonePlaying())
            m_bScreenDirty = TRUE;

        ProcessInputEvents();

        if (UpdateDiagnostics())
            (void) 0;

        if (m_bScreenDirty && m_ShutdownMode == ShutdownNone)
        {
            RenderFullFrame();
            m_bScreenDirty = FALSE;
        }
        else if (m_ShutdownMode == ShutdownNone)
        {
            m_Timer.MsDelay(2);
        }
    }

#ifdef ARM_ALLOW_MULTI_CORE
    m_VideoWorker.Flush();
#endif
    m_FrameTimer.Stop();
    m_Audio.Shutdown();

    if (m_bSDMounted)
    {
        f_mount(0, "SD:", 0);
        m_bSDMounted = FALSE;
    }

    if (m_ShutdownMode == ShutdownHalt)
    {
        m_ActLED.Off();
        RenderBootScreen("SAFE TO POWER OFF", "You may now unplug power");
        m_Timer.MsDelay(100);
    }

    return m_ShutdownMode;
}

void CKernel::PollUSBDevices(void)
{
    boolean bUpdated = m_USBHCI.UpdatePlugAndPlay();

    if (bUpdated && m_pKeyboard == 0)
    {
        m_pKeyboard =
            (CUSBKeyboardDevice *)
            m_DeviceNameService.GetDevice("ukbd1", FALSE);

        if (m_pKeyboard != 0)
        {
            m_pKeyboard->RegisterRemovedHandler(KeyboardRemovedHandler, this);
            m_pKeyboard->RegisterShutdownHandler(ShutdownHandler);
            // bMixedMode = TRUE mantem Ctrl+Alt+Del e UpdateLEDs() ativos.
            m_pKeyboard->RegisterKeyStatusHandlerRaw(KeyboardRawHandler, TRUE, this);
            m_Logger.Write(FromKernel, LogNotice, "USB keyboard detected");
        }
    }

    if (bUpdated)
    {
        for (unsigned i = 0; i < MAX_GAMEPADS; i++)
        {
            if (m_pGamePad[i] != 0)
                continue;

            CUSBGamePadDevice *pGamePad =
                (CUSBGamePadDevice *)
                m_DeviceNameService.GetDevice("upad", i + 1, FALSE);

            if (pGamePad == 0 || IsGamePadRegistered(pGamePad))
                continue;

            m_pGamePad[i] = pGamePad;

            const TGamePadState *pState = m_pGamePad[i]->GetInitialState();
            if (pState != 0)
                m_InputManager.GamePadConnected(i, pState);

            m_pGamePad[i]->RegisterRemovedHandler(GamePadRemovedHandler, this);
            m_pGamePad[i]->RegisterStatusHandler(GamePadStatusHandler);
            TPadGlyphStyle Style = PadStyleXbox;
            CUSBDevice *pUSBDev = m_pGamePad[i]->GetDevice();
            if (pUSBDev != 0)
            {
                const TUSBDeviceDescriptor *pDesc = pUSBDev->GetDeviceDescriptor();
                if (pDesc != 0)
                {
                    if (pDesc->idVendor == 0x054Cu)
                        Style = PadStylePlayStation;
                    else if (pDesc->idVendor == 0x057Eu)
                        Style = PadStyleNintendo;
                }
            }
            boolean bKnown = (m_pGamePad[i]->GetProperties() & GamePadPropertyIsKnown) != 0;
            m_RetroHost.SetPortIsKnownGamePad(i, bKnown);
            if (i == 0)
                m_RetroHost.SetPadStyle(Style);
            m_Menu.SetPortIsKnownGamePad(i, bKnown);
            m_Menu.SetGamepadStyle(i, Style);
            m_Menu.SetGamepadConnected(i, TRUE);
            m_bScreenDirty = TRUE;

            m_Logger.Write(FromKernel, LogNotice, "USB gamepad detected");
        }
    }

    if (m_pKeyboard != 0)
        m_pKeyboard->UpdateLEDs();

    UpdateThermalPolicy();
}

void CKernel::FrameTimerHandler(CUserTimer *pUserTimer, void *pParam)
{
    (void) pParam;
    if (pUserTimer != 0)
        pUserTimer->Start(3600u * USER_CLOCKHZ);
}

void CKernel::UpdateThermalPolicy(void)
{
    // If the user explicitly set socmaxtemp= in cmdline.txt, delegate to Circle.
    if (m_Options.GetSoCMaxTemp() != 60u)
    {
#ifdef ARM_ALLOW_MULTI_CORE
        CVideoWorker::LockMailbox();
#endif
        m_CPUThrottle.Update();
#ifdef ARM_ALLOW_MULTI_CORE
        CVideoWorker::UnlockMailbox();
#endif
        return;
    }

    // Circle defaults to 60C, which halves the RPi 3B clock (1200 -> 600 MHz)
    // prematurely in warm climates. Use 75C/72C hysteresis instead, still
    // safely below the firmware's 80C/85C hardware throttle points.
    unsigned nNow = m_Timer.GetClockTicks();
    if (nNow - m_nLastThermalTicks < 4u * CLOCKHZ)
        return;
    m_nLastThermalTicks = nNow;

#ifdef ARM_ALLOW_MULTI_CORE
    CVideoWorker::LockMailbox();
#endif
    unsigned nTemp = m_CPUThrottle.GetTemperature();
#ifdef ARM_ALLOW_MULTI_CORE
    CVideoWorker::UnlockMailbox();
#endif
    if (nTemp == 0)
        return;

    if (nTemp >= 75u && !m_bThermalThrottled)
    {
#ifdef ARM_ALLOW_MULTI_CORE
        CVideoWorker::LockMailbox();
#endif
        m_CPUThrottle.SetSpeed(CPUSpeedLow, FALSE);
#ifdef ARM_ALLOW_MULTI_CORE
        CVideoWorker::UnlockMailbox();
#endif
        m_bThermalThrottled = TRUE;
        m_Logger.Write(FromKernel, LogWarning, "Thermal limit: %uC -> lowering clock", nTemp);
    }
    else if (nTemp <= 72u && m_bThermalThrottled)
    {
#ifdef ARM_ALLOW_MULTI_CORE
        CVideoWorker::LockMailbox();
#endif
        m_CPUThrottle.SetSpeed(CPUSpeedMaximum, FALSE);
#ifdef ARM_ALLOW_MULTI_CORE
        CVideoWorker::UnlockMailbox();
#endif
        m_bThermalThrottled = FALSE;
        m_Logger.Write(FromKernel, LogNotice, "Thermal ok: %uC -> restoring max clock", nTemp);
    }
}

void CKernel::LaunchTestCoreCallback(void *pContext)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis != 0)
        pThis->LaunchTestCore();
}

void CKernel::LaunchGameCallback(void *pContext, unsigned nFileIndex)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis != 0)
        pThis->LaunchGame(nFileIndex);
}

void CKernel::SettingsChangedCallback(void *pContext)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis != 0)
        pThis->SaveConfig();
}

void CKernel::ScanGamesCallback(void *pContext)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis != 0)
        pThis->ScanAndCacheGames(TRUE);
}

void CKernel::RestartSystemCallback(void *pContext)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis != 0)
    {
        pThis->RenderBootScreen("RESTARTING...", "Please wait");
        pThis->m_ShutdownMode = ShutdownReboot;
    }
}

void CKernel::ShutdownSystemCallback(void *pContext)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis != 0)
    {
        pThis->RenderBootScreen("SHUTTING DOWN...", "Please wait");
        pThis->m_ShutdownMode = ShutdownHalt;
    }
}

void CKernel::LoadConfig(void)
{
    TArcadeConfig Cfg;
    if (!CConfigManager::Load(&Cfg))
        return;

    m_Audio.SetOutput(Cfg.AudioOutput);
    m_Audio.SetMuted(Cfg.bAudioMuted);
    m_RetroHost.SetSwapRB(Cfg.bSwapRB);
    m_RetroHost.SetVideoFilter(Cfg.VideoFilter);
    m_RetroHost.SetPadMap(0, Cfg.PadMap[0]);
    m_RetroHost.SetPadMap(1, Cfg.PadMap[1]);
    m_Logger.Write(
        FromKernel,
        LogNotice,
        "Config loaded: filter=%s audio=%s",
        m_RetroHost.GetVideoFilterName(),
        (Cfg.AudioOutput == AudioOutputPWM) ? "PWM" : "HDMI");
}

void CKernel::SaveConfig(void)
{
    if (!m_bSDMounted)
        return;

    TArcadeConfig Cfg;
    Cfg.AudioOutput = m_Audio.GetOutput();
    Cfg.bAudioMuted = m_Audio.IsMuted();
    Cfg.bSwapRB = m_RetroHost.GetSwapRB();
    Cfg.VideoFilter = m_RetroHost.GetVideoFilter();
    const unsigned *pM0 = m_RetroHost.GetPadMap(0);
    const unsigned *pM1 = m_RetroHost.GetPadMap(1);
    for (unsigned i = 0; i < ARCADE_PAD_MAP_COUNT; i++)
    {
        Cfg.PadMap[0][i] = (pM0 != 0) ? pM0[i] : 0;
        Cfg.PadMap[1][i] = (pM1 != 0) ? pM1[i] : 0;
    }

    if (CConfigManager::Save(&Cfg))
        m_Logger.Write(FromKernel, LogNotice, "Config saved to SD:/consoleos.cfg");
}

void CKernel::CoreLoadProgressCallback(void *pContext, const char *pStage, const char *pDetail)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis != 0)
        pThis->RenderBootScreen(pStage, pDetail);
}

void CKernel::LaunchGame(unsigned nFileIndex)
{
    if (nFileIndex >= s_ZipInventory.nFileCount)
        return;

    const char *pPath = s_ZipInventory.Files[nFileIndex].Path;
    const TSystemDef *pSystem = CSystemRegistry::FindByRomPath(pPath);
    if (pSystem == 0)
    {
        m_Logger.Write(FromKernel, LogError, "No core mapped for path: %s", pPath);
        RenderBootScreen("UNKNOWN SYSTEM", "Place ROMs inside SD:/roms/<system>/");
        m_Timer.MsDelay(1500);
        m_bScreenDirty = TRUE;
        return;
    }

    char LoadingDetail[96];
    LoadingDetail[0] = '\0';
    AppendStr(LoadingDetail, sizeof(LoadingDetail), pSystem->pDisplayName);
    AppendStr(LoadingDetail, sizeof(LoadingDetail), " (");
    AppendStr(LoadingDetail, sizeof(LoadingDetail), pSystem->pCoreName);
    AppendStr(LoadingDetail, sizeof(LoadingDetail), ")");
    RenderBootScreen("LOADING CORE...", LoadingDetail);

    const retro_core_api *pAPI = m_CoreLoader.LoadCore(pSystem->pCorePath, CoreLoadProgressCallback, this);
    if (pAPI == 0)
    {
        const char *pErr = m_CoreLoader.GetLastError();
        m_Logger.Write(FromKernel, LogError, "Failed to load core: %s (%s)", pSystem->pCorePath, pErr);
        RenderBootScreen("CORE LOAD FAILED", (pErr != 0 && pErr[0] != '\0') ? pErr : pSystem->pCorePath);
        m_Timer.MsDelay(2500);
        m_bScreenDirty = TRUE;
        return;
    }

    char FallbackTitle[64];
    const char *pTitle = CGameDB::GetDisplayTitle(pPath, FallbackTitle, sizeof(FallbackTitle));
    RenderBootScreen("LOADING GAME...", pTitle);

    CCoreLoader::ResetExecPool();

    TRetroSessionStats Stats;
    boolean bOK = m_RetroHost.RunCore(
        pAPI,
        pPath,
        RetroTickCallback,
        this,
        &Stats);

    if (bOK)
    {
        m_Logger.Write(
            FromKernel,
            LogNotice,
            "%s: %uFPS c:%u b:%u v:%u %uMHz",
            pSystem->pCoreName,
            Stats.nFps,
            Stats.nCoreUs,
            Stats.nBlitUs,
            Stats.nVsyncUs,
            m_CPUThrottle.GetClockRate() / 1000000u);
    }
    else
    {
        const char *pErr = m_RetroHost.GetLastError();
        m_Logger.Write(FromKernel, LogError, "Game load failed: %s (%s)", pPath, pErr);
        RenderBootScreen("GAME LOAD FAILED", (pErr != 0 && pErr[0] != '\0') ? pErr : pPath);
        m_Timer.MsDelay(2500);
    }

    // Always reload core cleanly on next launch so static .data/.bss starts fresh.
    m_CoreLoader.UnloadCore();
    m_bScreenDirty = TRUE;
}

void CKernel::RetroTickCallback(void *pContext)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis == 0)
        return;

    static unsigned s_nPollDiv = 0;
    if ((++s_nPollDiv % 60u) == 0)
        pThis->PollUSBDevices();

    TInputEvent Event;
    while (pThis->m_InputManager.GetNextEvent(&Event))
    {
        pThis->m_RetroHost.HandleInputEvent(&Event);
    }

    if (pThis->m_ShutdownMode != ShutdownNone)
        pThis->m_RetroHost.RequestExit();
}

void CKernel::LaunchTestCore(void)
{
    TRetroSessionStats Stats;
    m_RetroHost.RunCore(
        GetRetroTestCoreAPI(),
        "",
        RetroTickCallback,
        this,
        &Stats);

    m_Logger.Write(
        FromKernel,
        LogNotice,
        "TestCore: %u frames, %u FPS, %u audio",
        Stats.nFramesRun,
        Stats.nFps,
        Stats.nAudioFrames);

    m_bScreenDirty = TRUE;
}

void CKernel::KeyboardRawHandler(
    unsigned char ucModifiers,
    const unsigned char RawKeys[6],
    void *pArg)
{
    CKernel *pThis = (CKernel *) pArg;
    if (pThis == 0)
        return;

    pThis->m_InputManager.KeyboardStatus(ucModifiers, RawKeys);
}

void CKernel::GamePadStatusHandler(
    unsigned nDeviceIndex,
    const TGamePadState *pState)
{
    if (s_pThis == 0 || pState == 0)
        return;

    s_pThis->m_InputManager.GamePadStatus(nDeviceIndex, pState);
}

void CKernel::GamePadRemovedHandler(
    CDevice *pDevice,
    void *pContext)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis == 0)
        return;

    for (unsigned i = 0; i < MAX_GAMEPADS; i++)
    {
        if (pThis->m_pGamePad[i] == (CUSBGamePadDevice *) pDevice)
        {
            pThis->m_InputManager.GamePadDisconnected(i);
            pThis->m_pGamePad[i] = 0;
            pThis->m_Menu.SetGamepadConnected(i, FALSE);
            pThis->m_Menu.SetGamepadStyle(i, PadStyleXbox);
            if (i == 0)
                pThis->m_RetroHost.SetPadStyle(PadStyleXbox);
            pThis->m_bScreenDirty = TRUE;
            CLogger::Get()->Write(FromKernel, LogNotice, "USB gamepad removed");
            break;
        }
    }
}

void CKernel::KeyboardRemovedHandler(
    CDevice *pDevice,
    void *pContext)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis == 0)
        pThis = s_pThis;

    if (pThis == 0 || pThis->m_pKeyboard != (CUSBKeyboardDevice *) pDevice)
        return;

    pThis->m_pKeyboard = 0;
    CLogger::Get()->Write(FromKernel, LogNotice, "USB keyboard removed");
}

boolean CKernel::IsGamePadRegistered(CUSBGamePadDevice *pGamePad) const
{
    if (pGamePad == 0)
        return FALSE;

    for (unsigned i = 0; i < MAX_GAMEPADS; i++)
    {
        if (m_pGamePad[i] == pGamePad)
            return TRUE;
    }

    return FALSE;
}

void CKernel::ShutdownHandler(void)
{
    if (s_pThis != 0)
        s_pThis->m_ShutdownMode = ShutdownReboot;
}

static boolean IsZipFile(const char *pName)
{
    const char *pDot = 0;
    for (unsigned i = 0; pName[i] != '\0'; i++)
    {
        if (pName[i] == '.')
            pDot = &pName[i];
    }

    if (pDot == 0 ||
        pDot[1] == '\0' ||
        pDot[2] == '\0' ||
        pDot[3] == '\0' ||
        pDot[4] != '\0')
        return FALSE;

    char a = pDot[1];
    char b = pDot[2];
    char c = pDot[3];

    if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
    if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';

    return a == 'z' && b == 'i' && c == 'p';
}

void CKernel::ScanDirectory(
    const char *pPath,
    unsigned nDepth,
    unsigned *pTotal,
    unsigned *pDirectories,
    unsigned *pZipFiles)
{
    if (nDepth > SCAN_MAX_DEPTH || *pTotal >= SCAN_MAX_ENTRIES)
        return;

#ifdef CONSOLEOS_USE_STDLIB
    FATFS_DIR Directory;
#else
    DIR Directory;
#endif
    FRESULT Result = f_opendir(&Directory, pPath);

    if (Result != FR_OK)
    {
        m_Logger.Write(FromKernel, LogWarning, "Cannot open directory: error %d", (int) Result);
        return;
    }

    while (*pTotal < SCAN_MAX_ENTRIES)
    {
        Result = f_readdir(&Directory, &s_ScanFileInfo);
        if (Result != FR_OK || s_ScanFileInfo.fname[0] == '\0')
            break;

        if (s_ScanFileInfo.fname[0] == '.' &&
            (s_ScanFileInfo.fname[1] == '\0' ||
             (s_ScanFileInfo.fname[1] == '.' && s_ScanFileInfo.fname[2] == '\0')))
            continue;

        (*pTotal)++;

        boolean bIsDirectory = (s_ScanFileInfo.fattrib & AM_DIR) != 0;
        const TSystemDef *pDirSystem = CSystemRegistry::FindByRomPath(pPath);
        boolean bIsRomFile = FALSE;
        if (!bIsDirectory)
        {
            if (pDirSystem != 0)
                bIsRomFile = CSystemRegistry::IsSupportedExtension(pDirSystem, s_ScanFileInfo.fname);
            else
                bIsRomFile = IsZipFile(s_ScanFileInfo.fname);
        }

        if (bIsDirectory)
            (*pDirectories)++;

        if (bIsRomFile)
        {
            (*pZipFiles)++;

            if (JoinPath(s_ScanZipPath, sizeof(s_ScanZipPath), pPath, s_ScanFileInfo.fname))
            {
                if (s_ZipInventory.nFileCount < ZIP_INVENTORY_MAX_FILES)
                {
                    unsigned FileIndex = s_ZipInventory.nFileCount;
#ifdef ARCADEOS_SELFTEST
                    CZipReader ZipReader(&m_Logger);
                    unsigned nEntries = 0;

                    if (ZipReader.Inspect(
                            s_ScanZipPath,
                            &nEntries,
                            &s_ZipInventory,
                            FileIndex))
                    {
                        s_ZipInventory.nFileCount++;
                        m_nValidZipFiles++;
                        m_nZipEntries += nEntries;
                    }
                    else
                    {
                        m_nInvalidZipFiles++;
                    }
#else
                    TZipFileRecord *pFile = &s_ZipInventory.Files[FileIndex];
                    unsigned nPathLen = strlen(s_ScanZipPath);
                    if (nPathLen >= sizeof(pFile->Path))
                        nPathLen = sizeof(pFile->Path) - 1;
                    memcpy(pFile->Path, s_ScanZipPath, nPathLen);
                    pFile->Path[nPathLen] = '\0';
                    pFile->nEntryCount = 0;
                    pFile->bValid = TRUE;
                    s_ZipInventory.nFileCount++;
                    m_nValidZipFiles++;
#endif
                }
                else
                {
                    s_ZipInventory.bTruncated = TRUE;
                    m_nInvalidZipFiles++;
                    m_Logger.Write(FromKernel, LogWarning, "ZIP inventory file capacity reached");
                }

                m_bZipInspected = TRUE;
            }
            else
            {
                m_nInvalidZipFiles++;
                m_bZipInspected = TRUE;
                m_Logger.Write(FromKernel, LogWarning, "ZIP path too long: %s", s_ScanFileInfo.fname);
            }
        }

        if (bIsDirectory && nDepth < SCAN_MAX_DEPTH && *pTotal < SCAN_MAX_ENTRIES)
        {
            if (JoinPath(
                    s_ScanDirPaths[nDepth + 1],
                    sizeof(s_ScanDirPaths[nDepth + 1]),
                    pPath,
                    s_ScanFileInfo.fname))
            {
                ScanDirectory(
                    s_ScanDirPaths[nDepth + 1],
                    nDepth + 1,
                    pTotal,
                    pDirectories,
                    pZipFiles);
            }
        }
    }

    f_closedir(&Directory);
}

boolean CKernel::LoadGameListCache(void)
{
    if (!m_bSDMounted)
        return FALSE;

    FIL File;
    if (f_open(&File, GAMELIST_CACHE_PATH, FA_READ) != FR_OK)
        return FALSE;

    s_ZipInventory.nFileCount = 0;
    s_ZipInventory.nEntryCount = 0;
    s_ZipInventory.bTruncated = FALSE;
    m_bZipInspected = TRUE;
    m_nValidZipFiles = 0;
    m_nInvalidZipFiles = 0;
    m_nZipEntries = 0;

    char Line[ZIP_INVENTORY_PATH_SIZE];
    while (s_ZipInventory.nFileCount < ZIP_INVENTORY_MAX_FILES
           && f_gets(Line, sizeof(Line), &File) != 0)
    {
        unsigned nLen = strlen(Line);
        while (nLen > 0 && (Line[nLen - 1] == '\r' || Line[nLen - 1] == '\n'
            || Line[nLen - 1] == ' ' || Line[nLen - 1] == '\t'))
        {
            Line[--nLen] = '\0';
        }
        if (nLen == 0)
            continue;

        TZipFileRecord *pFile = &s_ZipInventory.Files[s_ZipInventory.nFileCount];
        if (nLen >= sizeof(pFile->Path))
            nLen = sizeof(pFile->Path) - 1;
        memcpy(pFile->Path, Line, nLen);
        pFile->Path[nLen] = '\0';
        pFile->nEntryCount = 0;
        pFile->bValid = TRUE;
        s_ZipInventory.nFileCount++;
        m_nValidZipFiles++;
    }

    f_close(&File);
    m_Logger.Write(
        FromKernel,
        LogNotice,
        "Game list cache loaded: %u games",
        m_nValidZipFiles);
    return TRUE;
}

boolean CKernel::SaveGameListCache(void)
{
    if (!m_bSDMounted)
        return FALSE;

    FIL File;
    if (f_open(&File, GAMELIST_CACHE_PATH, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK)
        return FALSE;

    for (unsigned i = 0; i < s_ZipInventory.nFileCount; i++)
    {
        const char *pPath = s_ZipInventory.Files[i].Path;
        unsigned nLen = strlen(pPath);
        UINT nWritten = 0;
        if (nLen > 0)
            f_write(&File, pPath, nLen, &nWritten);
        f_write(&File, "\n", 1, &nWritten);
    }

    f_close(&File);
    return TRUE;
}

void CKernel::ScanAndCacheGames(boolean bShowDoneInMenu)
{
    if (!m_bSDMounted)
    {
        if (bShowDoneInMenu)
        {
            m_Menu.SetSettingsMessage("SD card not mounted");
            m_bScreenDirty = TRUE;
        }
        return;
    }

    RenderBootScreen("SCANNING GAMES...", "Reading SD:/roms");

    s_ZipInventory.nFileCount = 0;
    s_ZipInventory.nEntryCount = 0;
    s_ZipInventory.bTruncated = FALSE;

    m_bZipInspected = FALSE;
    m_nValidZipFiles = 0;
    m_nInvalidZipFiles = 0;
    m_nZipEntries = 0;

    unsigned nTotal = 0;
    unsigned nDirectories = 0;
    unsigned nZipFiles = 0;

    ScanDirectory("SD:/roms", 0, &nTotal, &nDirectories, &nZipFiles);
    if (s_ZipInventory.nFileCount == 0 && nTotal == 0)
    {
        // Fallback if ROMs were placed directly on SD:/ instead of SD:/roms.
        ScanDirectory("SD:/", 0, &nTotal, &nDirectories, &nZipFiles);
    }

    SaveGameListCache();

    m_Logger.Write(
        FromKernel,
        LogNotice,
        "SD scan: %u entries, %u dirs, %u ZIP (%u listed)",
        nTotal,
        nDirectories,
        nZipFiles,
        m_nValidZipFiles);

    s_ScanStatusMsg[0] = '\0';
    AppendUint(s_ScanStatusMsg, sizeof(s_ScanStatusMsg), m_nValidZipFiles);
    AppendStr(s_ScanStatusMsg, sizeof(s_ScanStatusMsg), (m_nValidZipFiles == 1) ? " game found" : " games found");

    if (bShowDoneInMenu)
    {
        m_Menu.SetZipInventory(&s_ZipInventory);
        m_Menu.SetSettingsMessage(s_ScanStatusMsg);
        m_bScreenDirty = TRUE;
    }
}

void CKernel::ListRootDirectory(void)
{
    ScanAndCacheGames(FALSE);
}

boolean CKernel::UpdateDiagnostics(void)
{
    boolean bUpdated = FALSE;

    TLogSeverity Severity;
    char Source[LOG_MAX_SOURCE];
    char Message[LOG_MAX_MESSAGE];
    time_t Time;
    unsigned HundredthTime;
    int TimeZone;

    while (m_Logger.ReadEvent(
        &Severity,
        Source,
        Message,
        &Time,
        &HundredthTime,
        &TimeZone))
    {
        if (m_nDiagnosticCount < 5)
            m_nDiagnosticCount++;

        if (m_nDiagnosticCount > 1)
        {
            memmove(
                &m_DiagnosticLines[1],
                &m_DiagnosticLines[0],
                (m_nDiagnosticCount - 1) * sizeof(m_DiagnosticLines[0]));
        }

        TDiagnosticLine *pLine = &m_DiagnosticLines[0];
        pLine->Severity = Severity;

        strncpy(pLine->Source, Source, sizeof(pLine->Source) - 1);
        pLine->Source[sizeof(pLine->Source) - 1] = '\0';

        strncpy(pLine->Message, Message, sizeof(pLine->Message) - 1);
        pLine->Message[sizeof(pLine->Message) - 1] = '\0';

        bUpdated = TRUE;
    }

    return bUpdated;
}

void CKernel::RenderDiagnosticsPanel(void)
{
    if (m_pGraphics == 0)
        return;

    unsigned nW = m_pGraphics->GetWidth();
    unsigned nH = m_pGraphics->GetHeight();

    unsigned nPanelX = 12;
    unsigned nPanelW = (nW > 24) ? (nW - 24) : nW;
    unsigned nPanelH = 98;
    unsigned nPanelY = (nH > 128) ? (nH - 128) : 0;

    m_pGraphics->DrawRect(nPanelX, nPanelY, nPanelW, nPanelH, UI_COLOR_PANEL_DARK);
    m_pGraphics->DrawRectOutline(nPanelX, nPanelY, nPanelW, nPanelH, UI_COLOR_BORDER);
    m_pGraphics->DrawRect(nPanelX, nPanelY, nPanelW, 18, UI_COLOR_HEADER);
    m_pGraphics->DrawText(
        nPanelX + 10,
        nPanelY + 2,
        UI_COLOR_TEXT_DIM,
        "DIAGNOSTICOS - EVENTOS RECENTES");

    unsigned nMaxChars = (nPanelW > 20) ? ((nPanelW - 20) / 8) : 20;

    for (unsigned i = 0; i < 5 && i < m_nDiagnosticCount; i++)
    {
        const TDiagnosticLine *pLine = &m_DiagnosticLines[i];

        T2DColor Color = UI_COLOR_ACCENT;
        const char *pPrefix = "[INFO] ";

        switch (pLine->Severity)
        {
        case LogPanic:
        case LogError:
            Color = UI_COLOR_ERROR;
            pPrefix = "[ERR]  ";
            break;

        case LogWarning:
            Color = UI_COLOR_WARN;
            pPrefix = "[WARN] ";
            break;

        default:
            Color = UI_COLOR_ACCENT;
            pPrefix = "[INFO] ";
            break;
        }

        char LineBuf[128];
        LineBuf[0] = '\0';
        AppendStr(LineBuf, sizeof(LineBuf), pPrefix);
        AppendStr(LineBuf, sizeof(LineBuf), pLine->Source);
        AppendStr(LineBuf, sizeof(LineBuf), ": ");
        AppendStr(LineBuf, sizeof(LineBuf), pLine->Message);

        if (strlen(LineBuf) > nMaxChars && nMaxChars < sizeof(LineBuf))
            LineBuf[nMaxChars] = '\0';

        m_pGraphics->DrawText(nPanelX + 10, nPanelY + 20 + i * 15, Color, LineBuf);
    }

    // Bottom status bar
    unsigned nBarY = (nH > 24) ? (nH - 24) : 0;
    m_pGraphics->DrawRect(0, nBarY, nW, 24, UI_COLOR_HEADER);
    m_pGraphics->DrawRect(0, nBarY, nW, 1, UI_COLOR_BORDER);

    char ZipBuf[96];
    ZipBuf[0] = '\0';
    if (!m_bZipInspected)
    {
        AppendStr(ZipBuf, sizeof(ZipBuf), "ZIP: NAO INSPECIONADO");
    }
    else
    {
        AppendStr(ZipBuf, sizeof(ZipBuf), "ZIP: ");
        AppendUint(ZipBuf, sizeof(ZipBuf), m_nValidZipFiles);
        AppendStr(ZipBuf, sizeof(ZipBuf), " valid, ");
        AppendUint(ZipBuf, sizeof(ZipBuf), m_nInvalidZipFiles);
        AppendStr(ZipBuf, sizeof(ZipBuf), " invalid, ");
        AppendUint(ZipBuf, sizeof(ZipBuf), m_nZipEntries);
        AppendStr(ZipBuf, sizeof(ZipBuf), " entries");
        if (s_ZipInventory.bTruncated)
            AppendStr(ZipBuf, sizeof(ZipBuf), " [TRUNC]");
    }

    m_pGraphics->DrawText(
        14,
        nBarY + 5,
        s_ZipInventory.bTruncated ? UI_COLOR_WARN : UI_COLOR_TEXT_DIM,
        ZipBuf);

    char AudioBuf[64];
    AudioBuf[0] = '\0';
    T2DColor AudioColor = UI_COLOR_ERROR;
    if (!m_Audio.IsReady())
    {
        AppendStr(AudioBuf, sizeof(AudioBuf), "AUDIO: FALHA");
        AudioColor = UI_COLOR_ERROR;
    }
    else if (m_Audio.IsMuted())
    {
        AppendStr(AudioBuf, sizeof(AudioBuf), "AUDIO: MUDO (");
        AppendStr(AudioBuf, sizeof(AudioBuf), m_Audio.GetOutputName());
        AppendStr(AudioBuf, sizeof(AudioBuf), ")");
        AudioColor = UI_COLOR_WARN;
    }
    else
    {
        AppendStr(AudioBuf, sizeof(AudioBuf), "AUDIO: ");
        AppendStr(AudioBuf, sizeof(AudioBuf), m_Audio.GetOutputName());
        AppendStr(AudioBuf, sizeof(AudioBuf), " 48kHz");
        AudioColor = UI_COLOR_OK;
    }

    m_pGraphics->DrawText(
        nW - 14,
        nBarY + 5,
        AudioColor,
        AudioBuf,
        C2DGraphics::AlignRight);
}

void CKernel::RenderFullFrame(void)
{
    if (m_pGraphics == 0)
        return;

    m_Menu.Render(*m_pGraphics);
    m_pGraphics->UpdateDisplay();
}

struct TZipVerifySink
{
    unsigned nBytes;
};

static boolean CountVerifyBytes(
    void *pContext,
    const BYTE *pData,
    unsigned nSize)
{
    if (pContext == 0 || (nSize > 0 && pData == 0))
        return FALSE;

    TZipVerifySink *pSink = (TZipVerifySink *) pContext;
    if (nSize > 0xFFFFFFFFu - pSink->nBytes)
        return FALSE;

    pSink->nBytes += nSize;
    return TRUE;
}

boolean CKernel::VerifyZipArchiveCallback(
    void *pContext,
    unsigned nFileIndex,
    TZipVerifyResult *pResult)
{
    CKernel *pThis = (CKernel *) pContext;
    if (pThis == 0 || pResult == 0)
        return FALSE;

    return pThis->VerifyZipArchive(nFileIndex, pResult);
}

boolean CKernel::VerifyZipArchive(
    unsigned nFileIndex,
    TZipVerifyResult *pResult)
{
    if (pResult == 0 || nFileIndex >= s_ZipInventory.nFileCount)
        return FALSE;

    pResult->nTotalEntries = 0;
    pResult->nOkEntries = 0;
    pResult->nFailedEntries = 0;
    pResult->nSkippedEntries = 0;
    pResult->nTotalBytes = 0;
    pResult->nElapsedMs = 0;

    unsigned nStartTicks = m_Timer.GetClockTicks();
    CZipReader ZipReader(&m_Logger);

    for (unsigned i = 0; i < s_ZipInventory.nEntryCount; i++)
    {
        const TZipEntryRecord *pEntry = &s_ZipInventory.Entries[i];
        if (pEntry->nFileIndex != nFileIndex)
            continue;

        pResult->nTotalEntries++;

        unsigned nNameLen = strlen(pEntry->Name);
        if (nNameLen > 0 && pEntry->Name[nNameLen - 1] == '/')
        {
            pResult->nSkippedEntries++;
            continue;
        }

        if (pEntry->bEncrypted || (pEntry->Method != 0 && pEntry->Method != 8))
        {
            pResult->nSkippedEntries++;
            continue;
        }

        TZipVerifySink Sink;
        Sink.nBytes = 0;

        if (ZipReader.Extract(&s_ZipInventory, i, CountVerifyBytes, &Sink))
        {
            pResult->nOkEntries++;
            if (Sink.nBytes <= 0xFFFFFFFFu - pResult->nTotalBytes)
                pResult->nTotalBytes += Sink.nBytes;
        }
        else
        {
            pResult->nFailedEntries++;
        }
    }

    unsigned nElapsedTicks = m_Timer.GetClockTicks() - nStartTicks;
    pResult->nElapsedMs = nElapsedTicks / 1000u;

    m_Logger.Write(
        FromKernel,
        (pResult->nFailedEntries == 0) ? LogNotice : LogWarning,
        "ZIP verify: %u/%u ok, %u fail, %u skip, %u ms",
        pResult->nOkEntries,
        pResult->nTotalEntries,
        pResult->nFailedEntries,
        pResult->nSkippedEntries,
        pResult->nElapsedMs);

    return TRUE;
}

void CKernel::ProcessInputEvents(void)
{
    static unsigned AxisEventCount = 0;

    unsigned nDropped = m_InputManager.GetDroppedEvents();
    if (nDropped != m_nLastDroppedEvents)
    {
        m_nLastDroppedEvents = nDropped;
        m_Logger.Write(
            FromKernel,
            LogWarning,
            "Input queue dropped events: %u",
            nDropped);
    }

    TInputEvent Event;

    while (m_InputManager.GetNextEvent(&Event))
    {
        if (Event.type == InputHat)
        {
            m_Logger.Write(
                FromKernel,
                LogNotice,
                "PAD %u HAT %u = %d",
                (unsigned) Event.device,
                Event.code,
                Event.value);
        }
        else if (Event.type == InputAxis)
        {
            ++AxisEventCount;
            if ((AxisEventCount & 3U) == 0)
            {
                m_Logger.Write(
                    FromKernel,
                    LogNotice,
                    "PAD %u AXIS %u = %d",
                    (unsigned) Event.device,
                    Event.code,
                    Event.value);
            }
        }
        else if (Event.type == InputButtonDown)
        {
            m_Logger.Write(
                FromKernel,
                LogNotice,
                "PAD %u BUTTON DOWN = 0x%X",
                (unsigned) Event.device,
                Event.code);
        }

        if (m_Menu.IsRemapping())
        {
            if (m_Menu.HandleRemapEvent(&Event))
                m_bScreenDirty = TRUE;
        }
        else if (m_Menu.HandleEvent(&Event, &m_InputManager))
        {
            m_bScreenDirty = TRUE;
        }
    }
}
