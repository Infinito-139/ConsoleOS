#include "retro_host.h"
#include "../metadata/gamedb.h"
#include "../video/ui_draw.h"
#include "../video/ui_palette.h"
#include "../video/video_blit.h"
#include "../zipreader.h"

#include <circle/bcmframebuffer.h>
#include <circle/cputhrottle.h>
#include <circle/string.h>
#include <circle/synchronize.h>
#include <circle/usb/usbgamepad.h>
#include <fatfs/ff.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const char FromRetro[] = "RETRO";

// Active multi-disc control interface registered by cores (e.g. pcsx_rearmed, picodrive).
static struct retro_disk_control_callback s_DiskCtrl;

static void BuildSavePath(const char *pGamePath, char *pOut, size_t nOutSize)
{
    if (pOut == 0 || nOutSize == 0)
        return;
    pOut[0] = '\0';
    if (pGamePath == 0 || pGamePath[0] == '\0')
        return;

    const char *pBase = pGamePath;
    for (const char *p = pGamePath; *p != '\0'; p++)
    {
        if (*p == '/' || *p == '\\')
            pBase = p + 1;
    }

    char NameBuf[192];
    strncpy(NameBuf, pBase, sizeof(NameBuf) - 1);
    NameBuf[sizeof(NameBuf) - 1] = '\0';

    char *pDot = strrchr(NameBuf, '.');
    if (pDot != 0 && pDot != NameBuf)
        *pDot = '\0';

    snprintf(pOut, nOutSize, "SD:/saves/%s.srm", NameBuf);
}

static void LoadSaveRam(const struct retro_core_api *pCore, const char *pSavePath, CLogger *pLogger)
{
    if (pCore == 0 || pCore->get_memory_data == 0 || pCore->get_memory_size == 0
        || pSavePath == 0 || pSavePath[0] == '\0')
        return;

    void *pData = pCore->get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t nSize = pCore->get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (pData == 0 || nSize == 0)
        return;

    FIL File;
    if (f_open(&File, pSavePath, FA_READ) != FR_OK)
        return;

    UINT nRead = 0;
    FRESULT res = f_read(&File, pData, (UINT) nSize, &nRead);
    f_close(&File);
    if (res == FR_OK && pLogger != 0)
        pLogger->Write(FromRetro, LogNotice, "Loaded SRM: %s (%u bytes)", pSavePath, (unsigned) nRead);
}

static void SaveSaveRam(const struct retro_core_api *pCore, const char *pSavePath, CLogger *pLogger)
{
    if (pCore == 0 || pCore->get_memory_data == 0 || pCore->get_memory_size == 0
        || pSavePath == 0 || pSavePath[0] == '\0')
        return;

    const void *pData = pCore->get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t nSize = pCore->get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (pData == 0 || nSize == 0)
        return;

    FIL File;
    if (f_open(&File, pSavePath, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
    {
        if (pLogger != 0)
            pLogger->Write(FromRetro, LogWarning, "Failed to save SRM: %s", pSavePath);
        return;
    }

    UINT nWritten = 0;
    FRESULT res = f_write(&File, pData, (UINT) nSize, &nWritten);
    f_close(&File);
    if (res == FR_OK && pLogger != 0)
        pLogger->Write(FromRetro, LogNotice, "Saved SRM: %s (%u bytes)", pSavePath, (unsigned) nWritten);
}

// Fixed-point 16.16 linear audio resampler to match CAudioManager (48 kHz).
static const unsigned RESAMP_MAX_FRAMES = 4096u;
static s16 s_ResampBuf[RESAMP_MAX_FRAMES * 2u];
static u32 s_nAudioStep16 = 65536u;
static u32 s_nAudioPhase16 = 0u;
static s16 s_LastAudioL = 0;
static s16 s_LastAudioR = 0;

static void UpdateAudioResamplerRate(double dSrcRate)
{
    if (dSrcRate < 8000.0 || dSrcRate > 192000.0)
        dSrcRate = 48000.0;
    s_nAudioStep16 = (u32) ((dSrcRate * 65536.0) / 48000.0 + 0.5);
    if (s_nAudioStep16 == 0u)
        s_nAudioStep16 = 65536u;
    s_nAudioPhase16 = 0u;
    s_LastAudioL = 0;
    s_LastAudioR = 0;
}

static const unsigned MAX_CONVERT_W = 640;
static const unsigned MAX_CONVERT_H = 480;
static const unsigned OVERLAY_MAX_W = 520;
static const unsigned OVERLAY_MAX_H = 420;
static u16 s_OverlayBgBuf[OVERLAY_MAX_W * OVERLAY_MAX_H];
static u16 s_OverlayWorkBuf[OVERLAY_MAX_W * OVERLAY_MAX_H];
static u16 s_ConvertBuf[MAX_CONVERT_W * MAX_CONVERT_H];
static u16 s_RowBuf[BLIT_MAX_DST_W] __attribute__((aligned(4)));
static u16 s_HRow0[BLIT_MAX_DST_W] __attribute__((aligned(4)));
static u16 s_HRow1[BLIT_MAX_DST_W] __attribute__((aligned(4)));
static TBlitCache s_BlitCache;

CRetroHost *CRetroHost::s_pInstance = 0;

CRetroHost::CRetroHost(
    C2DGraphics *pGraphics,
    CAudioManager *pAudio,
    CInputManager *pInput,
    CTimer *pTimer,
    CLogger *pLogger)
:
    m_pGraphics(pGraphics),
    m_pAudio(pAudio),
    m_pInput(pInput),
    m_pTimer(pTimer),
    m_pFrameTimer(0),
    m_pLogger(pLogger),
    m_PixelFormat(RETRO_PIXEL_FORMAT_RGB565),
    m_bExitRequested(FALSE),
    m_bEscapePressed(FALSE),
    m_bStartHoldActive(FALSE),
    m_nStartHoldStartTicks(0),
    m_nStartHoldMs(0),
    m_bSelectHoldActive(FALSE),
    m_nSelectHoldStartTicks(0),
    m_bWaitStartRelease(FALSE),
    m_bWaitSelectRelease(FALSE),
    m_bRawConfirmDown(FALSE),
    m_bRawBackDown(FALSE),
    m_bKeyConfirmDown(FALSE),
    m_nInjectKey(0),
    m_nInjectFramesLeft(0),
    m_nLastRawButton(0),
    m_bFrameSubmitted(FALSE),
    m_nFBPage(0),
    m_nVPageCount(2),
    m_bSwapRB(FALSE),
    m_VideoFilter(VideoFilterSharpBilinear),
    m_bFight6(FALSE),
    m_PadStyle(PadStyleXbox),
    m_bExitBarWasDrawn(FALSE),
    m_bNeedClearBothPages(TRUE),
#ifdef ARM_ALLOW_MULTI_CORE
    m_pVideoWorker(0),
#endif
    m_nLastWidth(0),
    m_nLastHeight(0),
    m_nLastBlitUs(0),
    m_nAvgCoreUs(0),
    m_nAvgBlitUs(0),
    m_nPeakCoreUs(0),
    m_nPeakBlitUs(0),
    m_nCurrentFps(0),
    m_nAudioFramesTotal(0)
{
    m_LastError[0] = '\0';
    memset(&m_AVInfo, 0, sizeof(m_AVInfo));
    ResetPadMaps();
    ClearInputState();
    memset(&s_DiskCtrl, 0, sizeof(s_DiskCtrl));
}

CRetroHost::~CRetroHost(void)
{
    if (s_pInstance == this)
        s_pInstance = 0;
}

void CRetroHost::ClearInputState(void)
{
    for (unsigned i = 0; i < RETRO_MAX_PORTS; i++)
    {
        m_bPortKnownGamePad[i] = FALSE;
        m_PadState[i] = 0;
        m_AxisPadState[i] = 0;
        m_AxisDirX[i] = 0;
        m_AxisDirY[i] = 0;
    }
    m_KeyPadState = 0;
    m_bEscapePressed = FALSE;
    m_bStartHoldActive = FALSE;
    m_nStartHoldStartTicks = 0;
    m_nStartHoldMs = 0;
    m_bSelectHoldActive = FALSE;
    m_nSelectHoldStartTicks = 0;
    m_bWaitStartRelease = FALSE;
    m_bWaitSelectRelease = FALSE;
    m_bRawConfirmDown = FALSE;
    m_bRawBackDown = FALSE;
    m_bKeyConfirmDown = FALSE;
    m_nInjectKey = 0;
    m_nInjectFramesLeft = 0;
    m_nLastRawButton = 0;
}

void CRetroHost::RequestExit(void)
{
    m_bExitRequested = TRUE;
}

void CRetroHost::SetGraphics(C2DGraphics *pGraphics)
{
    m_pGraphics = pGraphics;
}

boolean CRetroHost::IsStartPressed(void) const
{
    u16 P1 = m_PadState[0] | m_AxisPadState[0] | m_KeyPadState;
    return (P1 & (u16) (1u << RETRO_DEVICE_ID_JOYPAD_START)) != 0;
}

boolean CRetroHost::IsSelectPressed(void) const
{
    u16 P1 = m_PadState[0] | m_AxisPadState[0] | m_KeyPadState;
    return (P1 & (u16) (1u << RETRO_DEVICE_ID_JOYPAD_SELECT)) != 0;
}

// Returns: 0 = none, 1 = START held 2s (pause menu), 2 = SELECT held 2s (service/DIP menu)
unsigned CRetroHost::UpdateHoldMenus(unsigned nNowTicks)
{
    if (m_bEscapePressed)
    {
        m_bEscapePressed = FALSE;
        return 1u;
    }

    boolean bStart = IsStartPressed();
    if (!bStart)
    {
        m_bWaitStartRelease = FALSE;
        m_bStartHoldActive = FALSE;
        m_nStartHoldMs = 0;
    }
    else if (!m_bWaitStartRelease)
    {
        if (!m_bStartHoldActive)
        {
            m_bStartHoldActive = TRUE;
            m_nStartHoldStartTicks = nNowTicks;
            m_nStartHoldMs = 0;
        }
        else
        {
            m_nStartHoldMs = (nNowTicks - m_nStartHoldStartTicks) / 1000u;
            if (m_nStartHoldMs >= 2000u)
            {
                m_bStartHoldActive = FALSE;
                m_bWaitStartRelease = TRUE;
                return 1u;
            }
        }
    }

    boolean bSelect = IsSelectPressed();
    if (!bSelect)
    {
        m_bWaitSelectRelease = FALSE;
        m_bSelectHoldActive = FALSE;
    }
    else if (!m_bWaitSelectRelease)
    {
        if (!m_bSelectHoldActive)
        {
            m_bSelectHoldActive = TRUE;
            m_nSelectHoldStartTicks = nNowTicks;
        }
        else if (((nNowTicks - m_nSelectHoldStartTicks) / 1000u) >= 2000u)
        {
            m_bSelectHoldActive = FALSE;
            m_bWaitSelectRelease = TRUE;
            return 2u;
        }
    }

    return 0u;
}

void CRetroHost::DrawOverlayCard(
    u8 *pPageBase,
    unsigned nPitchBytes,
    unsigned nDstW,
    unsigned nDstH,
    const char *pTitle,
    const char * const *ppItems,
    unsigned nCount,
    unsigned nSelected,
    const char *pStatusLine,
    boolean bStatusHighlight,
    boolean bUseLarge,
    unsigned nOverrideCardW,
    unsigned nOverrideCardX,
    unsigned nOverrideCardY)
{
    u16 cPanel    = UILogicalToRGB565(UI_COLOR_PANEL);
    u16 cPanelDrk = UILogicalToRGB565(UI_COLOR_PANEL_DARK);
    u16 cAccent   = UILogicalToRGB565(UI_COLOR_ACCENT);
    u16 cBorder   = UILogicalToRGB565(UI_COLOR_BORDER);
    u16 cIce      = UILogicalToRGB565(UI_COLOR_AMBER);
    u16 cText     = UILogicalToRGB565(UI_COLOR_TEXT);
    u16 cDim      = UILogicalToRGB565(UI_COLOR_TEXT_DIM);
    u16 cSelBot   = UILogicalToRGB565(COLOR2D(0, 110, 194));

    boolean bLarge = (nOverrideCardW > 0u) ? bUseLarge : (nDstW >= 900 && nDstH >= 520);
    const TUIFont &TitleFont = bLarge ? UIFontLarge : UIFontMedium;
    const TUIFont &ItemFont  = bLarge ? UIFontMedium : UIFontSmall;

    unsigned nRowH = bLarge ? 52u : 34u;
    unsigned nGap = bLarge ? 12u : 8u;
    unsigned nCardW = (nOverrideCardW > 0u) ? nOverrideCardW : (bLarge ? 460u : 310u);
    if (nOverrideCardW == 0u && nCardW > nDstW - 40u) nCardW = nDstW - 40u;
    unsigned nTitleH = bLarge ? 66u : 44u;
    unsigned nStatusH = (pStatusLine != 0 && pStatusLine[0] != '\0') ? 26u : 0u;
    unsigned nFooterH = bLarge ? 44u : 32u;
    unsigned nCardH = nTitleH + 16u + nCount * nRowH + (nCount - 1u) * nGap + 16u + nStatusH + nFooterH;
    unsigned nCardX = (nOverrideCardW > 0u) ? nOverrideCardX : ((nDstW - nCardW) / 2u);
    unsigned nCardY = (nOverrideCardW > 0u) ? nOverrideCardY : ((nDstH - nCardH) / 2u);

    UIRawRoundShadow(pPageBase, nPitchBytes, nDstW, nDstH, nCardX, nCardY, nCardW, nCardH, 12u);
    UIRawRoundGradientV(pPageBase, nPitchBytes, nDstW, nDstH, nCardX, nCardY, nCardW, nCardH, 12u, cPanel, cPanelDrk);
    UIRawRoundTopHighlight(pPageBase, nPitchBytes, nDstW, nDstH, nCardX, nCardY, nCardW, nCardH, 12u);
    UIRawRoundOutline(pPageBase, nPitchBytes, nDstW, nDstH, nCardX, nCardY, nCardW, nCardH, 12u, cAccent);

    UIRawTextAA(
        pPageBase, nPitchBytes, nDstW, nDstH,
        (int) (nCardX + nCardW / 2u),
        (int) (nCardY + ((nTitleH > TitleFont.nLineHeight) ? ((nTitleH - TitleFont.nLineHeight) / 2u) : 0u)),
        cIce, pTitle, TitleFont, C2DGraphics::AlignCenter);
    UIRawRoundRect(pPageBase, nPitchBytes, nDstW, nDstH, nCardX + 24, nCardY + nTitleH, nCardW - 48, 1, 0u, cBorder);

    unsigned nRowY = nCardY + nTitleH + 16u;
    unsigned nPadX = 24u;
    for (unsigned i = 0; i < nCount; i++)
    {
        boolean bSel = (i == nSelected);
        if (bSel)
        {
            UIRawRoundShadow(pPageBase, nPitchBytes, nDstW, nDstH, nCardX + nPadX, nRowY, nCardW - nPadX * 2, nRowH, 7u);
            UIRawRoundGradientV(pPageBase, nPitchBytes, nDstW, nDstH, nCardX + nPadX, nRowY, nCardW - nPadX * 2, nRowH, 7u, cAccent, cSelBot);
            UIRawRoundTopHighlight(pPageBase, nPitchBytes, nDstW, nDstH, nCardX + nPadX, nRowY, nCardW - nPadX * 2, nRowH, 7u);
            if (nRowH > 12u)
                UIRawRoundRect(pPageBase, nPitchBytes, nDstW, nDstH, nCardX + nPadX + 5, nRowY + 6, 4, nRowH - 12u, 2u, cText);
            UIRawRoundOutline(pPageBase, nPitchBytes, nDstW, nDstH, nCardX + nPadX, nRowY, nCardW - nPadX * 2, nRowH, 7u, cIce);
        }
        else
        {
            UIRawRoundRect(pPageBase, nPitchBytes, nDstW, nDstH, nCardX + nPadX, nRowY, nCardW - nPadX * 2, nRowH, 7u, cPanelDrk);
            UIRawRoundOutline(pPageBase, nPitchBytes, nDstW, nDstH, nCardX + nPadX, nRowY, nCardW - nPadX * 2, nRowH, 7u, cBorder);
        }

        UIRawTextAA(
            pPageBase, nPitchBytes, nDstW, nDstH,
            (int) (nCardX + nCardW / 2u),
            (int) (nRowY + ((nRowH > ItemFont.nLineHeight) ? ((nRowH - ItemFont.nLineHeight) / 2u) : 0u)),
            bSel ? cText : cDim, ppItems[i], ItemFont, C2DGraphics::AlignCenter);

        nRowY += nRowH + nGap;
    }

    if (pStatusLine != 0 && pStatusLine[0] != '\0')
    {
        UIRawTextAA(
            pPageBase, nPitchBytes, nDstW, nDstH,
            (int) (nCardX + nCardW / 2u),
            (int) (nCardY + nCardH - nFooterH - nStatusH + 2u),
            bStatusHighlight ? cIce : cDim, pStatusLine, UIFontSmall, C2DGraphics::AlignCenter);
    }

    // Crisp anti-aliased pill hints centered in the dialog footer.
    {
        unsigned nBg = UILogicalToRGB565(UI_COLOR_BG);
        unsigned nBtnH = bLarge ? 24u : 20u;
        unsigned nBtnY = nCardY + nCardH - nFooterH + (nFooterH - nBtnH) / 2u;
        unsigned nLblY = nCardY + nCardH - nFooterH + ((nFooterH > UIFontSmall.nLineHeight) ? ((nFooterH - UIFontSmall.nLineHeight) / 2u) : 0u);
        unsigned nGroupW = 24u + 6u + UIMeasureText(UIFontSmall, "SELECT") + 20u + 24u + 6u + UIMeasureText(UIFontSmall, "RESUME");
        unsigned nCurX = nCardX + ((nCardW > nGroupW) ? ((nCardW - nGroupW) / 2u) : 12u);

        UIRawPadGlyphPill(pPageBase, nPitchBytes, nDstW, nDstH, nCurX, nBtnY, 24u, nBtnH, cAccent, cIce, (u16) nBg, m_PadStyle, 0u, UIFontSmall);
        nCurX += 30u;
        UIRawTextAA(pPageBase, nPitchBytes, nDstW, nDstH, (int) nCurX, (int) nLblY, cText, "SELECT", UIFontSmall);
        nCurX += UIMeasureText(UIFontSmall, "SELECT") + 20u;

        UIRawPadGlyphPill(pPageBase, nPitchBytes, nDstW, nDstH, nCurX, nBtnY, 24u, nBtnH, cPanelDrk, cAccent, cIce, m_PadStyle, 1u, UIFontSmall);
        nCurX += 30u;
        UIRawTextAA(pPageBase, nPitchBytes, nDstW, nDstH, (int) nCurX, (int) nLblY, cDim, "RESUME", UIFontSmall);
    }
}

int CRetroHost::SelectStartDisc(
    const char *pGamePath,
    TRetroTickCallback pTickCallback,
    void *pTickContext)
{
    if (pGamePath == 0 || pGamePath[0] == '\0')
        return 0;

    size_t nPathLen = strlen(pGamePath);
    if (nPathLen < 4u)
        return 0;

    const char *pExt = pGamePath + nPathLen - 4u;
    if (!((pExt[0] == '.') &&
          (pExt[1] == 'm' || pExt[1] == 'M') &&
          (pExt[2] == '3') &&
          (pExt[3] == 'u' || pExt[3] == 'U')))
    {
        return 0;
    }

    FIL File;
    if (f_open(&File, pGamePath, FA_READ) != FR_OK)
        return 0;

    char M3UBuf[2048];
    UINT nRead = 0;
    FRESULT res = f_read(&File, M3UBuf, sizeof(M3UBuf) - 1u, &nRead);
    f_close(&File);
    if (res != FR_OK || nRead == 0u)
        return 0;
    M3UBuf[nRead] = '\0';

    static const unsigned MAX_DISCS = 6u;
    char DiscLabels[MAX_DISCS][36];
    const char *ppItems[MAX_DISCS];
    unsigned nDiscCount = 0u;

    char *pLine = M3UBuf;
    while (*pLine != '\0' && nDiscCount < MAX_DISCS)
    {
        char *pEnd = pLine;
        while (*pEnd != '\0' && *pEnd != '\r' && *pEnd != '\n')
            pEnd++;
        char cSaved = *pEnd;
        *pEnd = '\0';

        // Trim leading spaces/tabs
        while (*pLine == ' ' || *pLine == '\t')
            pLine++;

        // Trim trailing spaces/tabs
        size_t nLen = strlen(pLine);
        while (nLen > 0u && (pLine[nLen - 1u] == ' ' || pLine[nLen - 1u] == '\t'))
            pLine[--nLen] = '\0';

        if (nLen > 0u && pLine[0] != '#')
        {
            const char *pBase = pLine;
            for (const char *p = pLine; *p != '\0'; p++)
            {
                if (*p == '/' || *p == '\\')
                    pBase = p + 1;
            }
            char ShortBuf[64];
            strncpy(ShortBuf, pBase, sizeof(ShortBuf) - 1u);
            ShortBuf[sizeof(ShortBuf) - 1u] = '\0';
            char *pDot = strrchr(ShortBuf, '.');
            if (pDot != 0 && pDot != ShortBuf)
                *pDot = '\0';

            if (strlen(ShortBuf) > 26u)
                snprintf(DiscLabels[nDiscCount], sizeof(DiscLabels[nDiscCount]), "DISC %u", nDiscCount + 1u);
            else
                snprintf(DiscLabels[nDiscCount], sizeof(DiscLabels[nDiscCount]), "%s", ShortBuf);

            ppItems[nDiscCount] = DiscLabels[nDiscCount];
            nDiscCount++;
        }

        if (cSaved == '\0')
            break;
        pLine = pEnd + 1;
        while (*pLine == '\r' || *pLine == '\n')
            pLine++;
    }

    if (nDiscCount < 2u)
        return 0;

    CBcmFrameBuffer *pFB = (m_pGraphics != 0) ? (CBcmFrameBuffer *) m_pGraphics->GetDisplay() : 0;
    if (pFB == 0)
        return 0;

    u8 *pFBBase = (u8 *) (uintptr) pFB->GetBuffer();
    unsigned nDstW = pFB->GetWidth();
    unsigned nDstH = pFB->GetHeight();
    unsigned nPitch = pFB->GetPitch();
    if (pFBBase == 0 || nDstW == 0 || nDstH == 0 || nPitch == 0)
        return 0;

    // Draw cleanly on page 0 and show it.
#ifdef ARM_ALLOW_MULTI_CORE
    CVideoWorker::LockMailbox();
#endif
    pFB->SetVirtualOffset(0, 0);
#ifdef ARM_ALLOW_MULTI_CORE
    CVideoWorker::UnlockMailbox();
#endif

    // Snapshot clean background.
    for (unsigned y = 0; y < nDstH; y++)
    {
        u16 *pRow = (u16 *) (pFBBase + y * nPitch);
        u16 cBg = UILogicalToRGB565(UI_COLOR_BG);
        for (unsigned x = 0; x < nDstW; x++)
            pRow[x] = cBg;
    }

    unsigned nSel = 0u;
    boolean bDirty = TRUE;
    boolean bDone = FALSE;
    int nResult = 0;

    u16 PrevDir = m_PadState[0] | m_AxisPadState[0] | m_KeyPadState;
    boolean bPrevUp   = (PrevDir & (u16) (1u << RETRO_DEVICE_ID_JOYPAD_UP)) != 0;
    boolean bPrevDown = (PrevDir & (u16) (1u << RETRO_DEVICE_ID_JOYPAD_DOWN)) != 0;
    boolean bPrevConf = m_bRawConfirmDown || m_bKeyConfirmDown;
    boolean bPrevBack = m_bRawBackDown || m_bEscapePressed;
    m_bEscapePressed = FALSE;

    while (!bDone && !m_bExitRequested)
    {
        if (bDirty)
        {
#ifdef ARM_ALLOW_MULTI_CORE
            CVideoWorker::LockMailbox();
#endif
            pFB->WaitForVerticalSync();
#ifdef ARM_ALLOW_MULTI_CORE
            CVideoWorker::UnlockMailbox();
#endif
            DrawOverlayCard(pFBBase, nPitch, nDstW, nDstH, "SELECT DISC", ppItems, nDiscCount, nSel, 0, FALSE);
            bDirty = FALSE;
        }

        if (pTickCallback != 0)
            pTickCallback(pTickContext);

        u16 Dir = m_PadState[0] | m_AxisPadState[0] | m_KeyPadState;
        boolean bUp   = (Dir & (u16) (1u << RETRO_DEVICE_ID_JOYPAD_UP)) != 0;
        boolean bDown = (Dir & (u16) (1u << RETRO_DEVICE_ID_JOYPAD_DOWN)) != 0;
        boolean bConf = m_bRawConfirmDown || m_bKeyConfirmDown;
        boolean bBack = m_bRawBackDown || m_bEscapePressed;

        if (bUp && !bPrevUp)
        {
            nSel = (nSel == 0u) ? (nDiscCount - 1u) : (nSel - 1u);
            bDirty = TRUE;
        }
        else if (bDown && !bPrevDown)
        {
            nSel = (nSel + 1u) % nDiscCount;
            bDirty = TRUE;
        }
        else if (bConf && !bPrevConf)
        {
            nResult = (int) nSel;
            bDone = TRUE;
        }
        else if (bBack && !bPrevBack)
        {
            nResult = -1;
            bDone = TRUE;
        }

        bPrevUp = bUp;
        bPrevDown = bDown;
        bPrevConf = bConf;
        bPrevBack = bBack;
        m_bEscapePressed = FALSE;

        if (m_pTimer != 0)
            m_pTimer->MsDelay(8);
    }

    return nResult;
}

// Returns selected item index (0..2) or 0xFF if dismissed with B/ESC.
unsigned CRetroHost::RunOverlayMenu(
    unsigned nMenuType,
    TRetroTickCallback pTickCallback,
    void *pTickContext)
{
#ifdef ARM_ALLOW_MULTI_CORE
    if (m_pVideoWorker != 0 && m_pVideoWorker->IsRunning())
        m_pVideoWorker->Flush();
#endif

    CDisplay *pDisplay = (m_pGraphics != 0) ? m_pGraphics->GetDisplay() : 0;
    CBcmFrameBuffer *pFB = (CBcmFrameBuffer *) pDisplay;
    if (pFB == 0)
        return 0xFFu;

    u8 *pFBBase = (u8 *) (uintptr) pFB->GetBuffer();
    unsigned nDstW = pFB->GetWidth();
    unsigned nDstH = pFB->GetHeight();
    unsigned nPitch = pFB->GetPitch();
    if (pFBBase == 0 || nDstW == 0 || nDstH == 0 || nPitch == 0)
        return 0xFFu;

    // Always draw the overlay onto the page currently scanned out by HDMI.
    unsigned nVisPage = (m_nFBPage + m_nVPageCount - 1u) % m_nVPageCount;
#ifdef ARM_ALLOW_MULTI_CORE
    if (m_pVideoWorker != 0 && m_pVideoWorker->IsRunning())
    {
        unsigned nWP = m_pVideoWorker->GetVisiblePage();
        if (nWP < m_nVPageCount)
            nVisPage = nWP;
    }
#endif
    u8 *pPageBase = pFBBase + nVisPage * nDstH * nPitch;

    boolean bPrevMuted = (m_pAudio != 0) ? m_pAudio->IsMuted() : FALSE;
    if (m_pAudio != 0)
        m_pAudio->SetMuted(TRUE);

    static const char *s_ServiceItems[3] = { "DIP SWITCHES", "SERVICE MENU", "RESUME" };
    char SwapLabel[32];
    const char *s_PauseItems[4];
    unsigned nItemCount = 3u;
    int nSwapIdx = -1;
    int nResetIdx = 1;
    int nQuitIdx = 2;

    boolean bHasMultiDisc = (nMenuType == 1u)
        && (s_DiskCtrl.set_eject_state != 0)
        && (s_DiskCtrl.get_num_images != 0)
        && (s_DiskCtrl.get_image_index != 0)
        && (s_DiskCtrl.set_image_index != 0)
        && (s_DiskCtrl.get_num_images() > 1u);

    if (nMenuType == 1u)
    {
        s_PauseItems[0] = "RESUME";
        s_PauseItems[1] = "RESET";
        if (bHasMultiDisc)
        {
            unsigned nCur = s_DiskCtrl.get_image_index() + 1u;
            unsigned nTot = s_DiskCtrl.get_num_images();
            snprintf(SwapLabel, sizeof(SwapLabel), "SWAP DISC (%u/%u)", nCur, nTot);
            s_PauseItems[2] = SwapLabel;
            s_PauseItems[3] = "QUIT";
            nSwapIdx = 2;
            nQuitIdx = 3;
            nItemCount = 4u;
        }
        else
        {
            s_PauseItems[2] = "QUIT";
        }
    }
    const char *pTitle = (nMenuType == 1u) ? "GAME PAUSED" : "SERVICE MENU";
    const char * const *ppItems = (nMenuType == 1u) ? s_PauseItems : s_ServiceItems;

    char StatusBuf[64];
    const char *pStatusLine = 0;
    boolean bStatusHighlight = FALSE;
    if (nMenuType == 1u)
    {
        CCPUThrottle *pCPU = CCPUThrottle::Get();
        if (pCPU != 0)
        {
#ifdef ARM_ALLOW_MULTI_CORE
            CVideoWorker::LockMailbox();
#endif
            unsigned nTemp = pCPU->GetTemperature();
            unsigned nMHz = pCPU->GetClockRate() / 1000000u;
            unsigned nMaxMHz = pCPU->GetMaxClockRate() / 1000000u;
#ifdef ARM_ALLOW_MULTI_CORE
            CVideoWorker::UnlockMailbox();
#endif
            CString Str;
            Str.Format(
                "%uC %uMHz %uFPS C:%u/%u B:%u/%u",
                nTemp,
                nMHz,
                m_nCurrentFps,
                (m_nAvgCoreUs + 500u) / 1000u,
                (m_nPeakCoreUs + 500u) / 1000u,
                (m_nAvgBlitUs + 500u) / 1000u,
                (m_nPeakBlitUs + 500u) / 1000u);
            strncpy(StatusBuf, (const char *) Str, sizeof(StatusBuf) - 1);
            StatusBuf[sizeof(StatusBuf) - 1] = '\0';
            pStatusLine = StatusBuf;
            bStatusHighlight = (nTemp >= 75u) || (nMaxMHz > 100u && nMHz + 50u < nMaxMHz);
        }
    }

    unsigned nSel = 0;
    boolean bDirty = TRUE;
    boolean bDone = FALSE;
    unsigned nResult = 0xFFu;

    // Snapshot currently held controls so only NEW presses act in the overlay.
    u16 PrevDir = m_PadState[0] | m_AxisPadState[0] | m_KeyPadState;
    boolean bPrevUp   = (PrevDir & (u16) (1u << RETRO_DEVICE_ID_JOYPAD_UP)) != 0;
    boolean bPrevDown = (PrevDir & (u16) (1u << RETRO_DEVICE_ID_JOYPAD_DOWN)) != 0;
    boolean bPrevConf = m_bRawConfirmDown || m_bKeyConfirmDown;
    boolean bPrevBack = m_bRawBackDown || m_bEscapePressed;
    m_bEscapePressed = FALSE;

    // Dim the paused game frame ONCE with a soft deep-blue tint so the modal pops cleanly.
    UIRawDimBackdrop(pPageBase, nPitch, nDstW, nDstH, UILogicalToRGB565(COLOR2D(0, 18, 48)), 9u);

    // Snapshot the dimmed card bounding box into RAM so every selection change
    // renders offscreen and blits atomically on VBlank (zero flicker & zero shadow buildup).
    boolean bLarge = (nDstW >= 900 && nDstH >= 520);
    unsigned nRowH = bLarge ? 52u : 34u;
    unsigned nGap = bLarge ? 12u : 8u;
    unsigned nCardW = bLarge ? 460u : 310u;
    if (nCardW > nDstW - 40u) nCardW = nDstW - 40u;
    unsigned nTitleH = bLarge ? 66u : 44u;
    unsigned nStatusH = (pStatusLine != 0 && pStatusLine[0] != '\0') ? 26u : 0u;
    unsigned nFooterH = bLarge ? 44u : 32u;
    unsigned nCardH = nTitleH + 16u + nItemCount * nRowH + (nItemCount - 1u) * nGap + 16u + nStatusH + nFooterH;
    unsigned nCardX = (nDstW - nCardW) / 2u;
    unsigned nCardY = (nDstH - nCardH) / 2u;

    unsigned nBoxX = (nCardX >= 6u) ? (nCardX - 6u) : 0u;
    unsigned nBoxY = (nCardY >= 6u) ? (nCardY - 6u) : 0u;
    unsigned nBoxW = nCardW + 16u;
    unsigned nBoxH = nCardH + 16u;
    if (nBoxX + nBoxW > nDstW) nBoxW = nDstW - nBoxX;
    if (nBoxY + nBoxH > nDstH) nBoxH = nDstH - nBoxY;
    boolean bOffscreen = (nBoxW <= OVERLAY_MAX_W && nBoxH <= OVERLAY_MAX_H);
    if (bOffscreen)
    {
        for (unsigned ry = 0; ry < nBoxH; ry++)
        {
            memcpy(s_OverlayBgBuf + ry * nBoxW,
                   pPageBase + (nBoxY + ry) * nPitch + nBoxX * 2u,
                   nBoxW * 2u);
        }
    }

    while (!bDone && !m_bExitRequested)
    {
        if (bDirty)
        {
            if (bOffscreen)
            {
                // Draw cleanly on RAM scratch buffer centered inside the box.
                memcpy(s_OverlayWorkBuf, s_OverlayBgBuf, nBoxW * nBoxH * 2u);
                DrawOverlayCard((u8 *) s_OverlayWorkBuf, nBoxW * 2u, nBoxW, nBoxH,
                                pTitle, ppItems, nItemCount, nSel, pStatusLine, bStatusHighlight,
                                bLarge, nCardW, nCardX - nBoxX, nCardY - nBoxY);
#ifdef ARM_ALLOW_MULTI_CORE
                CVideoWorker::LockMailbox();
#endif
                pFB->WaitForVerticalSync();
#ifdef ARM_ALLOW_MULTI_CORE
                CVideoWorker::UnlockMailbox();
#endif
                for (unsigned ry = 0; ry < nBoxH; ry++)
                {
                    memcpy(pPageBase + (nBoxY + ry) * nPitch + nBoxX * 2u,
                           s_OverlayWorkBuf + ry * nBoxW,
                           nBoxW * 2u);
                }
            }
            else
            {
                DrawOverlayCard(pPageBase, nPitch, nDstW, nDstH, pTitle, ppItems, nItemCount, nSel, pStatusLine, bStatusHighlight);
            }
            bDirty = FALSE;
        }

        if (pTickCallback != 0)
            pTickCallback(pTickContext);

        u16 Dir = m_PadState[0] | m_AxisPadState[0] | m_KeyPadState;
        boolean bUp   = (Dir & (u16) (1u << RETRO_DEVICE_ID_JOYPAD_UP)) != 0;
        boolean bDown = (Dir & (u16) (1u << RETRO_DEVICE_ID_JOYPAD_DOWN)) != 0;
        boolean bConf = m_bRawConfirmDown || m_bKeyConfirmDown;
        boolean bBack = m_bRawBackDown || m_bEscapePressed;

        if (bUp && !bPrevUp)
        {
            nSel = (nSel == 0u) ? (nItemCount - 1u) : (nSel - 1u);
            bDirty = TRUE;
        }
        else if (bDown && !bPrevDown)
        {
            nSel = (nSel + 1u) % nItemCount;
            bDirty = TRUE;
        }
        else if (bConf && !bPrevConf)
        {
            if (bHasMultiDisc && (int) nSel == nSwapIdx)
            {
                unsigned nTot = s_DiskCtrl.get_num_images();
                unsigned nNext = (s_DiskCtrl.get_image_index() + 1u) % nTot;
                s_DiskCtrl.set_eject_state(1);
                s_DiskCtrl.set_image_index(nNext);
                s_DiskCtrl.set_eject_state(0);
                snprintf(SwapLabel, sizeof(SwapLabel), "SWAP DISC (%u/%u)", nNext + 1u, nTot);
                bDirty = TRUE;
            }
            else if (nMenuType == 1u)
            {
                if ((int) nSel == 0) nResult = 0u;
                else if ((int) nSel == nResetIdx) nResult = 1u;
                else if ((int) nSel == nQuitIdx) nResult = 2u;
                else nResult = 0xFFu;
                bDone = TRUE;
            }
            else
            {
                nResult = nSel;
                bDone = TRUE;
            }
        }
        else if (bBack && !bPrevBack)
        {
            nResult = 0xFFu;
            bDone = TRUE;
        }

        bPrevUp = bUp;
        bPrevDown = bDown;
        bPrevConf = bConf;
        bPrevBack = bBack;
        m_bEscapePressed = FALSE;

        if (m_pTimer != 0)
            m_pTimer->MsDelay(8);
    }

    if (m_pAudio != 0)
        m_pAudio->SetMuted(bPrevMuted);

    // Remember whether START/SELECT are still physically held so we don't
    // immediately re-open the overlay on resume.
    boolean bStillStart = IsStartPressed();
    boolean bStillSelect = IsSelectPressed();

    // Clear active gameplay inputs so closing the overlay never triggers a coin/punch.
    for (unsigned i = 0; i < RETRO_MAX_PORTS; i++)
    {
        m_PadState[i] = 0;
        m_AxisPadState[i] = 0;
    }
    m_KeyPadState = 0;
    m_bRawConfirmDown = FALSE;
    m_bRawBackDown = FALSE;
    m_bKeyConfirmDown = FALSE;
    m_bEscapePressed = FALSE;
    m_bWaitStartRelease = bStillStart;
    m_bWaitSelectRelease = bStillSelect;
    m_bNeedClearBothPages = TRUE;

    return nResult;
}

boolean CRetroHost::UpdateExitHold(unsigned nNowTicks)
{
    (void) nNowTicks;
    return FALSE;
}

static void SetBit(u16 *pMask, unsigned nBit, boolean bDown)
{
    u16 Bit = (u16) (1u << nBit);
    if (bDown)
        *pMask |= Bit;
    else
        *pMask &= (u16) ~Bit;
}

void CRetroHost::SetSwapRB(boolean bSwapRB)
{
    m_bSwapRB = bSwapRB;
}

boolean CRetroHost::GetSwapRB(void) const
{
    return m_bSwapRB;
}

void CRetroHost::SetVideoFilter(TVideoFilter Filter)
{
    if (Filter < VideoFilterCount)
        m_VideoFilter = Filter;
}

TVideoFilter CRetroHost::GetVideoFilter(void) const
{
    return m_VideoFilter;
}

const char *CRetroHost::GetVideoFilterName(void) const
{
    switch (m_VideoFilter)
    {
    case VideoFilterNearest:       return "Raw";
    case VideoFilterBilinear:      return "Smooth";
    case VideoFilterSharpBilinear: return "Sharp";
    case VideoFilterCRT:           return "CRT";
    default:                       return "Raw";
    }
}

void CRetroHost::SetPadMap(unsigned nPort, const unsigned pMap[ARCADE_PAD_MAP_COUNT])
{
    if (nPort >= RETRO_MAX_PORTS || pMap == 0)
        return;
    for (unsigned i = 0; i < ARCADE_PAD_MAP_COUNT; i++)
        m_PadMap[nPort][i] = pMap[i];
}

const unsigned *CRetroHost::GetPadMap(unsigned nPort) const
{
    if (nPort >= RETRO_MAX_PORTS)
        return 0;
    return m_PadMap[nPort];
}

void CRetroHost::ResetPadMaps(void)
{
    for (unsigned p = 0; p < RETRO_MAX_PORTS; p++)
        CConfigManager::SetDefaultPadMap(m_PadMap[p]);
}

void CRetroHost::SetFrameTimer(CUserTimer *pFrameTimer)
{
    m_pFrameTimer = pFrameTimer;
}

void CRetroHost::SetPadStyle(TPadGlyphStyle Style)
{
    m_PadStyle = Style;
}

void CRetroHost::SleepUntilUs(unsigned nTargetTicks)
{
    if (m_pTimer == 0)
        return;

    int nRem = (int) (nTargetTicks - m_pTimer->GetClockTicks());
    if (nRem > 0 && nRem <= 50000)
        m_pTimer->SimpleusDelay((unsigned) nRem);
}

#ifdef ARM_ALLOW_MULTI_CORE
void CRetroHost::SetVideoWorker(CVideoWorker *pWorker)
{
    m_pVideoWorker = pWorker;
}
#endif

void CRetroHost::SetPortIsKnownGamePad(unsigned nPort, boolean bIsKnown)
{
    if (nPort < RETRO_MAX_PORTS)
        m_bPortKnownGamePad[nPort] = bIsKnown;
}

void CRetroHost::HandleInputEvent(const TInputEvent *pEvent)
{
    if (pEvent == 0)
        return;

    if (pEvent->type == InputDeviceDisconnected)
    {
        if (pEvent->device >= 1 && pEvent->device <= RETRO_MAX_PORTS)
        {
            unsigned nPort = pEvent->device - 1;
            m_bPortKnownGamePad[nPort] = FALSE;
            m_PadState[nPort] = 0;
            m_AxisPadState[nPort] = 0;
            m_AxisDirX[nPort] = 0;
            m_AxisDirY[nPort] = 0;
        }
        return;
    }

    if (pEvent->type == InputKeyDown || pEvent->type == InputKeyUp)
    {
        boolean bDown = (pEvent->type == InputKeyDown);
        switch (pEvent->code)
        {
        case 0x52: // Arrow Up
        case 0x1A: // W
            SetBit(&m_KeyPadState, RETRO_DEVICE_ID_JOYPAD_UP, bDown);
            break;
        case 0x51: // Arrow Down
        case 0x16: // S
            SetBit(&m_KeyPadState, RETRO_DEVICE_ID_JOYPAD_DOWN, bDown);
            break;
        case 0x50: // Arrow Left
        case 0x04: // A
            SetBit(&m_KeyPadState, RETRO_DEVICE_ID_JOYPAD_LEFT, bDown);
            break;
        case 0x4F: // Arrow Right
        case 0x07: // D
            SetBit(&m_KeyPadState, RETRO_DEVICE_ID_JOYPAD_RIGHT, bDown);
            break;
        case 0x1D: // Z
        case 0x2C: // Space
            SetBit(&m_KeyPadState, RETRO_DEVICE_ID_JOYPAD_B, bDown);
            break;
        case 0x1B: // X
            SetBit(&m_KeyPadState, RETRO_DEVICE_ID_JOYPAD_A, bDown);
            break;
        case 0x28: // Enter
            m_bKeyConfirmDown = bDown;
            SetBit(&m_KeyPadState, RETRO_DEVICE_ID_JOYPAD_START, bDown);
            break;
        case 0x13: // P
            SetBit(&m_KeyPadState, RETRO_DEVICE_ID_JOYPAD_START, bDown);
            break;
        case 0x2B: // Tab
        case 0x06: // C (Coin)
            SetBit(&m_KeyPadState, RETRO_DEVICE_ID_JOYPAD_SELECT, bDown);
            break;
        case 0x29: // Escape
            m_bEscapePressed = bDown;
            break;
        default:
            break;
        }
        return;
    }

    if (pEvent->device < 1 || pEvent->device > RETRO_MAX_PORTS)
        return;

    unsigned nPort = pEvent->device - 1;

    if (pEvent->type == InputHat)
    {
        SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_UP, FALSE);
        SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_DOWN, FALSE);
        SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_LEFT, FALSE);
        SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_RIGHT, FALSE);

        switch (pEvent->value)
        {
        case 0: SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_UP, TRUE); break;
        case 1:
            SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_UP, TRUE);
            SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_RIGHT, TRUE);
            break;
        case 2: SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_RIGHT, TRUE); break;
        case 3:
            SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_DOWN, TRUE);
            SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_RIGHT, TRUE);
            break;
        case 4: SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_DOWN, TRUE); break;
        case 5:
            SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_DOWN, TRUE);
            SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_LEFT, TRUE);
            break;
        case 6: SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_LEFT, TRUE); break;
        case 7:
            SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_UP, TRUE);
            SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_LEFT, TRUE);
            break;
        default: break;
        }
        return;
    }

    if (pEvent->type == InputButtonDown || pEvent->type == InputButtonUp)
    {
        boolean bDown = (pEvent->type == InputButtonDown);
        unsigned Btn = pEvent->code;

        if (bDown)
            m_nLastRawButton = Btn;

        boolean bA, bB, bX, bY, bL1, bR1, bL2, bR2, bSel, bSta;
        if (m_bPortKnownGamePad[nPort])
        {
            if (Btn == GamePadButtonUp)    SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_UP, bDown);
            if (Btn == GamePadButtonDown)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_DOWN, bDown);
            if (Btn == GamePadButtonLeft)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_LEFT, bDown);
            if (Btn == GamePadButtonRight) SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_RIGHT, bDown);

            bA   = (Btn == GamePadButtonA);
            bB   = (Btn == GamePadButtonB);
            bX   = (Btn == GamePadButtonX);
            bY   = (Btn == GamePadButtonY);
            bL1  = (Btn == GamePadButtonLB);
            bR1  = (Btn == GamePadButtonRB);
            bL2  = (Btn == GamePadButtonLT);
            bR2  = (Btn == GamePadButtonRT);
            bSel = (Btn == GamePadButtonSelect);
            bSta = (Btn == GamePadButtonStart);
        }
        else
        {
            const unsigned *pM = m_PadMap[nPort];
            bA   = (Btn == pM[PadMapA]);
            bB   = (Btn == pM[PadMapB]);
            bX   = (Btn == pM[PadMapX]);
            bY   = (Btn == pM[PadMapY]);
            bL1  = (Btn == pM[PadMapL1]);
            bR1  = (Btn == pM[PadMapR1]);
            bL2  = (Btn == pM[PadMapL2]);
            bR2  = (Btn == pM[PadMapR2]);
            bSel = (Btn == pM[PadMapSelect]);
            bSta = (Btn == pM[PadMapStart]);
        }

        if (nPort == 0)
        {
            if (bA) m_bRawConfirmDown = bDown;
            if (bB) m_bRawBackDown = bDown;
        }

        // Unified ArcadeOS standard mapping on top of mame2003-plus PAD_CLASSIC
        // (JOYPAD_B=BTN1, JOYPAD_A=BTN2, JOYPAD_Y=BTN3, JOYPAD_X=BTN4, L=BTN5, R=BTN6):
        //  - Capcom 6-btn fighters (bFight6): X/Y/L1 = LP/MP/HP, A/B/R1 = LK/MK/HK
        //  - MK / KOF / all others:           A/B = LP/LK, X/Y = HP/HK, L1 = Block, R1 = Run
        if (m_bFight6)
        {
            if (bX)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_B, bDown); // BTN1 (LP)
            if (bY)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_A, bDown); // BTN2 (MP)
            if (bL1) SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_Y, bDown); // BTN3 (HP)
            if (bA)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_X, bDown); // BTN4 (LK)
            if (bB)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_L, bDown); // BTN5 (MK)
            if (bR1) SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_R, bDown); // BTN6 (HK)
        }
        else
        {
            if (bA)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_B, bDown); // BTN1 (LP)
            if (bB)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_A, bDown); // BTN2 (LK)
            if (bX)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_Y, bDown); // BTN3 (HP)
            if (bY)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_X, bDown); // BTN4 (HK)
            if (bL1) SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_L, bDown); // BTN5 (Block)
            if (bR1) SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_R, bDown); // BTN6 (Run)
        }
        if (bL2)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_L2, bDown);
        if (bR2)  SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_R2, bDown);
        if (bSel) SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_SELECT, bDown);
        if (bSta) SetBit(&m_PadState[nPort], RETRO_DEVICE_ID_JOYPAD_START, bDown);
        return;
    }

    if (pEvent->type == InputAxis && (pEvent->code == 0 || pEvent->code == 1))
    {
        int nMin = GAMEPAD_AXIS_DEFAULT_MINIMUM;
        int nMax = GAMEPAD_AXIS_DEFAULT_MAXIMUM;

        if (m_pInput != 0)
            m_pInput->GetGamePadAxisBounds(pEvent->device, pEvent->code, &nMin, &nMax);

        if (nMax <= nMin)
            return;

        int nCenter = (nMin + nMax) / 2;
        int nHalfSpan = (nMax - nMin) / 2;
        if (nHalfSpan <= 0)
            return;

        int nDelta = pEvent->value - nCenter;
        int nThreshold = (nHalfSpan * 50) / 100;
        int nDir = 0;
        if (nDelta >= nThreshold) nDir = 1;
        else if (nDelta <= -nThreshold) nDir = -1;

        if (pEvent->code == 0)
        {
            m_AxisDirX[nPort] = nDir;
            SetBit(&m_AxisPadState[nPort], RETRO_DEVICE_ID_JOYPAD_LEFT, nDir < 0);
            SetBit(&m_AxisPadState[nPort], RETRO_DEVICE_ID_JOYPAD_RIGHT, nDir > 0);
        }
        else
        {
            m_AxisDirY[nPort] = nDir;
            SetBit(&m_AxisPadState[nPort], RETRO_DEVICE_ID_JOYPAD_UP, nDir < 0);
            SetBit(&m_AxisPadState[nPort], RETRO_DEVICE_ID_JOYPAD_DOWN, nDir > 0);
        }
    }
}

void CRetroHost::LogCallback(enum retro_log_level level, const char *fmt, ...)
{
    if (level < RETRO_LOG_INFO || s_pInstance == 0 || s_pInstance->m_pLogger == 0 || fmt == 0)
        return;

    TLogSeverity Severity = LogNotice;
    switch (level)
    {
    case RETRO_LOG_DEBUG: Severity = LogDebug; break;
    case RETRO_LOG_WARN:  Severity = LogWarning; break;
    case RETRO_LOG_ERROR: Severity = LogError; break;
    default:              Severity = LogNotice; break;
    }

    CString Msg;
    va_list Args;
    va_start(Args, fmt);
    Msg.FormatV(fmt, Args);
    va_end(Args);

    s_pInstance->m_pLogger->Write(FromRetro, Severity, "%s", (const char *) Msg);
}

int CRetroHost::EnvCallback(unsigned cmd, void *data)
{
    if (s_pInstance == 0)
        return 0;

    switch (cmd)
    {
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        if (data != 0)
            *((int *) data) = 1;
        return 1;

    case RETRO_ENVIRONMENT_GET_OVERSCAN:
        if (data != 0)
            *((int *) data) = 0;
        return 1;

    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        if (data == 0)
            return 0;
        {
            enum retro_pixel_format Fmt = *((enum retro_pixel_format *) data);
            if (Fmt == RETRO_PIXEL_FORMAT_RGB565
                || Fmt == RETRO_PIXEL_FORMAT_0RGB1555
                || Fmt == RETRO_PIXEL_FORMAT_XRGB8888)
            {
                s_pInstance->m_PixelFormat = Fmt;
                return 1;
            }
            return 0;
        }

    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        if (data != 0)
            *((const char **) data) = "SD:/bios";
        return 1;

    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        if (data != 0)
            *((const char **) data) = "SD:/saves";
        return 1;

    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        if (data != 0)
        {
            struct retro_log_callback *pCb = (struct retro_log_callback *) data;
            pCb->log = LogCallback;
            return 1;
        }
        return 0;

    case RETRO_ENVIRONMENT_SET_VARIABLES:
        return 1;

    case RETRO_ENVIRONMENT_GET_VARIABLE:
        if (data != 0)
        {
            struct retro_variable *pVar = (struct retro_variable *) data;
            if (pVar->key != 0)
            {
                if (strcmp(pVar->key, "mame2003-plus_sample_rate") == 0)
                {
                    pVar->value = "48000";
                    return 1;
                }
                if (strcmp(pVar->key, "mame2003-plus_skip_disclaimer") == 0
                    || strcmp(pVar->key, "mame2003-plus_skip_warnings") == 0
                    || strcmp(pVar->key, "mame2003-plus_core_sys_subfolder") == 0
                    || strcmp(pVar->key, "mame2003-plus_core_save_subfolder") == 0)
                {
                    pVar->value = "enabled";
                    return 1;
                }
                if (strcmp(pVar->key, "mame2003-plus_autosave_hiscore") == 0)
                {
                    pVar->value = "default";
                    return 1;
                }
                if (strcmp(pVar->key, "mame2003-plus_input_interface") == 0)
                {
                    pVar->value = "simultaneous";
                    return 1;
                }
                if (strcmp(pVar->key, "picodrive_aspect") == 0)
                {
                    pVar->value = "4/3";
                    return 1;
                }
                if (strcmp(pVar->key, "pcsx_rearmed_memcard1") == 0)
                {
                    pVar->value = "libretro";
                    return 1;
                }
                if (strcmp(pVar->key, "pcsx_rearmed_memcard2") == 0)
                {
                    pVar->value = "shared";
                    return 1;
                }
                if (strcmp(pVar->key, "parallel-n64-angrylion-vioverlay") == 0)
                {
                    pVar->value = "Unfiltered";
                    return 1;
                }
                if (strcmp(pVar->key, "parallel-n64-dithering") == 0)
                {
                    pVar->value = "disabled";
                    return 1;
                }
                if (strcmp(pVar->key, "mame2003-plus_brightness") == 0
                    || strcmp(pVar->key, "mame2003-plus_gamma") == 0)
                {
                    pVar->value = "1.0";
                    return 1;
                }
            }
        }
        return 0;

    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        if (data != 0)
            *((int *) data) = 0;
        return 1;

    case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
        return 1;

    case RETRO_ENVIRONMENT_SET_GEOMETRY:
        if (data != 0)
            s_pInstance->m_AVInfo.geometry = *((const struct retro_game_geometry *) data);
        return 1;

    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
        if (data != 0)
        {
            s_pInstance->m_AVInfo = *((const struct retro_system_av_info *) data);
            UpdateAudioResamplerRate(s_pInstance->m_AVInfo.timing.sample_rate);
        }
        return 1;

    case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
        if (data != 0)
            s_DiskCtrl = *((const struct retro_disk_control_callback *) data);
        return 1;

    case RETRO_ENVIRONMENT_SHUTDOWN:
        s_pInstance->m_bExitRequested = TRUE;
        return 1;

    default:
        return 0;
    }
}

void CRetroHost::ConvertAndBlitFrame(
    const void *pData,
    unsigned nWidth,
    unsigned nHeight,
    size_t nPitchBytes)
{
    if (m_pGraphics == 0 || pData == 0 || nWidth == 0 || nHeight == 0)
        return;

    CBcmFrameBuffer *pFB = (CBcmFrameBuffer *) m_pGraphics->GetDisplay();
    if (pFB == 0)
        return;

    unsigned nDstW = pFB->GetWidth();
    unsigned nDstH = pFB->GetHeight();
    unsigned nPitch = pFB->GetPitch();
    u8 *pFBBase = (u8 *) (uintptr) pFB->GetBuffer();
    if (pFBBase == 0 || nPitch == 0)
        return;

    if (nWidth != m_nLastWidth || nHeight != m_nLastHeight)
    {
        m_bNeedClearBothPages = TRUE;
        m_nLastWidth = nWidth;
        m_nLastHeight = nHeight;
        s_BlitCache.nSrcW = 0;

        if (m_pLogger != 0)
        {
            m_pLogger->Write(
                FromRetro,
                LogNotice,
                "Video: %ux%u fmt=%u pitch=%u -> %ux%u (4:3)",
                nWidth,
                nHeight,
                (unsigned) m_PixelFormat,
                (unsigned) nPitchBytes,
                nDstW,
                nDstH);
        }
    }

    // Hold START for 3s still exits silently without drawing an overlay bar.
    boolean bDrawExit = FALSE;
    boolean bClearTop = FALSE;

    // Use the exact per-game display aspect ratio reported by mame2003-plus
    // (e.g. 3:4 for vertical games like Pac-Man, 4:3 for standard horizontal).
    unsigned nAspectNum = 4u;
    unsigned nAspectDen = 3u;
    float fAR = m_AVInfo.geometry.aspect_ratio;
    if (fAR > 0.1f && fAR < 10.0f)
    {
        nAspectNum = (unsigned) (fAR * 1000.0f + 0.5f);
        nAspectDen = 1000u;
    }

#ifdef ARM_ALLOW_MULTI_CORE
    if (m_pVideoWorker != 0 && m_pVideoWorker->IsRunning())
    {
        unsigned nCopyW = (nWidth <= VIDEO_STAGE_MAX_W) ? nWidth : VIDEO_STAGE_MAX_W;
        unsigned nCopyH = (nHeight <= VIDEO_STAGE_MAX_H) ? nHeight : VIDEO_STAGE_MAX_H;
        u16 *pStage = m_pVideoWorker->BeginFrameBuffer();

        if (m_PixelFormat == RETRO_PIXEL_FORMAT_RGB565)
        {
            size_t nRowBytes = nCopyW * sizeof(u16);
            if (nPitchBytes == nRowBytes)
            {
                memcpy(pStage, pData, nRowBytes * nCopyH);
            }
            else
            {
                for (unsigned y = 0; y < nCopyH; y++)
                {
                    memcpy(
                        pStage + y * nCopyW,
                        (const u8 *) pData + y * nPitchBytes,
                        nRowBytes);
                }
            }
        }
        else if (m_PixelFormat == RETRO_PIXEL_FORMAT_0RGB1555)
        {
            for (unsigned y = 0; y < nCopyH; y++)
            {
                const u16 *pSrcRow = (const u16 *) ((const u8 *) pData + y * nPitchBytes);
                u16 *pOutRow = pStage + y * nCopyW;
                for (unsigned x = 0; x < nCopyW; x++)
                {
                    u16 p = pSrcRow[x];
                    u16 r = (u16) ((p >> 10) & 0x1Fu);
                    u16 g = (u16) ((p >> 5) & 0x1Fu);
                    u16 b = (u16) (p & 0x1Fu);
                    pOutRow[x] = (u16) ((r << 11) | (g << 6) | ((g & 1u) << 5) | b);
                }
            }
        }
        else
        {
            for (unsigned y = 0; y < nCopyH; y++)
            {
                const u32 *pSrcRow = (const u32 *) ((const u8 *) pData + y * nPitchBytes);
                u16 *pOutRow = pStage + y * nCopyW;
                for (unsigned x = 0; x < nCopyW; x++)
                {
                    u32 p = pSrcRow[x];
                    u16 r = (u16) ((p >> 19) & 0x1Fu);
                    u16 g = (u16) ((p >> 10) & 0x3Fu);
                    u16 b = (u16) ((p >> 3) & 0x1Fu);
                    pOutRow[x] = (u16) ((r << 11) | (g << 5) | b);
                }
            }
        }

        TVideoJob Job;
        Job.pFB = pFB;
        Job.pFBBase = pFBBase;
        Job.nDstW = nDstW;
        Job.nDstH = nDstH;
        Job.nDstPitch = nPitch;
        Job.nFBPage = m_nFBPage;
        Job.nVPageCount = m_nVPageCount;
        Job.bClearBothPages = m_bNeedClearBothPages;
        Job.bClearTopStrip = bClearTop;
        Job.nSrcW = nCopyW;
        Job.nSrcH = nCopyH;
        Job.nAspectNum = nAspectNum;
        Job.nAspectDen = nAspectDen;
        Job.nFilter = (unsigned) m_VideoFilter;
        Job.bSwapRB = m_bSwapRB;
        Job.bDrawExitBar = bDrawExit;
        Job.nStartHoldMs = m_nStartHoldMs;

        m_bNeedClearBothPages = FALSE;
        m_bExitBarWasDrawn = bDrawExit;
        m_nFBPage = (m_nFBPage + 1u) % m_nVPageCount;

        m_pVideoWorker->SubmitFrame(Job);
        m_nLastBlitUs = m_pVideoWorker->GetLastBlitUs();
        return;
    }
#endif

    // Single-core fallback path.
    if (m_bNeedClearBothPages)
    {
        memset(pFBBase, 0, nPitch * nDstH * m_nVPageCount);
        m_bNeedClearBothPages = FALSE;
    }

    // Use the exact per-game display aspect ratio reported by the core.
    BlitCachePrepare(&s_BlitCache, nWidth, nHeight, nDstW, nDstH, nAspectNum, nAspectDen, (unsigned) m_VideoFilter);

    u8 *pPageBase = pFBBase + m_nFBPage * nDstH * nPitch;
    unsigned nBlitStart = (m_pTimer != 0) ? m_pTimer->GetClockTicks() : 0;

    if (m_PixelFormat == RETRO_PIXEL_FORMAT_RGB565)
    {
        BlitRGB565Fast(
            pPageBase,
            nPitch,
            &s_BlitCache,
            s_RowBuf,
            s_HRow0,
            s_HRow1,
            (const u16 *) pData,
            (unsigned) (nPitchBytes / sizeof(u16)),
            m_bSwapRB);
    }
    else
    {
        unsigned nCopyW = (nWidth <= MAX_CONVERT_W) ? nWidth : MAX_CONVERT_W;
        unsigned nCopyH = (nHeight <= MAX_CONVERT_H) ? nHeight : MAX_CONVERT_H;

        if (m_PixelFormat == RETRO_PIXEL_FORMAT_0RGB1555)
        {
            for (unsigned y = 0; y < nCopyH; y++)
            {
                const u16 *pSrcRow = (const u16 *) ((const u8 *) pData + y * nPitchBytes);
                u16 *pOutRow = s_ConvertBuf + y * nCopyW;
                for (unsigned x = 0; x < nCopyW; x++)
                {
                    u16 p = pSrcRow[x];
                    u16 r = (u16) ((p >> 10) & 0x1Fu);
                    u16 g = (u16) ((p >> 5) & 0x1Fu);
                    u16 b = (u16) (p & 0x1Fu);
                    pOutRow[x] = (u16) ((r << 11) | (g << 6) | ((g & 1u) << 5) | b);
                }
            }
        }
        else
        {
            for (unsigned y = 0; y < nCopyH; y++)
            {
                const u32 *pSrcRow = (const u32 *) ((const u8 *) pData + y * nPitchBytes);
                u16 *pOutRow = s_ConvertBuf + y * nCopyW;
                for (unsigned x = 0; x < nCopyW; x++)
                {
                    u32 p = pSrcRow[x];
                    u16 r = (u16) ((p >> 19) & 0x1Fu);
                    u16 g = (u16) ((p >> 10) & 0x3Fu);
                    u16 b = (u16) ((p >> 3) & 0x1Fu);
                    pOutRow[x] = (u16) ((r << 11) | (g << 5) | b);
                }
            }
        }

        BlitCachePrepare(&s_BlitCache, nCopyW, nCopyH, nDstW, nDstH, nAspectNum, nAspectDen, (unsigned) m_VideoFilter);
        BlitRGB565Fast(
            pPageBase,
            nPitch,
            &s_BlitCache,
            s_RowBuf,
            s_HRow0,
            s_HRow1,
            s_ConvertBuf,
            nCopyW,
            m_bSwapRB);
    }

    if (m_pTimer != 0)
        m_nLastBlitUs = m_pTimer->GetClockTicks() - nBlitStart;

    if (bDrawExit)
    {
        DrawExitBarDirect(pPageBase, nPitch, nDstW);
        m_bExitBarWasDrawn = TRUE;
    }
    else if (bClearTop)
    {
        memset(pFBBase, 0, nPitch * 22u);
        memset(pFBBase + nDstH * nPitch, 0, nPitch * 22u);
        m_bExitBarWasDrawn = FALSE;
    }

    pFB->SetVirtualOffset(0, m_nFBPage * nDstH);
    pFB->WaitForVerticalSync();
    m_nFBPage = (m_nFBPage + 1u) % m_nVPageCount;
}

void CRetroHost::DrawExitBarDirect(u8 *pPageBase, unsigned nPitchBytes, unsigned nDstW)
{
    unsigned nBarW = (nDstW >= 400) ? 300u : (nDstW / 2u);
    unsigned nBarH = 12u;
    unsigned nBarX = (nDstW - nBarW) / 2u;
    unsigned nBarY = 6u;
    unsigned nFillW = (m_nStartHoldMs >= 3000u) ? nBarW : ((m_nStartHoldMs * nBarW) / 3000u);

    // Same MAME logo blue (#00ADEF) used across the menu UI (RGB565: 0x057D).
    const u16 ColBorder = 0x057Du;
    const u16 ColBg = 0x0086u;
    const u16 ColFill = 0x057Du;

    for (unsigned y = 0; y < nBarH; y++)
    {
        u16 *pRow = (u16 *) (pPageBase + (nBarY + y) * nPitchBytes) + nBarX;
        for (unsigned x = 0; x < nBarW; x++)
        {
            boolean bEdge = (y == 0 || y == nBarH - 1 || x == 0 || x == nBarW - 1);
            if (bEdge)
                pRow[x] = ColBorder;
            else
                pRow[x] = (x < nFillW) ? ColFill : ColBg;
        }
    }
}

void CRetroHost::VideoCallback(
    const void *data,
    unsigned width,
    unsigned height,
    size_t pitch)
{
    if (s_pInstance == 0)
        return;

    if (data != 0)
    {
        s_pInstance->ConvertAndBlitFrame(data, width, height, pitch);
        s_pInstance->m_bFrameSubmitted = TRUE;
    }
}

void CRetroHost::AudioSampleCallback(int16_t left, int16_t right)
{
    int16_t Frame[2] = { left, right };
    AudioBatchCallback(Frame, 1);
}

size_t CRetroHost::AudioBatchCallback(const int16_t *data, size_t frames)
{
    if (s_pInstance == 0 || s_pInstance->m_pAudio == 0 || data == 0 || frames == 0)
        return frames;

    u32 nStep = s_nAudioStep16;

    // Dynamic Rate Control (DRC): gently skew the resampler step by up to +-1.2%
    // to keep the audio DMA queue centered at 50%, preventing underruns/overruns.
    unsigned nQueueSize = s_pInstance->m_pAudio->GetQueueSizeFrames();
    if (nQueueSize > 0u)
    {
        unsigned nQueued = s_pInstance->m_pAudio->GetQueueFramesAvail();
        int nHalf = (int) (nQueueSize >> 1);
        int nDelta = (int) nQueued - nHalf;
        if (nDelta > nHalf) nDelta = nHalf;
        else if (nDelta < -nHalf) nDelta = -nHalf;
        // 786 / 65536 ~= 0.012 (+-1.2% max pitch adjustment)
        s32 nSkewQ16 = (s32) (((s64) nDelta * 786) / (nHalf > 0 ? nHalf : 1));
        nStep = (u32) (((u64) s_nAudioStep16 * (u64) (65536 + nSkewQ16)) >> 16);
        if (nStep == 0u)
            nStep = s_nAudioStep16;
    }

    // Fast path when core already outputs 48 kHz and queue is centered.
    if (nStep == 65536u && s_nAudioPhase16 == 0u)
    {
        unsigned nPushed = s_pInstance->m_pAudio->PushSamples(data, (unsigned) frames);
        s_pInstance->m_nAudioFramesTotal += nPushed;
        s_LastAudioL = data[(frames - 1u) * 2u];
        s_LastAudioR = data[(frames - 1u) * 2u + 1u];
        return frames;
    }

    u32 nPhase = s_nAudioPhase16;
    const u32 nInFrames = (u32) frames;
    unsigned nOut = 0;

    while ((nPhase >> 16) < nInFrames)
    {
        u32 nIdx = nPhase >> 16;
        // Use 15-bit fraction (0..32767) so (s1 - s0) * nFrac never overflows s32
        // even for full-scale -32768 -> +32767 swings (65535 * 32767 < INT32_MAX).
        s32 nFrac15 = (s32) ((nPhase & 0xFFFFu) >> 1);

        s32 s0L = (nIdx == 0u) ? (s32) s_LastAudioL : (s32) data[(nIdx - 1u) * 2u];
        s32 s0R = (nIdx == 0u) ? (s32) s_LastAudioR : (s32) data[(nIdx - 1u) * 2u + 1u];
        s32 s1L = (s32) data[nIdx * 2u];
        s32 s1R = (s32) data[nIdx * 2u + 1u];

        s_ResampBuf[nOut * 2u]      = (s16) (s0L + (((s1L - s0L) * nFrac15) >> 15));
        s_ResampBuf[nOut * 2u + 1u] = (s16) (s0R + (((s1R - s0R) * nFrac15) >> 15));
        nOut++;
        nPhase += nStep;

        if (nOut >= RESAMP_MAX_FRAMES)
        {
            s_pInstance->m_nAudioFramesTotal += s_pInstance->m_pAudio->PushSamples(s_ResampBuf, nOut);
            nOut = 0;
        }
    }

    if (nOut > 0)
        s_pInstance->m_nAudioFramesTotal += s_pInstance->m_pAudio->PushSamples(s_ResampBuf, nOut);

    s_nAudioPhase16 = nPhase - (nInFrames << 16);
    s_LastAudioL = data[(nInFrames - 1u) * 2u];
    s_LastAudioR = data[(nInFrames - 1u) * 2u + 1u];
    return frames;
}

void CRetroHost::InputPollCallback(void)
{
    // Live input is pushed via HandleInputEvent() before retro_run().
}

int16_t CRetroHost::InputStateCallback(
    unsigned port,
    unsigned device,
    unsigned index,
    unsigned id)
{
    (void) index;

    if (s_pInstance == 0)
        return 0;

    if (device == RETRO_DEVICE_KEYBOARD)
    {
        if (s_pInstance->m_nInjectFramesLeft > 0 && id == s_pInstance->m_nInjectKey)
            return 1;
        return 0;
    }

    if (device != RETRO_DEVICE_JOYPAD || port >= RETRO_MAX_PORTS)
        return 0;

    if (id >= 16)
        return 0;

    u16 Mask = s_pInstance->m_PadState[port] | s_pInstance->m_AxisPadState[port];
    if (port == 0)
        Mask |= s_pInstance->m_KeyPadState;

    return (Mask & (u16) (1u << id)) ? 1 : 0;
}

struct TRomMemSink
{
    u8 *pBuf;
    unsigned nCapacity;
    unsigned nOffset;
};

static boolean WriteRomBytesCallback(void *pContext, const BYTE *pData, unsigned nSize)
{
    TRomMemSink *pSink = (TRomMemSink *) pContext;
    if (pSink == 0 || pSink->pBuf == 0 || (nSize > 0 && pData == 0))
        return FALSE;
    if (nSize > pSink->nCapacity - pSink->nOffset)
        return FALSE;
    memcpy(pSink->pBuf + pSink->nOffset, pData, nSize);
    pSink->nOffset += nSize;
    return TRUE;
}

static boolean EndsWithZipNoCase(const char *pPath)
{
    if (pPath == 0)
        return FALSE;
    unsigned nLen = strlen(pPath);
    if (nLen < 4)
        return FALSE;
    const char *p = pPath + nLen - 4;
    if (p[0] != '.')
        return FALSE;
    char a = (p[1] >= 'A' && p[1] <= 'Z') ? (char) (p[1] + 32) : p[1];
    char b = (p[2] >= 'A' && p[2] <= 'Z') ? (char) (p[2] + 32) : p[2];
    char c = (p[3] >= 'A' && p[3] <= 'Z') ? (char) (p[3] + 32) : p[3];
    return a == 'z' && b == 'i' && c == 'p';
}

static TZipInventory s_RomZipInv;

static boolean LoadRomIntoMemory(
    const char *pGamePath,
    u8 **ppOutBuf,
    size_t *pOutSize,
    CLogger *pLogger,
    char *pErr,
    size_t nErrSize)
{
    if (ppOutBuf == 0 || pOutSize == 0 || pGamePath == 0 || pGamePath[0] == '\0')
    {
        if (pErr != 0 && nErrSize > 0) snprintf(pErr, nErrSize, "Invalid ROM path");
        return FALSE;
    }

    *ppOutBuf = 0;
    *pOutSize = 0;

    if (EndsWithZipNoCase(pGamePath))
    {
        s_RomZipInv.nFileCount = 0;
        s_RomZipInv.nEntryCount = 0;
        s_RomZipInv.bTruncated = FALSE;

        CZipReader Reader(pLogger);
        unsigned nEntries = 0;
        if (!Reader.Inspect(pGamePath, &nEntries, &s_RomZipInv, 0))
        {
            if (pErr != 0 && nErrSize > 0) snprintf(pErr, nErrSize, "ZIP inspect failed");
            return FALSE;
        }
        s_RomZipInv.nFileCount = 1;

        unsigned nPick = ZIP_INVENTORY_MAX_ENTRIES;
        for (unsigned i = 0; i < s_RomZipInv.nEntryCount; i++)
        {
            const TZipEntryRecord *pE = &s_RomZipInv.Entries[i];
            if (pE->nFileIndex != 0 || pE->bEncrypted || pE->UncompressedSize == 0)
                continue;
            unsigned nNameLen = strlen(pE->Name);
            if (nNameLen > 0 && pE->Name[nNameLen - 1] == '/')
                continue;
            if (pE->Method != 0 && pE->Method != 8)
                continue;
            nPick = i;
            break;
        }

        if (nPick >= s_RomZipInv.nEntryCount)
        {
            if (pErr != 0 && nErrSize > 0) snprintf(pErr, nErrSize, "No valid ROM in ZIP (%u entries)", nEntries);
            return FALSE;
        }

        unsigned nSize = (unsigned) s_RomZipInv.Entries[nPick].UncompressedSize;
        if (nSize > 32u * 1024u * 1024u)
        {
            if (pErr != 0 && nErrSize > 0) snprintf(pErr, nErrSize, "ROM too large: %u bytes", nSize);
            return FALSE;
        }

        u8 *pBuf = (u8 *) malloc(nSize);
        if (pBuf == 0)
        {
            if (pErr != 0 && nErrSize > 0) snprintf(pErr, nErrSize, "OOM ROM buf: %u bytes", nSize);
            return FALSE;
        }

        TRomMemSink Sink;
        Sink.pBuf = pBuf;
        Sink.nCapacity = nSize;
        Sink.nOffset = 0;

        if (!Reader.Extract(&s_RomZipInv, nPick, WriteRomBytesCallback, &Sink) || Sink.nOffset == 0)
        {
            free(pBuf);
            if (pErr != 0 && nErrSize > 0) snprintf(pErr, nErrSize, "ZIP extract failed (m=%u sz=%u)", (unsigned) s_RomZipInv.Entries[nPick].Method, nSize);
            return FALSE;
        }

        *ppOutBuf = pBuf;
        *pOutSize = Sink.nOffset;
        return TRUE;
    }

    FIL File;
    FRESULT fRes = f_open(&File, pGamePath, FA_READ);
    if (fRes != FR_OK)
    {
        if (pErr != 0 && nErrSize > 0) snprintf(pErr, nErrSize, "ROM f_open err %d", (int) fRes);
        return FALSE;
    }

    FSIZE_t nFSize = f_size(&File);
    if (nFSize == 0 || nFSize > 32u * 1024u * 1024u)
    {
        f_close(&File);
        if (pErr != 0 && nErrSize > 0) snprintf(pErr, nErrSize, "Bad ROM size: %u", (unsigned) nFSize);
        return FALSE;
    }

    u8 *pBuf = (u8 *) malloc((size_t) nFSize);
    if (pBuf == 0)
    {
        f_close(&File);
        if (pErr != 0 && nErrSize > 0) snprintf(pErr, nErrSize, "OOM ROM buf: %u", (unsigned) nFSize);
        return FALSE;
    }

    UINT nRead = 0;
    FRESULT Res = f_read(&File, pBuf, (UINT) nFSize, &nRead);
    f_close(&File);

    if (Res != FR_OK || nRead != (UINT) nFSize)
    {
        free(pBuf);
        if (pErr != 0 && nErrSize > 0) snprintf(pErr, nErrSize, "ROM f_read err %d (%u/%u)", (int) Res, (unsigned) nRead, (unsigned) nFSize);
        return FALSE;
    }

    *ppOutBuf = pBuf;
    *pOutSize = (size_t) nRead;
    return TRUE;
}

const char *CRetroHost::GetLastError(void) const
{
    return m_LastError;
}

boolean CRetroHost::RunCore(
    const retro_core_api *pCore,
    const char *pGamePath,
    TRetroTickCallback pTickCallback,
    void *pTickContext,
    TRetroSessionStats *pOutStats)
{
    if (pCore == 0 || m_pGraphics == 0 || m_pTimer == 0)
        return FALSE;

    s_pInstance = this;
    m_bExitRequested = FALSE;
    m_bFrameSubmitted = FALSE;
    m_nFBPage = 0;
    m_nVPageCount = 2;
    {
        CBcmFrameBuffer *pInitFB = (CBcmFrameBuffer *) m_pGraphics->GetDisplay();
        if (pInitFB != 0 && pInitFB->GetHeight() > 0u)
        {
            unsigned nPageBytes = pInitFB->GetPitch() * pInitFB->GetHeight();
            unsigned nPagesH = pInitFB->GetVirtHeight() / pInitFB->GetHeight();
            unsigned nPagesB = (nPageBytes > 0u) ? (pInitFB->GetSize() / nPageBytes) : 1u;
            unsigned nPages = (nPagesH < nPagesB) ? nPagesH : nPagesB;
            if (nPages >= 1u && nPages <= 3u)
                m_nVPageCount = nPages;
        }
    }
    m_bExitBarWasDrawn = FALSE;
    m_bNeedClearBothPages = TRUE;
    m_nLastWidth = 0;
    m_nLastHeight = 0;
    m_nAvgCoreUs = 0;
    m_nAvgBlitUs = 0;
    m_nPeakCoreUs = 0;
    m_nPeakBlitUs = 0;
    m_nCurrentFps = 0;
    m_nAudioFramesTotal = 0;
    m_PixelFormat = RETRO_PIXEL_FORMAT_RGB565;
    s_BlitCache.nSrcW = 0;
    ClearInputState();
    memset(&s_DiskCtrl, 0, sizeof(s_DiskCtrl));

    // Register callbacks in the standard libretro order.
    pCore->set_environment(EnvCallback);
    pCore->set_video_refresh(VideoCallback);
    pCore->set_audio_sample(AudioSampleCallback);
    pCore->set_audio_sample_batch(AudioBatchCallback);
    pCore->set_input_poll(InputPollCallback);
    pCore->set_input_state(InputStateCallback);

    struct retro_system_info SysInfo;
    memset(&SysInfo, 0, sizeof(SysInfo));
    pCore->get_system_info(&SysInfo);

    pCore->init();

    m_bFight6 = FALSE;
    if (pGamePath != 0 && pGamePath[0] != '\0')
    {
        TGameMetadata Meta;
        if (CGameDB::Lookup(pGamePath, &Meta))
            m_bFight6 = Meta.bFight6;
    }

    if (pCore->set_controller_port_device != 0)
    {
        for (unsigned port = 0; port < RETRO_MAX_PORTS; port++)
            pCore->set_controller_port_device(port, RETRO_DEVICE_JOYPAD);
    }

    struct retro_game_info GameInfo;
    memset(&GameInfo, 0, sizeof(GameInfo));
    GameInfo.path = pGamePath;

    m_LastError[0] = '\0';
    u8 *pRomBuf = 0;
    size_t nRomSize = 0;
    if (!SysInfo.need_fullpath && pGamePath != 0 && pGamePath[0] != '\0')
    {
        if (!LoadRomIntoMemory(pGamePath, &pRomBuf, &nRomSize, m_pLogger, m_LastError, sizeof(m_LastError)))
        {
            if (m_pLogger != 0)
                m_pLogger->Write(FromRetro, LogError, "Failed to load ROM: %s", m_LastError);
            pCore->deinit();
            s_pInstance = 0;
            return FALSE;
        }
        GameInfo.data = pRomBuf;
        GameInfo.size = nRomSize;
    }

    int nStartDisc = SelectStartDisc(pGamePath, pTickCallback, pTickContext);
    if (nStartDisc < 0)
    {
        pCore->deinit();
        s_pInstance = 0;
        return TRUE;
    }

    if (!pCore->load_game(&GameInfo))
    {
        snprintf(m_LastError, sizeof(m_LastError), "load_game() failed (fp=%d sz=%u)", (int) SysInfo.need_fullpath, (unsigned) nRomSize);
        if (m_pLogger != 0)
            m_pLogger->Write(FromRetro, LogError, "%s", m_LastError);
        if (pRomBuf != 0)
            free(pRomBuf);
        pCore->deinit();
        s_pInstance = 0;
        return FALSE;
    }

    if (nStartDisc > 0
        && s_DiskCtrl.set_eject_state != 0
        && s_DiskCtrl.set_image_index != 0
        && s_DiskCtrl.get_num_images != 0
        && (unsigned) nStartDisc < s_DiskCtrl.get_num_images())
    {
        s_DiskCtrl.set_eject_state(1);
        s_DiskCtrl.set_image_index((unsigned) nStartDisc);
        s_DiskCtrl.set_eject_state(0);
        if (pCore->reset != 0)
            pCore->reset();
    }

    char SavePath[256];
    BuildSavePath(pGamePath, SavePath, sizeof(SavePath));
    LoadSaveRam(pCore, SavePath, m_pLogger);

    pCore->get_system_av_info(&m_AVInfo);
    UpdateAudioResamplerRate(m_AVInfo.timing.sample_rate);

    // Prefill audio queue to 50% with silence so playback starts centered
    // instead of underrunning on the first few frames.
    if (m_pAudio != 0)
    {
        unsigned nQueueSize = m_pAudio->GetQueueSizeFrames();
        unsigned nTargetFill = nQueueSize >> 1;
        unsigned nCurFill = m_pAudio->GetQueueFramesAvail();
        if (nTargetFill > nCurFill)
        {
            unsigned nToFill = nTargetFill - nCurFill;
            memset(s_ResampBuf, 0, sizeof(s_ResampBuf));
            while (nToFill > 0u)
            {
                unsigned nChunk = (nToFill > RESAMP_MAX_FRAMES) ? RESAMP_MAX_FRAMES : nToFill;
                m_pAudio->PushSamples(s_ResampBuf, nChunk);
                nToFill -= nChunk;
            }
        }
    }

    double dCoreFps = (m_AVInfo.timing.fps > 10.0 && m_AVInfo.timing.fps < 120.0)
        ? m_AVInfo.timing.fps : 60.0;
    unsigned nTargetFrameUs = (unsigned) (1000000.0 / dCoreFps);

    if (m_pLogger != 0)
    {
        m_pLogger->Write(
            FromRetro,
            LogNotice,
            "Core: %s %ux%u target=%uus",
            SysInfo.library_name ? SysInfo.library_name : "core",
            m_AVInfo.geometry.base_width,
            m_AVInfo.geometry.base_height,
            nTargetFrameUs);
    }

    m_pGraphics->ClearScreen(UI_COLOR_BG);

    unsigned nTotalFrames = 0;
    unsigned nFpsWindowFrames = 0;
    unsigned nFpsWindowStart = m_pTimer->GetClockTicks();
    unsigned nNextFrameTicks = nFpsWindowStart + nTargetFrameUs;
    unsigned nSumCoreUs = 0;
    unsigned nSumBlitUs = 0;
    unsigned nSumWaitUs = 0;
    unsigned nWinPeakCoreUs = 0;
    unsigned nWinPeakBlitUs = 0;
    unsigned nAvgCoreUs = 0;
    unsigned nAvgBlitUs = 0;
    unsigned nAvgWaitUs = 0;

    while (!m_bExitRequested)
    {
        unsigned nFrameStart = m_pTimer->GetClockTicks();

        if (pTickCallback != 0)
            pTickCallback(pTickContext);

        unsigned nMenuReq = UpdateHoldMenus(nFrameStart);
        if (nMenuReq != 0u)
        {
            unsigned nChoice = RunOverlayMenu(nMenuReq, pTickCallback, pTickContext);
            if (nMenuReq == 1u)
            {
                // Pause Menu: 0 = RESUME, 1 = RESET, 2 = QUIT
                if (nChoice == 1u && pCore->reset != 0)
                {
                    SaveSaveRam(pCore, SavePath, m_pLogger);
                    pCore->reset();
                }
                else if (nChoice == 2u)
                {
                    SaveSaveRam(pCore, SavePath, m_pLogger);
                    break;
                }
            }
            else if (nMenuReq == 2u)
            {
                // Service Menu: 0 = DIP SWITCHES (TAB), 1 = SERVICE MENU (F2), 2 = RESUME
                if (nChoice == 0u)
                {
                    m_nInjectKey = RETROK_TAB;
                    m_nInjectFramesLeft = 8u;
                }
                else if (nChoice == 1u)
                {
                    m_nInjectKey = RETROK_F2;
                    m_nInjectFramesLeft = 8u;
                }
            }
            nNextFrameTicks = m_pTimer->GetClockTicks() + nTargetFrameUs;
            continue;
        }

        if (m_nInjectFramesLeft > 0u)
            m_nInjectFramesLeft--;

        m_bFrameSubmitted = FALSE;
        m_nLastBlitUs = 0;
        unsigned nCoreStart = m_pTimer->GetClockTicks();
        pCore->run();
        unsigned nCoreEnd = m_pTimer->GetClockTicks();
#ifdef ARM_ALLOW_MULTI_CORE
        boolean bAsync = (m_pVideoWorker != 0 && m_pVideoWorker->IsRunning());
#else
        boolean bAsync = FALSE;
#endif
        unsigned nBlitNow = m_nLastBlitUs;
        unsigned nTotalRun = nCoreEnd - nCoreStart;
        unsigned nCoreNow = bAsync ? nTotalRun : ((nTotalRun >= nBlitNow) ? (nTotalRun - nBlitNow) : 0);

        // Pace strictly to the core's native refresh rate (e.g. 54.7 Hz for MK1/MK2/MK3).
        unsigned nAfterFlip = m_pTimer->GetClockTicks();
        int nWaitUs = (int) (nNextFrameTicks - nAfterFlip);
        unsigned nWaitNow = 0;
        if (nWaitUs > 0 && nWaitUs <= (int) (nTargetFrameUs * 2u))
        {
            nWaitNow = (unsigned) nWaitUs;
            SleepUntilUs(nNextFrameTicks);
            nNextFrameTicks += nTargetFrameUs;
        }
        else
        {
            if (nWaitUs < -(int) nTargetFrameUs)
                nNextFrameTicks = nAfterFlip + nTargetFrameUs;
            else
                nNextFrameTicks += nTargetFrameUs;
        }

        nSumCoreUs += nCoreNow;
        nSumBlitUs += nBlitNow;
        nSumWaitUs += nWaitNow;
        if (nCoreNow > nWinPeakCoreUs) nWinPeakCoreUs = nCoreNow;
        if (nBlitNow > nWinPeakBlitUs) nWinPeakBlitUs = nBlitNow;
        nTotalFrames++;
        nFpsWindowFrames++;

        unsigned nNow = m_pTimer->GetClockTicks();
        unsigned nElapsedFpsUs = nNow - nFpsWindowStart;
        if (nElapsedFpsUs >= 1000000u)
        {
            m_nCurrentFps = (nFpsWindowFrames * 1000000u) / nElapsedFpsUs;
            if (nFpsWindowFrames > 0)
            {
                nAvgCoreUs = nSumCoreUs / nFpsWindowFrames;
                nAvgBlitUs = nSumBlitUs / nFpsWindowFrames;
                nAvgWaitUs = nSumWaitUs / nFpsWindowFrames;
                m_nAvgCoreUs = nAvgCoreUs;
                m_nAvgBlitUs = nAvgBlitUs;
                m_nPeakCoreUs = nWinPeakCoreUs;
                m_nPeakBlitUs = nWinPeakBlitUs;
            }
            nSumCoreUs = 0;
            nSumBlitUs = 0;
            nSumWaitUs = 0;
            nWinPeakCoreUs = 0;
            nWinPeakBlitUs = 0;
            nFpsWindowFrames = 0;
            nFpsWindowStart = nNow;
        }
    }

#ifdef ARM_ALLOW_MULTI_CORE
    if (m_pVideoWorker != 0)
        m_pVideoWorker->Flush();
#endif
    {
        CBcmFrameBuffer *pExitFB = (CBcmFrameBuffer *) m_pGraphics->GetDisplay();
        if (pExitFB != 0)
        {
#ifdef ARM_ALLOW_MULTI_CORE
            CVideoWorker::LockMailbox();
#endif
            pExitFB->SetVirtualOffset(0, 0);
#ifdef ARM_ALLOW_MULTI_CORE
            CVideoWorker::UnlockMailbox();
#endif
        }
    }
    SaveSaveRam(pCore, SavePath, m_pLogger);
    pCore->unload_game();
    if (pRomBuf != 0)
        free(pRomBuf);
    pCore->deinit();

    if (pOutStats != 0)
    {
        memset(pOutStats, 0, sizeof(*pOutStats));
        pOutStats->nFramesRun = nTotalFrames;
        pOutStats->nAudioFrames = m_nAudioFramesTotal;
        pOutStats->nFps = m_nCurrentFps;
        pOutStats->nCoreUs = nAvgCoreUs;
        pOutStats->nBlitUs = nAvgBlitUs;
        pOutStats->nVsyncUs = nAvgWaitUs;
        pOutStats->nCoreWidth = m_nLastWidth;
        pOutStats->nCoreHeight = m_nLastHeight;
        if (SysInfo.library_name != 0)
        {
            strncpy(pOutStats->CoreName, SysInfo.library_name, sizeof(pOutStats->CoreName) - 1);
            pOutStats->CoreName[sizeof(pOutStats->CoreName) - 1] = '\0';
        }
    }

    if (m_pLogger != 0)
    {
        m_pLogger->Write(
            FromRetro,
            LogNotice,
            "Core exited: %u frames, %u audio frames",
            nTotalFrames,
            m_nAudioFramesTotal);
    }

    s_pInstance = 0;
    return TRUE;
}
