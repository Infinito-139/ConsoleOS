#include "menumanager.h"
#include "../metadata/gamedb.h"
#include "../video/ui_draw.h"
#include "../video/ui_palette.h"

#include <string.h>

static const unsigned CHAR_W = 8;
static const unsigned CHAR_H = 16;

CMenuManager::CMenuManager(void)
:
    m_Page(MenuPageGames),
    m_Selection(0),
    m_GameSelection(0),
    m_EntrySelection(0),
    m_SettingsSelection(0),
    m_LastVisibleRows(8),
    m_pInventory(0),
    m_pVerifyCallback(0),
    m_pVerifyContext(0),
    m_pLaunchTestCore(0),
    m_pLaunchGame(0),
    m_pLaunchContext(0),
    m_pLaunchGameContext(0),
    m_pSettingsChanged(0),
    m_pSettingsChangedContext(0),
    m_pScanGamesCallback(0),
    m_pScanGamesContext(0),
    m_pRestartCallback(0),
    m_pRestartContext(0),
    m_pShutdownCallback(0),
    m_pShutdownContext(0),
    m_pAudio(0),
    m_pRetroHost(0),
    m_bHasVerifyResult(FALSE),
    m_nVerifyFileIndex(0),
    m_bRemapping(FALSE),
    m_nRemapPort(0),
    m_nRemapStep(0),
    m_pSettingsMsg(0),
    m_nThumbFileIndex(ZIP_INVENTORY_MAX_FILES)
{
    memset(&m_VerifyResult, 0, sizeof(m_VerifyResult));
    memset(m_TempRemap, 0, sizeof(m_TempRemap));
    memset(&m_Thumb, 0, sizeof(m_Thumb));
    for (unsigned i = 0; i < ZIP_INVENTORY_MAX_FILES; i++)
        m_SortedOrder[i] = i;
    for (unsigned i = 0; i < INPUT_MAX_GAMEPADS; i++)
    {
        m_bPortKnownGamePad[i] = FALSE;
        m_bPortConnected[i] = FALSE;
        m_PortStyle[i] = PadStyleXbox;
    }
}

void CMenuManager::SetZipInventory(const TZipInventory *pInventory)
{
    m_pInventory = pInventory;
    m_GameSelection = 0;
    m_EntrySelection = 0;
    m_bHasVerifyResult = FALSE;
    m_nThumbFileIndex = ZIP_INVENTORY_MAX_FILES;
    m_Thumb.bValid = FALSE;
    RebuildSortedOrder();
}

int CMenuManager::CompareStringsNoCase(const char *a, const char *b)
{
    if (a == 0) a = "";
    if (b == 0) b = "";

    while (*a != '\0' && *b != '\0')
    {
        unsigned char ca = (unsigned char) *a;
        unsigned char cb = (unsigned char) *b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char) (ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char) (cb + ('a' - 'A'));
        if (ca != cb)
            return (int) ca - (int) cb;
        a++;
        b++;
    }

    return (int) (unsigned char) *a - (int) (unsigned char) *b;
}

void CMenuManager::RebuildSortedOrder(void)
{
    unsigned nCount = GetGameListCount();
    if (nCount > ZIP_INVENTORY_MAX_FILES)
        nCount = ZIP_INVENTORY_MAX_FILES;

    for (unsigned i = 0; i < nCount; i++)
        m_SortedOrder[i] = i;

    char FallbackA[64];
    char FallbackB[64];

    // Insertion sort by display title (case-insensitive)
    for (unsigned i = 1; i < nCount; i++)
    {
        unsigned nKeyIdx = m_SortedOrder[i];
        const char *pKeyTitle = CGameDB::GetDisplayTitle(
            m_pInventory->Files[nKeyIdx].Path,
            FallbackA,
            sizeof(FallbackA));

        unsigned j = i;
        while (j > 0)
        {
            unsigned nPrevIdx = m_SortedOrder[j - 1];
            const char *pPrevTitle = CGameDB::GetDisplayTitle(
                m_pInventory->Files[nPrevIdx].Path,
                FallbackB,
                sizeof(FallbackB));

            if (CompareStringsNoCase(pPrevTitle, pKeyTitle) <= 0)
                break;

            m_SortedOrder[j] = nPrevIdx;
            j--;
        }
        m_SortedOrder[j] = nKeyIdx;
    }
}

unsigned CMenuManager::GetSelectedFileIndex(void) const
{
    unsigned nCount = GetGameListCount();
    if (nCount == 0 || m_GameSelection >= nCount)
        return ZIP_INVENTORY_MAX_FILES;
    return m_SortedOrder[m_GameSelection];
}

void CMenuManager::SetZipVerifyCallback(
    TZipVerifyCallback pCallback,
    void *pContext)
{
    m_pVerifyCallback = pCallback;
    m_pVerifyContext = pContext;
}

void CMenuManager::SetAudioManager(CAudioManager *pAudio)
{
    m_pAudio = pAudio;
}

void CMenuManager::SetRetroHost(CRetroHost *pRetroHost)
{
    m_pRetroHost = pRetroHost;
}

void CMenuManager::SetLaunchTestCoreCallback(
    TLaunchCoreCallback pCallback,
    void *pContext)
{
    m_pLaunchTestCore = pCallback;
    m_pLaunchContext = pContext;
}

void CMenuManager::SetLaunchGameCallback(
    TLaunchGameCallback pCallback,
    void *pContext)
{
    m_pLaunchGame = pCallback;
    m_pLaunchGameContext = pContext;
}

void CMenuManager::SetSettingsChangedCallback(
    TSettingsChangedCallback pCallback,
    void *pContext)
{
    m_pSettingsChanged = pCallback;
    m_pSettingsChangedContext = pContext;
}

void CMenuManager::SetScanGamesCallback(
    TSystemActionCallback pCallback,
    void *pContext)
{
    m_pScanGamesCallback = pCallback;
    m_pScanGamesContext = pContext;
}

void CMenuManager::SetSettingsMessage(const char *pMsg)
{
    m_pSettingsMsg = pMsg;
}

void CMenuManager::SetRestartCallback(
    TSystemActionCallback pCallback,
    void *pContext)
{
    m_pRestartCallback = pCallback;
    m_pRestartContext = pContext;
}

void CMenuManager::SetShutdownCallback(
    TSystemActionCallback pCallback,
    void *pContext)
{
    m_pShutdownCallback = pCallback;
    m_pShutdownContext = pContext;
}

void CMenuManager::SetPortIsKnownGamePad(unsigned nPort, boolean bIsKnown)
{
    if (nPort < INPUT_MAX_GAMEPADS)
        m_bPortKnownGamePad[nPort] = bIsKnown;
}

void CMenuManager::SetGamepadConnected(unsigned nPort, boolean bConnected)
{
    if (nPort < INPUT_MAX_GAMEPADS)
        m_bPortConnected[nPort] = bConnected;
}

void CMenuManager::SetGamepadStyle(unsigned nPort, TPadGlyphStyle Style)
{
    if (nPort < INPUT_MAX_GAMEPADS)
        m_PortStyle[nPort] = Style;
}

unsigned CMenuManager::GetGameListCount(void) const
{
    if (m_pInventory == 0)
        return 0;

    return m_pInventory->nFileCount;
}

unsigned CMenuManager::GetGameEntriesCount(unsigned nFileIndex) const
{
    if (m_pInventory == 0 || nFileIndex >= m_pInventory->nFileCount)
        return 0;

    unsigned nCount = 0;
    for (unsigned i = 0; i < m_pInventory->nEntryCount; i++)
    {
        if (m_pInventory->Entries[i].nFileIndex == nFileIndex)
            nCount++;
    }

    return nCount;
}

unsigned CMenuManager::GetEntryGlobalIndex(
    unsigned nFileIndex,
    unsigned nLocalIndex) const
{
    if (m_pInventory == 0)
        return ZIP_INVENTORY_MAX_ENTRIES;

    unsigned nSeen = 0;
    for (unsigned i = 0; i < m_pInventory->nEntryCount; i++)
    {
        if (m_pInventory->Entries[i].nFileIndex == nFileIndex)
        {
            if (nSeen == nLocalIndex)
                return i;
            nSeen++;
        }
    }

    return ZIP_INVENTORY_MAX_ENTRIES;
}

const char *CMenuManager::GetZipMethodBadge(
    unsigned nFileIndex,
    T2DColor *pColor) const
{
    if (pColor != 0)
        *pColor = UI_COLOR_TEXT_DIM;

    if (m_pInventory == 0 || nFileIndex >= m_pInventory->nFileCount)
        return "[?]";

    boolean bHasStore = FALSE;
    boolean bHasDeflate = FALSE;
    boolean bHasOther = FALSE;
    unsigned nFound = 0;

    for (unsigned i = 0; i < m_pInventory->nEntryCount; i++)
    {
        const TZipEntryRecord *pEntry = &m_pInventory->Entries[i];
        if (pEntry->nFileIndex != nFileIndex)
            continue;

        nFound++;
        if (pEntry->Method == 0)
            bHasStore = TRUE;
        else if (pEntry->Method == 8)
            bHasDeflate = TRUE;
        else
            bHasOther = TRUE;
    }

    if (nFound == 0)
        return "[EMPTY]";
    if (bHasOther)
    {
        if (pColor != 0) *pColor = UI_COLOR_ERROR;
        return "[UNSUP]";
    }
    if (bHasStore && bHasDeflate)
    {
        if (pColor != 0) *pColor = UI_COLOR_AMBER;
        return "[MIX]";
    }
    if (bHasDeflate)
    {
        if (pColor != 0) *pColor = UI_COLOR_ACCENT;
        return "[DEFL]";
    }
    if (pColor != 0) *pColor = UI_COLOR_OK;
    return "[STORE]";
}

const char *CMenuManager::GetBaseName(const char *pPath)
{
    if (pPath == 0)
        return "";

    const char *pBase = pPath;
    for (unsigned i = 0; pPath[i] != '\0'; i++)
    {
        if (pPath[i] == '/')
            pBase = &pPath[i + 1];
    }

    return pBase;
}

void CMenuManager::AppendText(char *pDest, unsigned nDestSize, const char *pText)
{
    if (pDest == 0 || nDestSize == 0 || pText == 0)
        return;

    unsigned nLen = strlen(pDest);
    for (unsigned i = 0; pText[i] != '\0' && nLen + 1 < nDestSize; i++)
    {
        pDest[nLen++] = pText[i];
    }
    pDest[nLen] = '\0';
}

void CMenuManager::AppendUnsigned(char *pDest, unsigned nDestSize, unsigned nValue)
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

    AppendText(pDest, nDestSize, Text);
}

void CMenuManager::FormatTruncated(
    char *pDest,
    unsigned nDestSize,
    const char *pText,
    unsigned nMaxChars)
{
    if (pDest == 0 || nDestSize == 0)
        return;

    pDest[0] = '\0';
    if (pText == 0 || nMaxChars == 0)
        return;

    unsigned nLimit = nDestSize - 1;
    if (nMaxChars < nLimit)
        nLimit = nMaxChars;

    unsigned nLen = 0;
    while (pText[nLen] != '\0' && nLen < nLimit)
    {
        pDest[nLen] = pText[nLen];
        nLen++;
    }
    pDest[nLen] = '\0';
}

void CMenuManager::MoveSelection(int nDirection)
{
    if (m_Page == MenuPageMain)
    {
        if (nDirection < 0)
            m_Selection = (m_Selection == 0) ? 1 : m_Selection - 1;
        else
            m_Selection = (m_Selection == 1) ? 0 : m_Selection + 1;
        return;
    }

    if (m_Page == MenuPageSettings)
    {
        if (nDirection < 0)
            m_SettingsSelection = (m_SettingsSelection == 0) ? 8 : m_SettingsSelection - 1;
        else
            m_SettingsSelection = (m_SettingsSelection == 8) ? 0 : m_SettingsSelection + 1;
        return;
    }

    if (m_Page == MenuPageGames)
    {
        unsigned nCount = GetGameListCount();
        if (nCount == 0)
            return;

        if (nDirection < 0)
            m_GameSelection = (m_GameSelection == 0) ? nCount - 1 : m_GameSelection - 1;
        else
            m_GameSelection = (m_GameSelection + 1 >= nCount) ? 0 : m_GameSelection + 1;
        return;
    }

    if (m_Page == MenuPageGameDetails)
    {
        unsigned nCount = GetGameEntriesCount(GetSelectedFileIndex());
        if (nCount == 0)
            return;

        if (nDirection < 0)
            m_EntrySelection = (m_EntrySelection == 0) ? nCount - 1 : m_EntrySelection - 1;
        else
            m_EntrySelection = (m_EntrySelection + 1 >= nCount) ? 0 : m_EntrySelection + 1;
    }
}

void CMenuManager::ChangePage(int nDirection)
{
    if (m_Page == MenuPageSettings)
    {
        ToggleSetting();
        return;
    }

    unsigned nStep = (m_LastVisibleRows > 0) ? m_LastVisibleRows : 1;

    if (m_Page == MenuPageGames)
    {
        unsigned nCount = GetGameListCount();
        if (nCount == 0)
            return;

        if (nDirection < 0)
            m_GameSelection = (m_GameSelection >= nStep) ? m_GameSelection - nStep : 0;
        else
            m_GameSelection = (m_GameSelection + nStep < nCount)
                ? m_GameSelection + nStep : nCount - 1;
        return;
    }

    if (m_Page == MenuPageGameDetails)
    {
        unsigned nCount = GetGameEntriesCount(GetSelectedFileIndex());
        if (nCount == 0)
            return;

        if (nDirection < 0)
            m_EntrySelection = (m_EntrySelection >= nStep) ? m_EntrySelection - nStep : 0;
        else
            m_EntrySelection = (m_EntrySelection + nStep < nCount)
                ? m_EntrySelection + nStep : nCount - 1;
    }
}

void CMenuManager::ToggleSetting(void)
{
    boolean bChanged = FALSE;

    if (m_SettingsSelection == 0 && m_pAudio != 0)
    {
        TAudioOutput Next = (m_pAudio->GetOutput() == AudioOutputHDMI)
            ? AudioOutputPWM : AudioOutputHDMI;
        m_pAudio->SetOutput(Next);
        m_pSettingsMsg = "Audio output saved";
        bChanged = TRUE;
    }
    else if (m_SettingsSelection == 1 && m_pAudio != 0)
    {
        m_pAudio->SetMuted(!m_pAudio->IsMuted());
        m_pSettingsMsg = "Sound setting saved";
        bChanged = TRUE;
    }
    else if (m_SettingsSelection == 2 && m_pRetroHost != 0)
    {
        // Order: Raw -> Sharp -> Smooth -> CRT
        TVideoFilter Next;
        switch (m_pRetroHost->GetVideoFilter())
        {
        case VideoFilterNearest:       Next = VideoFilterSharpBilinear; break;
        case VideoFilterSharpBilinear: Next = VideoFilterBilinear;      break;
        case VideoFilterBilinear:      Next = VideoFilterCRT;           break;
        case VideoFilterCRT:
        default:                       Next = VideoFilterNearest;       break;
        }
        m_pRetroHost->SetVideoFilter(Next);
        m_pSettingsMsg = "Video filter saved";
        bChanged = TRUE;
    }

    if (bChanged && m_pSettingsChanged != 0)
        m_pSettingsChanged(m_pSettingsChangedContext);
}

void CMenuManager::ConfirmSelection(void)
{
    if (m_Page == MenuPageMain)
    {
        switch (m_Selection)
        {
        case 0: m_Page = MenuPageGames; break;
        case 1: m_Page = MenuPageSettings; break;
        }
        return;
    }

    if (m_Page == MenuPageSettings)
    {
        if (m_SettingsSelection == 3)
        {
            if (m_pScanGamesCallback != 0)
                m_pScanGamesCallback(m_pScanGamesContext);
            return;
        }
        if (m_SettingsSelection == 4)
        {
            m_bRemapping = TRUE;
            m_nRemapPort = 0;
            m_nRemapStep = 0;
            memset(m_TempRemap, 0, sizeof(m_TempRemap));
            m_pSettingsMsg = 0;
            return;
        }
        if (m_SettingsSelection == 5)
        {
            m_bRemapping = TRUE;
            m_nRemapPort = 1;
            m_nRemapStep = 0;
            memset(m_TempRemap, 0, sizeof(m_TempRemap));
            m_pSettingsMsg = 0;
            return;
        }
        if (m_SettingsSelection == 6 && m_pRetroHost != 0)
        {
            m_pRetroHost->ResetPadMaps();
            m_pSettingsMsg = "Controls reset to default";
            if (m_pSettingsChanged != 0)
                m_pSettingsChanged(m_pSettingsChangedContext);
            return;
        }
        if (m_SettingsSelection == 7)
        {
            if (m_pRestartCallback != 0)
                m_pRestartCallback(m_pRestartContext);
            return;
        }
        if (m_SettingsSelection == 8)
        {
            if (m_pShutdownCallback != 0)
                m_pShutdownCallback(m_pShutdownContext);
            return;
        }

        ToggleSetting();
        return;
    }

    if (m_Page == MenuPageGames)
    {
        unsigned nFileIndex = GetSelectedFileIndex();
        if (nFileIndex < GetGameListCount())
        {
            if (m_pLaunchGame != 0)
            {
                m_pLaunchGame(m_pLaunchGameContext, nFileIndex);
            }
            else
            {
                m_EntrySelection = 0;
                m_bHasVerifyResult = FALSE;
                m_Page = MenuPageGameDetails;
            }
        }
        return;
    }

    if (m_Page == MenuPageGameDetails && m_pVerifyCallback != 0)
    {
        unsigned nFileIndex = GetSelectedFileIndex();
        memset(&m_VerifyResult, 0, sizeof(m_VerifyResult));
        m_nVerifyFileIndex = nFileIndex;
        m_bHasVerifyResult = m_pVerifyCallback(
            m_pVerifyContext,
            nFileIndex,
            &m_VerifyResult);
    }
}

void CMenuManager::GoBack(void)
{
    if (m_Page == MenuPageGameDetails || m_Page == MenuPageSettings)
    {
        m_pSettingsMsg = 0;
        m_Page = MenuPageGames;
        return;
    }
}

boolean CMenuManager::IsRemapping(void) const
{
    return m_bRemapping;
}

boolean CMenuManager::HandleRemapEvent(const TInputEvent *pEvent)
{
    if (!m_bRemapping || pEvent == 0)
        return FALSE;

    // ESC cancels remapping cleanly.
    if (pEvent->type == InputKeyDown && pEvent->code == 0x29)
    {
        m_bRemapping = FALSE;
        m_pSettingsMsg = "Remapping canceled";
        return TRUE;
    }

    if (pEvent->type != InputButtonDown || pEvent->code == 0)
        return FALSE;

    m_TempRemap[m_nRemapStep++] = pEvent->code;
    if (m_nRemapStep >= ARCADE_PAD_MAP_COUNT)
    {
        m_bRemapping = FALSE;
        if (m_pRetroHost != 0)
            m_pRetroHost->SetPadMap(m_nRemapPort, m_TempRemap);
        m_pSettingsMsg = (m_nRemapPort == 0)
            ? "Player 1 saved"
            : "Player 2 saved";
        if (m_pSettingsChanged != 0)
            m_pSettingsChanged(m_pSettingsChangedContext);
    }

    return TRUE;
}

boolean CMenuManager::HandleAction(TInputAction Action)
{
    switch (Action)
    {
    case InputActionUp:
        if (m_Page == MenuPageMain || m_Page == MenuPageGames
            || m_Page == MenuPageGameDetails || m_Page == MenuPageSettings)
        {
            MoveSelection(-1);
            return TRUE;
        }
        return FALSE;

    case InputActionDown:
        if (m_Page == MenuPageMain || m_Page == MenuPageGames
            || m_Page == MenuPageGameDetails || m_Page == MenuPageSettings)
        {
            MoveSelection(1);
            return TRUE;
        }
        return FALSE;

    case InputActionLeft:
        if (m_Page == MenuPageGames || m_Page == MenuPageGameDetails
            || m_Page == MenuPageSettings)
        {
            ChangePage(-1);
            return TRUE;
        }
        return FALSE;

    case InputActionRight:
        if (m_Page == MenuPageGames || m_Page == MenuPageGameDetails
            || m_Page == MenuPageSettings)
        {
            ChangePage(1);
            return TRUE;
        }
        return FALSE;

    case InputActionConfirm:
        if (m_Page == MenuPageMain || m_Page == MenuPageGames
            || m_Page == MenuPageGameDetails || m_Page == MenuPageSettings)
        {
            ConfirmSelection();
            return TRUE;
        }
        return FALSE;

    case InputActionSelect:
        if (m_Page == MenuPageGames)
        {
            m_pSettingsMsg = 0;
            m_Page = MenuPageSettings;
            return TRUE;
        }
        return FALSE;

    case InputActionStart:
        return FALSE;

    case InputActionBack:
        if (m_Page != MenuPageGames)
        {
            GoBack();
            return TRUE;
        }
        return FALSE;

    default:
        return FALSE;
    }
}

boolean CMenuManager::HandleEvent(const TInputEvent *pEvent, const CInputManager *pInputManager)
{
    boolean bIsKnown = FALSE;
    if (pEvent != 0 && pEvent->device >= 1 && pEvent->device <= INPUT_MAX_GAMEPADS)
        bIsKnown = m_bPortKnownGamePad[pEvent->device - 1];

    const unsigned *pCustomMap = (m_pRetroHost != 0) ? m_pRetroHost->GetPadMap(0) : 0;
    TInputAction Action = m_ActionMapper.MapEvent(pEvent, pInputManager, bIsKnown, pCustomMap);
    return HandleAction(Action);
}

void CMenuManager::RenderFrame(C2DGraphics &Graphics, const char *pPageTitle)
{
    unsigned nW = Graphics.GetWidth();
    unsigned nH = Graphics.GetHeight();
    boolean bTall = (nH >= 680);
    unsigned nHeaderH = bTall ? 68u : 46u;
    unsigned nTitleScale = (nW >= 1000) ? 2u : 1u;

    // Fundo com gradiente vertical + grade diagonal sutil estilo arcade
    UIDrawArcadeBackground(Graphics);

    // Barra superior estilo Pandora Box (tons puros do logo MAME)
    UIDrawGradientV(Graphics, 0, 0, nW, nHeaderH, COLOR2D(0, 108, 198), UI_COLOR_HEADER);
    Graphics.DrawRect(0, nHeaderH - 2, nW, 2, UI_COLOR_ACCENT);
    // Sombra suave logo abaixo do header
    {
        u8 *pBuf = (u8 *) Graphics.GetBuffer();
        if (pBuf != 0)
            UIRawRoundRectAlpha(pBuf, nW * 2u, nW, nH, 0, nHeaderH, nW, 5u, 0u, UILogicalToRGB565(COLOR2D(0, 12, 34)), 5u);
    }

    const TUIFont &LogoFont = (nTitleScale >= 2u) ? UIFontLarge : UIFontMedium;
    unsigned nLogoY = (nHeaderH > LogoFont.nLineHeight)
        ? ((nHeaderH - 2 - LogoFont.nLineHeight) / 2u) : 6u;
    unsigned nPad = (nW >= 960) ? 22u : 12u;

    // Emblema geometrico estilo MAME + logo ARCADE OS anti-aliased
    unsigned nEmblemSize = bTall ? 40u : 30u;
    unsigned nEmblemY = (nHeaderH - 2 > nEmblemSize) ? ((nHeaderH - 2 - nEmblemSize) / 2u) : 4u;
    UIDrawArcadeEmblem(Graphics, nPad, nEmblemY, nEmblemSize);
    unsigned nLogoX = nPad + nEmblemSize + 12u;
    UIDrawTextAA(Graphics, (int) (nLogoX + 2), (int) (nLogoY + 2), COLOR2D(0, 32, 74), "ARCADE OS", LogoFont);
    UIDrawTextAA(Graphics, (int) nLogoX, (int) nLogoY, UI_COLOR_TEXT, "ARCADE OS", LogoFont);

    // Secao atual no canto direito do header
    const TUIFont &PageFont = (nH >= 680) ? UIFontMedium : UIFontSmall;
    unsigned nSubY = (nHeaderH > PageFont.nLineHeight)
        ? ((nHeaderH - 2 - PageFont.nLineHeight) / 2u) : 6u;
    UIDrawTextAA(
        Graphics,
        (int) (nW - nPad),
        (int) nSubY,
        UI_COLOR_AMBER,
        pPageTitle,
        PageFont,
        C2DGraphics::AlignRight);

    // Indicadores compactos de controles conectados (P1 / P2)
    if (nW >= 720)
    {
        unsigned nTitleW = UIMeasureText(PageFont, pPageTitle);
        unsigned nPillH = bTall ? 26u : 22u;
        unsigned nPillW = 40u;
        unsigned nPillY = (nHeaderH - 2 > nPillH) ? ((nHeaderH - 2 - nPillH) / 2u) : 6u;
        unsigned nP2X = nW - nPad - nTitleW - 20u - nPillW;
        unsigned nP1X = nP2X - 8u - nPillW;

        boolean bP1 = m_bPortConnected[0];
        boolean bP2 = m_bPortConnected[1];
        UIDrawPill(Graphics, nP1X, nPillY, nPillW, nPillH,
                   bP1 ? UI_COLOR_SELECT_BG : UI_COLOR_PANEL_DARK,
                   bP1 ? UI_COLOR_AMBER : UI_COLOR_HEADER,
                   bP1 ? UI_COLOR_TEXT : COLOR2D(104, 152, 204),
                   "P1", 1);
        UIDrawPill(Graphics, nP2X, nPillY, nPillW, nPillH,
                   bP2 ? UI_COLOR_SELECT_BG : UI_COLOR_PANEL_DARK,
                   bP2 ? UI_COLOR_AMBER : UI_COLOR_HEADER,
                   bP2 ? UI_COLOR_TEXT : COLOR2D(104, 152, 204),
                   "P2", 1);
    }
}

void CMenuManager::RenderMainPage(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH)
{
    static const char *Items[2] =
    {
        "JOGOS",
        "CONFIGURACOES"
    };
    static const char *Hints[2] =
    {
        "Selecionar e iniciar jogos da biblioteca MAME",
        "Saida de audio (HDMI / PWM), mudo e filtro de video"
    };

    unsigned nRowY = nY + 36;
    for (unsigned i = 0; i < 2; i++)
    {
        boolean bSelected = (i == m_Selection);
        if (bSelected)
        {
            UIDrawRoundGradientV(
                Graphics,
                nX + 18,
                nRowY,
                nW - 36,
                44,
                6u,
                UI_COLOR_ACCENT,
                COLOR2D(0, 114, 198));
            UIDrawRoundRect(Graphics, nX + 21, nRowY + 6, 4, 32, 2u, UI_COLOR_TEXT);
            UIDrawRoundOutline(Graphics, nX + 18, nRowY, nW - 36, 44, 6u, UI_COLOR_AMBER);
        }
        else
        {
            UIDrawRoundRect(Graphics, nX + 18, nRowY, nW - 36, 44, 6u, UI_COLOR_PANEL_DARK);
            UIDrawRoundOutline(Graphics, nX + 18, nRowY, nW - 36, 44, 6u, UI_COLOR_BORDER);
        }

        Graphics.DrawText(
            nX + 34,
            nRowY + 5,
            bSelected ? UI_COLOR_TEXT : UI_COLOR_TEXT_DIM,
            Items[i]);
        Graphics.DrawText(
            nX + 34,
            nRowY + 23,
            bSelected ? UI_COLOR_ACCENT : UI_COLOR_TEXT_DIM,
            Hints[i]);

        nRowY += 54;
    }

    Graphics.DrawText(
        nX + 16,
        nY + nH - 22,
        UI_COLOR_TEXT_DIM,
        "CIMA/BAIXO: NAVEGAR   ENTER/A: CONFIRMAR   CTRL+ALT+DEL: REINICIAR");
}

void CMenuManager::RenderGamesPage(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH)
{
    boolean bSplit = (nW >= 900); // 16:9, 16:10 e 4:3 (>=1024px) em 2 colunas; 640x480/800x600 empilhado
    boolean bTall = (nH >= 520);
    unsigned nListScale = (nW >= 960 && nH >= 540) ? 2u : 1u;
    unsigned nFooterH = bTall ? 46u : 32u;
    unsigned nFooterY = nY + nH - nFooterH;
    unsigned nGap = bSplit ? 18u : 10u;

    // Footer estilo arcade com badges dos botoes
    UIDrawRoundShadow(Graphics, nX, nFooterY, nW, nFooterH, 8u);
    UIDrawRoundRect(Graphics, nX, nFooterY, nW, nFooterH, 8u, UI_COLOR_PANEL_DARK);
    UIDrawRoundTopHighlight(Graphics, nX, nFooterY, nW, nFooterH, 8u);
    UIDrawRoundOutline(Graphics, nX, nFooterY, nW, nFooterH, 8u, UI_COLOR_BORDER);
    {
        unsigned nBtnH = bTall ? 28u : 20u;
        unsigned nBtnY = nFooterY + (nFooterH - nBtnH) / 2u;
        unsigned nLblY = nFooterY + ((nFooterH > UIFontSmall.nLineHeight) ? ((nFooterH - UIFontSmall.nLineHeight) / 2u) : 0u);
        unsigned nCurX = nX + 14u;

        TPadGlyphStyle PadStyle = m_bPortConnected[0] ? m_PortStyle[0] : PadStyleXbox;
        const char *pSelLbl = "SELECT";
        UIGetPadLabels(PadStyle, 0, 0, &pSelLbl);
        unsigned nSelW = UIMeasureText(UIFontSmall, pSelLbl) + 22u;
        if (nSelW < 30u) nSelW = 30u;

        UIDrawPadGlyphPill(Graphics, nCurX, nBtnY, 28, nBtnH, UI_COLOR_ACCENT, UI_COLOR_AMBER, UI_COLOR_BG, PadStyle, 0u, 1);
        nCurX += 36;
        UIDrawTextAA(Graphics, (int) nCurX, (int) nLblY, UI_COLOR_TEXT, "PLAY", UIFontSmall);
        nCurX += UIMeasureText(UIFontSmall, "PLAY") + 22u;

        UIDrawPadGlyphPill(Graphics, nCurX, nBtnY, nSelW, nBtnH, UI_COLOR_PANEL, UI_COLOR_ACCENT, UI_COLOR_AMBER, PadStyle, 2u, 1);
        nCurX += nSelW + 8u;
        UIDrawTextAA(Graphics, (int) nCurX, (int) nLblY, UI_COLOR_TEXT, "SETTINGS", UIFontSmall);
        nCurX += UIMeasureText(UIFontSmall, "SETTINGS") + 22u;

        if (nW >= 760)
        {
            UIDrawPill(Graphics, nCurX, nBtnY, 108, nBtnH, UI_COLOR_PANEL, UI_COLOR_BORDER, UI_COLOR_TEXT_DIM, "LEFT/RIGHT", 1);
            nCurX += 116;
            UIDrawTextAA(Graphics, (int) nCurX, (int) nLblY, UI_COLOR_TEXT_DIM, "PAGE", UIFontSmall);
        }
    }

    unsigned nBodyH = (nFooterY > nY + 10) ? (nFooterY - nY - 10) : 120;
    unsigned nCount = GetGameListCount();

    if (nCount == 0)
    {
        UIDrawRoundShadow(Graphics, nX, nY, nW, nBodyH, 10u);
        UIDrawRoundGradientV(Graphics, nX, nY, nW, nBodyH, 10u, UI_COLOR_PANEL, UI_COLOR_PANEL_DARK);
        UIDrawRoundTopHighlight(Graphics, nX, nY, nW, nBodyH, 10u);
        UIDrawRoundOutline(Graphics, nX, nY, nW, nBodyH, 10u, UI_COLOR_BORDER);
        UIDrawTextScaled(
            Graphics,
            (int) (nX + nW / 2),
            (int) (nY + nBodyH / 2 - 28),
            UI_COLOR_WARN,
            "NO GAMES FOUND",
            nListScale,
            C2DGraphics::AlignCenter);
        UIDrawTextScaled(
            Graphics,
            (int) (nX + nW / 2),
            (int) (nY + nBodyH / 2 + 12),
            UI_COLOR_TEXT_DIM,
            "Copy games into the roms folder on the SD card.",
            1,
            C2DGraphics::AlignCenter);
        return;
    }

    if (m_GameSelection >= nCount)
        m_GameSelection = nCount - 1;

    // Geometria responsiva da lista e do card de destaque
    unsigned nListX = nX;
    unsigned nListY = nY;
    unsigned nListW = nW;
    unsigned nListH = nBodyH;

    unsigned nCardX = nX;
    unsigned nCardY = nY;
    unsigned nCardW = nW;
    unsigned nCardH = 104u;

    if (bSplit)
    {
        nListW = (nW * 57u) / 100u;
        nCardX = nX + nListW + nGap;
        nCardY = nY;
        nCardW = nW - nListW - nGap;
        nCardH = nBodyH;
    }
    else
    {
        nCardH = (nBodyH >= 320) ? 108u : 92u;
        nListH = (nBodyH > nCardH + nGap) ? (nBodyH - nCardH - nGap) : 120u;
        nCardY = nY + nListH + nGap;
    }

    // Painel da lista de jogos
    UIDrawRoundShadow(Graphics, nListX, nListY, nListW, nListH, 10u);
    UIDrawRoundGradientV(Graphics, nListX, nListY, nListW, nListH, 10u, UI_COLOR_PANEL, UI_COLOR_PANEL_DARK);
    UIDrawRoundTopHighlight(Graphics, nListX, nListY, nListW, nListH, 10u);
    UIDrawRoundOutline(Graphics, nListX, nListY, nListW, nListH, 10u, UI_COLOR_BORDER);

    const TUIFont &ListFont = (nListScale >= 2u) ? UIFontMedium : UIFontSmall;
    unsigned nRowH = (nListScale >= 2u) ? ((nH >= 900) ? 48u : 42u) : 26u;
    unsigned nInnerPad = 10u;
    unsigned nInnerH = (nListH > nInnerPad * 2 + 4) ? (nListH - nInnerPad * 2 - 4) : nRowH;
    unsigned nVisible = nInnerH / nRowH;
    if (nVisible < 3)
        nVisible = 3;
    m_LastVisibleRows = nVisible;

    unsigned nPage = m_GameSelection / nVisible;
    unsigned nStart = nPage * nVisible;
    unsigned nEnd = nStart + nVisible;
    if (nEnd > nCount)
        nEnd = nCount;

    unsigned nScrollW = 8u;
    unsigned nItemW = nListW - nInnerPad * 2 - nScrollW - 8u;

    for (unsigned i = nStart; i < nEnd; i++)
    {
        unsigned nFileIndex = m_SortedOrder[i];
        const TZipFileRecord *pFile = &m_pInventory->Files[nFileIndex];
        unsigned nRowY = nListY + nInnerPad + (i - nStart) * nRowH;
        boolean bSelected = (i == m_GameSelection);

        if (bSelected)
        {
            unsigned nSelH = nRowH - 4;
            UIDrawRoundShadow(Graphics, nListX + nInnerPad, nRowY, nItemW, nSelH, 7u);
            UIDrawRoundGradientV(
                Graphics,
                nListX + nInnerPad,
                nRowY,
                nItemW,
                nSelH,
                7u,
                UI_COLOR_ACCENT,
                COLOR2D(0, 110, 194));
            UIDrawRoundTopHighlight(Graphics, nListX + nInnerPad, nRowY, nItemW, nSelH, 7u);
            if (nSelH > 12u)
                UIDrawRoundRect(Graphics, nListX + nInnerPad + 5, nRowY + 6, 4, nSelH - 12u, 2u, UI_COLOR_TEXT);
            UIDrawRoundOutline(Graphics, nListX + nInnerPad, nRowY, nItemW, nSelH, 7u, UI_COLOR_AMBER);
        }
        else
        {
            Graphics.DrawRect(
                nListX + nInnerPad,
                nRowY + nRowH - 5,
                nItemW,
                1,
                COLOR2D(0, 96, 174));
        }

        // Numero do jogo (01, 02, ...)
        char NumBuf[12];
        NumBuf[0] = '\0';
        if (i + 1 < 10)
            AppendText(NumBuf, sizeof(NumBuf), "0");
        AppendUnsigned(NumBuf, sizeof(NumBuf), i + 1);

        unsigned nTextY = nRowY + ((nRowH - 4 > ListFont.nLineHeight)
            ? ((nRowH - 4 - ListFont.nLineHeight) / 2u) : 2u);
        unsigned nNumX = nListX + nInnerPad + (bSelected ? 18u : 12u);
        UIDrawTextAA(
            Graphics,
            (int) nNumX,
            (int) nTextY,
            bSelected ? UI_COLOR_AMBER : UI_COLOR_ACCENT,
            NumBuf,
            ListFont);

        unsigned nTitleX = nNumX + ((nListScale >= 2u) ? 44u : 30u);
        unsigned nTitleMaxW = (nListX + nInnerPad + nItemW > nTitleX + 10u)
            ? (nListX + nInnerPad + nItemW - nTitleX - 10u) : 64u;

        char FallbackBuf[64];
        const char *pTitle = CGameDB::GetDisplayTitle(pFile->Path, FallbackBuf, sizeof(FallbackBuf));
        UIDrawTextAAFit(
            Graphics,
            (int) nTitleX,
            (int) nTextY,
            nTitleMaxW,
            bSelected ? UI_COLOR_TEXT : UI_COLOR_TEXT_DIM,
            pTitle,
            ListFont);
    }

    // Barra de rolagem vertical proporcional
    {
        unsigned nTrackX = nListX + nListW - nInnerPad - nScrollW;
        unsigned nTrackY = nListY + nInnerPad;
        unsigned nTrackH = (nListH > nInnerPad * 2) ? (nListH - nInnerPad * 2) : 20;
        UIDrawRoundRect(Graphics, nTrackX, nTrackY, nScrollW, nTrackH, 4u, UI_COLOR_BG);
        unsigned nThumbH = (nCount > nVisible) ? ((nTrackH * nVisible) / nCount) : nTrackH;
        if (nThumbH < 24) nThumbH = (nTrackH < 24) ? nTrackH : 24;
        unsigned nThumbMaxY = (nTrackH > nThumbH) ? (nTrackH - nThumbH) : 0;
        unsigned nThumbY = nTrackY + ((nCount > 1) ? ((nThumbMaxY * m_GameSelection) / (nCount - 1)) : 0);
        UIDrawRoundRect(Graphics, nTrackX, nThumbY, nScrollW, nThumbH, 4u, UI_COLOR_ACCENT);
    }

    // Card de destaque do jogo selecionado (estilo Pandora Box)
    unsigned nSelFile = m_SortedOrder[m_GameSelection];
    const TZipFileRecord *pSelFile = &m_pInventory->Files[nSelFile];
    TGameMetadata Meta;
    boolean bHasMeta = CGameDB::Lookup(pSelFile->Path, &Meta);
    char SelFallback[64];
    const char *pSelTitle = (bHasMeta && Meta.pTitle != 0 && Meta.pTitle[0] != '\0')
        ? Meta.pTitle : CGameDB::GetDisplayTitle(pSelFile->Path, SelFallback, sizeof(SelFallback));

    UIDrawRoundShadow(Graphics, nCardX, nCardY, nCardW, nCardH, 10u);
    UIDrawRoundGradientV(Graphics, nCardX, nCardY, nCardW, nCardH, 10u, UI_COLOR_PANEL, UI_COLOR_PANEL_DARK);
    UIDrawRoundTopHighlight(Graphics, nCardX, nCardY, nCardW, nCardH, 10u);
    UIDrawRoundOutline(Graphics, nCardX, nCardY, nCardW, nCardH, 10u, UI_COLOR_BORDER);

    char YearBuf[16];
    YearBuf[0] = '\0';
    if (bHasMeta && Meta.nYear > 0)
        AppendUnsigned(YearBuf, sizeof(YearBuf), Meta.nYear);
    else
        AppendText(YearBuf, sizeof(YearBuf), "----");

    char PlayersBuf[20];
    PlayersBuf[0] = '\0';
    if (bHasMeta && Meta.nPlayers > 0)
    {
        AppendUnsigned(PlayersBuf, sizeof(PlayersBuf), Meta.nPlayers);
        AppendText(PlayersBuf, sizeof(PlayersBuf), (Meta.nPlayers == 1) ? " PLAYER" : " PLAYERS");
    }
    else
    {
        AppendText(PlayersBuf, sizeof(PlayersBuf), "ARCADE");
    }

    const char *pMfg = (bHasMeta && Meta.pManufacturer != 0 && Meta.pManufacturer[0] != '\0')
        ? Meta.pManufacturer : "Arcade";
    const char *pCat = (bHasMeta && Meta.pCategory != 0 && Meta.pCategory[0] != '\0')
        ? Meta.pCategory : "";

    if (bSplit)
    {
        unsigned nPad = 20u;
        // Area de thumbnail (SD:/thumbnails/<jogo>.png) ou banner azul MAME
        unsigned nBannerH = (nCardH * 52u) / 100u;
        if (nBannerH > 340) nBannerH = 340;
        UIDrawRoundShadow(
            Graphics,
            nCardX + nPad,
            nCardY + nPad,
            nCardW - nPad * 2,
            nBannerH,
            8u);
        UIDrawRoundGradientV(
            Graphics,
            nCardX + nPad,
            nCardY + nPad,
            nCardW - nPad * 2,
            nBannerH,
            8u,
            COLOR2D(0, 108, 192),
            UI_COLOR_PANEL_DARK);
        UIDrawRoundTopHighlight(
            Graphics,
            nCardX + nPad,
            nCardY + nPad,
            nCardW - nPad * 2,
            nBannerH,
            8u);
        UIDrawRoundOutline(
            Graphics,
            nCardX + nPad,
            nCardY + nPad,
            nCardW - nPad * 2,
            nBannerH,
            8u,
            UI_COLOR_BORDER);

        if (m_nThumbFileIndex != nSelFile)
        {
            m_nThumbFileIndex = nSelFile;
            CPngLoader::LoadThumbnailForGame(
                pSelTitle,
                pSelFile->Path,
                UILogicalToRGB565(UI_COLOR_PANEL_DARK),
                &m_Thumb);
        }

        if (m_Thumb.bValid)
        {
            CPngLoader::DrawFit(
                Graphics,
                m_Thumb,
                nCardX + nPad + 4,
                nCardY + nPad + 4,
                nCardW - nPad * 2 - 8,
                nBannerH - 8);
        }
        else
        {
            char BigNum[12];
            BigNum[0] = '\0';
            if (m_GameSelection + 1 < 10)
                AppendText(BigNum, sizeof(BigNum), "0");
            AppendUnsigned(BigNum, sizeof(BigNum), m_GameSelection + 1);
            UIDrawArcadeCabinetPlaceholder(
                Graphics,
                nCardX + nPad + 2,
                nCardY + nPad + 2,
                nCardW - nPad * 2 - 4,
                nBannerH - 4,
                BigNum,
                pMfg);
        }

        unsigned nInfoY = nCardY + nPad + nBannerH + 16u;
        const TUIFont &CardTitleFont = (UIMeasureText(UIFontLarge, pSelTitle) <= nCardW - nPad * 2)
            ? UIFontLarge : UIFontMedium;
        unsigned nTitleH = UIDrawTextAAWrap2Lines(
            Graphics,
            (int) (nCardX + nPad),
            (int) nInfoY,
            nCardW - nPad * 2,
            UI_COLOR_TEXT,
            pSelTitle,
            CardTitleFont);
        nInfoY += nTitleH + 10u;

        unsigned nBadgeH = 30u;
        UIDrawPill(Graphics, nCardX + nPad, nInfoY, 84, nBadgeH, UI_COLOR_BG, UI_COLOR_AMBER, UI_COLOR_AMBER, YearBuf, 1);
        UIDrawPill(Graphics, nCardX + nPad + 94, nInfoY, 122, nBadgeH, UI_COLOR_BG, UI_COLOR_ACCENT, UI_COLOR_ACCENT, PlayersBuf, 1);
        nInfoY += nBadgeH + 14u;

        if (nInfoY + 42u < nCardY + nCardH - nPad)
        {
            Graphics.DrawRect(nCardX + nPad, nInfoY - 4u, nCardW - nPad * 2, 1u, COLOR2D(0, 108, 186));
            nInfoY += 6u;
            UIDrawTextAA(Graphics, (int) (nCardX + nPad), (int) nInfoY, UI_COLOR_TEXT_DIM, "MANUFACTURER", UIFontSmall);
            UIDrawTextAAFit(Graphics, (int) (nCardX + nPad), (int) (nInfoY + 20u), nCardW - nPad * 2, UI_COLOR_TEXT, pMfg, UIFontSmall);
            nInfoY += 44u;
        }

        if (pCat[0] != '\0' && nInfoY + 38u < nCardY + nCardH - nPad)
        {
            UIDrawTextAA(Graphics, (int) (nCardX + nPad), (int) nInfoY, UI_COLOR_TEXT_DIM, "CATEGORY", UIFontSmall);
            UIDrawTextAAFit(Graphics, (int) (nCardX + nPad), (int) (nInfoY + 20u), nCardW - nPad * 2, UI_COLOR_AMBER, pCat, UIFontSmall);
        }
    }
    else
    {
        unsigned nPad = 14u;
        UIDrawTextFit(Graphics, nCardX + nPad, nCardY + 14, nCardW - nPad * 2, UI_COLOR_TEXT, pSelTitle, 2);
        UIDrawPill(Graphics, nCardX + nPad, nCardY + 56, 76, 28, UI_COLOR_BG, UI_COLOR_AMBER, UI_COLOR_AMBER, YearBuf, 1);
        UIDrawPill(Graphics, nCardX + nPad + 86, nCardY + 56, 116, 28, UI_COLOR_BG, UI_COLOR_ACCENT, UI_COLOR_ACCENT, PlayersBuf, 1);
        UIDrawTextFit(
            Graphics,
            nCardX + nCardW - nPad,
            nCardY + 62,
            (nCardW > 240) ? (nCardW - 240) : 120,
            UI_COLOR_TEXT_DIM,
            pMfg,
            1,
            C2DGraphics::AlignRight);
    }

    char CountBuf[32];
    CountBuf[0] = '\0';
    AppendUnsigned(CountBuf, sizeof(CountBuf), m_GameSelection + 1);
    AppendText(CountBuf, sizeof(CountBuf), " / ");
    AppendUnsigned(CountBuf, sizeof(CountBuf), nCount);
    unsigned nCountW = UIMeasureText(UIFontSmall, CountBuf);
    unsigned nFootLblY = nFooterY + ((nFooterH > UIFontSmall.nLineHeight) ? ((nFooterH - UIFontSmall.nLineHeight) / 2u) : 0u);
    UIDrawTextAA(
        Graphics,
        (int) (nX + nW - 16),
        (int) nFootLblY,
        UI_COLOR_AMBER,
        CountBuf,
        UIFontSmall,
        C2DGraphics::AlignRight);

    // Mini indicador de pagina no rodape
    unsigned nTotalPages = (nVisible > 0u) ? ((nCount + nVisible - 1u) / nVisible) : 1u;
    if (nTotalPages > 1u && nW >= 760)
    {
        char PageBuf[24];
        PageBuf[0] = '\0';
        AppendText(PageBuf, sizeof(PageBuf), "P");
        AppendUnsigned(PageBuf, sizeof(PageBuf), nPage + 1u);
        AppendText(PageBuf, sizeof(PageBuf), "/");
        AppendUnsigned(PageBuf, sizeof(PageBuf), nTotalPages);
        unsigned nPW = 64u;
        unsigned nPH = bTall ? 26u : 20u;
        UIDrawPill(
            Graphics,
            nX + nW - 16u - nCountW - 12u - nPW,
            nFooterY + (nFooterH - nPH) / 2u,
            nPW,
            nPH,
            UI_COLOR_PANEL,
            UI_COLOR_BORDER,
            UI_COLOR_TEXT_DIM,
            PageBuf,
            1);
    }
}

void CMenuManager::RenderGameDetailsPage(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH)
{
    unsigned nSelFile = GetSelectedFileIndex();
    if (m_pInventory == 0 || nSelFile >= m_pInventory->nFileCount)
    {
        GoBack();
        RenderGamesPage(Graphics, nX, nY, nW, nH);
        return;
    }

    unsigned nContentTop = nY + 34;
    unsigned nStatusY = nY + nH - 42;
    unsigned nFooterY = nY + nH - 22;
    unsigned nAvailH = (nStatusY > nContentTop + 8) ? (nStatusY - nContentTop - 8) : 60;
    unsigned nRowH = 19;
    unsigned nVisible = nAvailH / nRowH;
    if (nVisible < 3)
        nVisible = 3;
    m_LastVisibleRows = nVisible;

    unsigned nEntryCount = GetGameEntriesCount(nSelFile);

    if (nEntryCount == 0)
    {
        Graphics.DrawText(
            nX + 20,
            nContentTop + 20,
            UI_COLOR_WARN,
            "Nenhuma entrada listada neste arquivo ZIP.");
    }
    else
    {
        if (m_EntrySelection >= nEntryCount)
            m_EntrySelection = nEntryCount - 1;

        unsigned nPage = m_EntrySelection / nVisible;
        unsigned nStart = nPage * nVisible;
        unsigned nEnd = nStart + nVisible;
        if (nEnd > nEntryCount)
            nEnd = nEntryCount;

        unsigned nMaxNameChars = (nW > 200) ? ((nW - 200) / CHAR_W) : 16;

        for (unsigned local = nStart; local < nEnd; local++)
        {
            unsigned nGlobal = GetEntryGlobalIndex(nSelFile, local);
            if (nGlobal >= m_pInventory->nEntryCount)
                break;

            const TZipEntryRecord *pEntry = &m_pInventory->Entries[nGlobal];
            unsigned nRowY = nContentTop + (local - nStart) * nRowH;
            boolean bSelected = (local == m_EntrySelection);

            if (bSelected)
            {
                Graphics.DrawRect(nX + 8, nRowY, nW - 16, nRowH - 1, UI_COLOR_SELECT_BG);
                Graphics.DrawRect(nX + 8, nRowY, 3, nRowH - 1, UI_COLOR_ACCENT);
            }

            char NameBuf[128];
            FormatTruncated(NameBuf, sizeof(NameBuf), pEntry->Name, nMaxNameChars);
            Graphics.DrawText(
                nX + 18,
                nRowY + 2,
                bSelected ? UI_COLOR_TEXT : UI_COLOR_TEXT_DIM,
                NameBuf);

            char SizeBuf[24];
            SizeBuf[0] = '\0';
            AppendUnsigned(SizeBuf, sizeof(SizeBuf), (unsigned) pEntry->UncompressedSize);
            AppendText(SizeBuf, sizeof(SizeBuf), " B");
            Graphics.DrawText(
                nX + nW - 84,
                nRowY + 2,
                UI_COLOR_TEXT_DIM,
                SizeBuf,
                C2DGraphics::AlignRight);

            T2DColor MethodColor =
                (pEntry->Method == 8) ? UI_COLOR_ACCENT :
                (pEntry->Method == 0) ? UI_COLOR_OK : UI_COLOR_ERROR;
            const char *pMethod =
                pEntry->bEncrypted ? "ENC" :
                (pEntry->Method == 0) ? "STR" :
                (pEntry->Method == 8) ? "DEF" : "???";

            Graphics.DrawText(
                nX + nW - 14,
                nRowY + 2,
                MethodColor,
                pMethod,
                C2DGraphics::AlignRight);
        }

        char PageBuf[48];
        PageBuf[0] = '\0';
        AppendText(PageBuf, sizeof(PageBuf), "Pagina ");
        AppendUnsigned(PageBuf, sizeof(PageBuf), nPage + 1);
        AppendText(PageBuf, sizeof(PageBuf), "/");
        AppendUnsigned(PageBuf, sizeof(PageBuf), (nEntryCount + nVisible - 1) / nVisible);
        Graphics.DrawText(
            nX + nW - 14,
            nY + 5,
            UI_COLOR_TEXT_DIM,
            PageBuf,
            C2DGraphics::AlignRight);
    }

    if (m_bHasVerifyResult && m_nVerifyFileIndex == nSelFile)
    {
        boolean bOk = (m_VerifyResult.nFailedEntries == 0);
        char VerifyBuf[96];
        VerifyBuf[0] = '\0';
        AppendText(VerifyBuf, sizeof(VerifyBuf), bOk ? "CRC OK: " : "CRC FALHOU: ");
        AppendUnsigned(VerifyBuf, sizeof(VerifyBuf), m_VerifyResult.nOkEntries);
        AppendText(VerifyBuf, sizeof(VerifyBuf), "/");
        AppendUnsigned(VerifyBuf, sizeof(VerifyBuf), m_VerifyResult.nTotalEntries);
        AppendText(VerifyBuf, sizeof(VerifyBuf), " ok  |  ");
        AppendUnsigned(VerifyBuf, sizeof(VerifyBuf), m_VerifyResult.nTotalBytes);
        AppendText(VerifyBuf, sizeof(VerifyBuf), " B  |  ");
        AppendUnsigned(VerifyBuf, sizeof(VerifyBuf), m_VerifyResult.nElapsedMs);
        AppendText(VerifyBuf, sizeof(VerifyBuf), " ms");

        Graphics.DrawText(
            nX + 14,
            nStatusY,
            bOk ? UI_COLOR_OK : UI_COLOR_ERROR,
            VerifyBuf);
    }
    else
    {
        Graphics.DrawText(
            nX + 14,
            nStatusY,
            UI_COLOR_ACCENT,
            "Pressione ENTER/A para testar descompressao DEFLATE + CRC-32");
    }

    Graphics.DrawText(
        nX + 14,
        nFooterY,
        UI_COLOR_TEXT_DIM,
        "CIMA/BAIXO: ITEM   ESQ/DIR: PAGINA   ENTER/A: TESTAR   ESC/B: VOLTAR");
}

void CMenuManager::RenderSettingsPage(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH)
{
    boolean bTall = (nH >= 520);
    unsigned nScale = (nW >= 900 && nH >= 540) ? 2u : 1u;
    unsigned nFooterH = bTall ? 46u : 32u;
    unsigned nFooterY = nY + nH - nFooterH;
    unsigned nBodyH = (nFooterY > nY + 10) ? (nFooterY - nY - 10) : 200;

    UIDrawRoundShadow(Graphics, nX, nY, nW, nBodyH, 10u);
    UIDrawRoundGradientV(Graphics, nX, nY, nW, nBodyH, 10u, UI_COLOR_PANEL, UI_COLOR_PANEL_DARK);
    UIDrawRoundTopHighlight(Graphics, nX, nY, nW, nBodyH, 10u);
    UIDrawRoundOutline(Graphics, nX, nY, nW, nBodyH, 10u, UI_COLOR_BORDER);

    const char *pOutName = (m_pAudio != 0)
        ? ((m_pAudio->GetOutput() == AudioOutputHDMI) ? "HDMI" : "3.5mm Jack")
        : "Unavailable";
    const char *pMuteText = (m_pAudio != 0 && m_pAudio->IsMuted())
        ? "MUTED" : "ON";
    const char *pFilterName = (m_pRetroHost != 0)
        ? m_pRetroHost->GetVideoFilterName() : "Unavailable";

    const char *Labels[9] =
    {
        "Audio Output",
        "Sound",
        "Video Filter",
        "Scan Games",
        "Remap Player 1",
        "Remap Player 2",
        "Reset Controls",
        "Restart System",
        "Shutdown"
    };
    const char *Values[9] =
    {
        pOutName,
        pMuteText,
        pFilterName,
        "RESCAN",
        "SET",
        "SET",
        "DEFAULT",
        "REBOOT",
        "POWER OFF"
    };

    unsigned nPadX = (nW >= 900) ? 44u : 20u;
    unsigned nRowH = (nScale >= 2u) ? ((nH >= 700) ? 46u : 40u) : 24u;
    unsigned nRowGap = (nScale >= 2u) ? ((nH >= 700) ? 8u : 6u) : 4u;
    unsigned nStep = nRowH + nRowGap;
    unsigned nTotalH = 9u * nStep - nRowGap;
    unsigned nRowY = nY + ((nBodyH > nTotalH + 44u) ? ((nBodyH - 34u - nTotalH) / 2u) : 10u);

    const TUIFont &SetFont = (nScale >= 2u) ? UIFontMedium : UIFontSmall;
    for (unsigned i = 0; i < 9; i++)
    {
        boolean bSelected = (i == m_SettingsSelection);
        if (bSelected)
        {
            UIDrawRoundShadow(Graphics, nX + nPadX, nRowY, nW - nPadX * 2, nRowH, 7u);
            UIDrawRoundGradientV(
                Graphics,
                nX + nPadX,
                nRowY,
                nW - nPadX * 2,
                nRowH,
                7u,
                UI_COLOR_ACCENT,
                COLOR2D(0, 110, 194));
            UIDrawRoundTopHighlight(Graphics, nX + nPadX, nRowY, nW - nPadX * 2, nRowH, 7u);
            if (nRowH > 12u)
                UIDrawRoundRect(Graphics, nX + nPadX + 5, nRowY + 6, 4, nRowH - 12u, 2u, UI_COLOR_TEXT);
            UIDrawRoundOutline(Graphics, nX + nPadX, nRowY, nW - nPadX * 2, nRowH, 7u, UI_COLOR_AMBER);
        }
        else
        {
            UIDrawRoundRect(Graphics, nX + nPadX, nRowY, nW - nPadX * 2, nRowH, 7u, UI_COLOR_PANEL_DARK);
            UIDrawRoundOutline(Graphics, nX + nPadX, nRowY, nW - nPadX * 2, nRowH, 7u, UI_COLOR_BORDER);
        }

        unsigned nTextY = nRowY + ((nRowH > SetFont.nLineHeight) ? ((nRowH - SetFont.nLineHeight) / 2u) : 0u);
        UIDrawTextAA(
            Graphics,
            (int) (nX + nPadX + 20),
            (int) nTextY,
            bSelected ? UI_COLOR_TEXT : UI_COLOR_TEXT_DIM,
            Labels[i],
            SetFont);

        T2DColor ValColor = UI_COLOR_AMBER;
        if (i == 1 && m_pAudio != 0 && m_pAudio->IsMuted())
            ValColor = UI_COLOR_WARN;

        UIDrawTextAA(
            Graphics,
            (int) (nX + nW - nPadX - 20),
            (int) nTextY,
            ValColor,
            Values[i],
            SetFont,
            C2DGraphics::AlignRight);

        nRowY += nStep;
    }

    const char *pMsg = (m_pSettingsMsg != 0 && m_pSettingsMsg[0] != '\0')
        ? m_pSettingsMsg
        : "High scores and settings are saved automatically.";
    T2DColor MsgCol = (m_pSettingsMsg != 0 && m_pSettingsMsg[0] != '\0')
        ? UI_COLOR_OK : UI_COLOR_TEXT_DIM;
    UIDrawTextScaled(
        Graphics,
        (int) (nX + nW / 2),
        (int) (nY + nBodyH - 28),
        MsgCol,
        pMsg,
        1,
        C2DGraphics::AlignCenter);

    // Footer
    UIDrawRoundShadow(Graphics, nX, nFooterY, nW, nFooterH, 8u);
    UIDrawRoundRect(Graphics, nX, nFooterY, nW, nFooterH, 8u, UI_COLOR_PANEL_DARK);
    UIDrawRoundTopHighlight(Graphics, nX, nFooterY, nW, nFooterH, 8u);
    UIDrawRoundOutline(Graphics, nX, nFooterY, nW, nFooterH, 8u, UI_COLOR_BORDER);
    {
        unsigned nBtnH = bTall ? 28u : 20u;
        unsigned nBtnY = nFooterY + (nFooterH - nBtnH) / 2u;
        unsigned nLblY = nFooterY + ((nFooterH > UIFontSmall.nLineHeight) ? ((nFooterH - UIFontSmall.nLineHeight) / 2u) : 0u);
        unsigned nCurX = nX + 14u;

        TPadGlyphStyle PadStyle = m_bPortConnected[0] ? m_PortStyle[0] : PadStyleXbox;
        UIDrawPadGlyphPill(Graphics, nCurX, nBtnY, 28, nBtnH, UI_COLOR_ACCENT, UI_COLOR_AMBER, UI_COLOR_BG, PadStyle, 0u, 1);
        nCurX += 36;
        UIDrawTextAA(Graphics, (int) nCurX, (int) nLblY, UI_COLOR_TEXT, "CHANGE", UIFontSmall);
        nCurX += UIMeasureText(UIFontSmall, "CHANGE") + 22u;

        UIDrawPadGlyphPill(Graphics, nCurX, nBtnY, 28, nBtnH, UI_COLOR_PANEL, UI_COLOR_ACCENT, UI_COLOR_AMBER, PadStyle, 1u, 1);
        nCurX += 36;
        UIDrawTextAA(Graphics, (int) nCurX, (int) nLblY, UI_COLOR_TEXT, "BACK", UIFontSmall);
    }
}

void CMenuManager::RenderRemapOverlay(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH)
{
    static const char *s_XboxSteps[ARCADE_PAD_MAP_COUNT] =
    {
        "A (Punch / Button 1)",
        "B (Kick / Button 2)",
        "X (Heavy Punch / Button 3)",
        "Y (Heavy Kick / Button 4)",
        "LB (Block / Heavy Punch)",
        "RB (Run / Heavy Kick)",
        "LT (Extra 1)",
        "RT (Extra 2)",
        "SELECT (Coin / Hold 2s Service)",
        "START (Start / Hold 2s Menu)"
    };
    static const char *s_PSSteps[ARCADE_PAD_MAP_COUNT] =
    {
        "Cross (Punch / Button 1)",
        "Circle (Kick / Button 2)",
        "Square (Heavy Punch / Button 3)",
        "Triangle (Heavy Kick / Button 4)",
        "L1 (Block / Heavy Punch)",
        "R1 (Run / Heavy Kick)",
        "L2 (Extra 1)",
        "R2 (Extra 2)",
        "SHARE (Coin / Hold 2s Service)",
        "OPTIONS (Start / Hold 2s Menu)"
    };
    static const char *s_NintendoSteps[ARCADE_PAD_MAP_COUNT] =
    {
        "B (Punch / Button 1)",
        "A (Kick / Button 2)",
        "Y (Heavy Punch / Button 3)",
        "X (Heavy Kick / Button 4)",
        "L (Block / Heavy Punch)",
        "R (Run / Heavy Kick)",
        "ZL (Extra 1)",
        "ZR (Extra 2)",
        "- (Coin / Hold 2s Service)",
        "+ (Start / Hold 2s Menu)"
    };
    TPadGlyphStyle RemapStyle = (m_nRemapPort < INPUT_MAX_GAMEPADS && m_bPortConnected[m_nRemapPort])
        ? m_PortStyle[m_nRemapPort] : PadStyleXbox;
    const char * const *ppStepNames =
        (RemapStyle == PadStylePlayStation) ? s_PSSteps :
        (RemapStyle == PadStyleNintendo)    ? s_NintendoSteps : s_XboxSteps;

    unsigned nTitleScale = (nW >= 900) ? 2u : 1u;
    unsigned nCardW = (nW > 120) ? (nW - 120) : nW;
    if (nCardW > 760) nCardW = 760;
    unsigned nCardH = (nH >= 500) ? 260u : 176u;
    unsigned nCardX = nX + (nW - nCardW) / 2;
    unsigned nCardY = nY + (nH - nCardH) / 2;

    UIDrawRoundShadow(Graphics, nCardX, nCardY, nCardW, nCardH, 12u);
    UIDrawRoundGradientV(Graphics, nCardX, nCardY, nCardW, nCardH, 12u, UI_COLOR_PANEL, UI_COLOR_PANEL_DARK);
    UIDrawRoundTopHighlight(Graphics, nCardX, nCardY, nCardW, nCardH, 12u);
    UIDrawRoundOutline(Graphics, nCardX, nCardY, nCardW, nCardH, 12u, UI_COLOR_ACCENT);

    UIDrawTextScaled(
        Graphics,
        (int) (nCardX + nCardW / 2),
        (int) (nCardY + ((nH >= 500) ? 30u : 20u)),
        UI_COLOR_ACCENT,
        (m_nRemapPort == 0) ? "REMAP PLAYER 1" : "REMAP PLAYER 2",
        nTitleScale,
        C2DGraphics::AlignCenter);

    UIDrawTextScaled(
        Graphics,
        (int) (nCardX + nCardW / 2),
        (int) (nCardY + ((nH >= 500) ? 84u : 52u)),
        UI_COLOR_TEXT_DIM,
        "Press the button for:",
        1,
        C2DGraphics::AlignCenter);

    const char *pStepName = (m_nRemapStep < ARCADE_PAD_MAP_COUNT)
        ? ppStepNames[m_nRemapStep] : "";
    UIDrawTextFit(
        Graphics,
        nCardX + nCardW / 2,
        nCardY + ((nH >= 500) ? 122u : 82u),
        nCardW - 40,
        UI_COLOR_AMBER,
        pStepName,
        nTitleScale,
        C2DGraphics::AlignCenter);

    char ProgBuf[48];
    ProgBuf[0] = '\0';
    AppendText(ProgBuf, sizeof(ProgBuf), "Step ");
    AppendUnsigned(ProgBuf, sizeof(ProgBuf), m_nRemapStep + 1);
    AppendText(ProgBuf, sizeof(ProgBuf), "/10   |   ESC: Cancel");
    UIDrawTextScaled(
        Graphics,
        (int) (nCardX + nCardW / 2),
        (int) (nCardY + nCardH - 38),
        UI_COLOR_TEXT_DIM,
        ProgBuf,
        1,
        C2DGraphics::AlignCenter);
}

void CMenuManager::RenderAboutPage(
    C2DGraphics &Graphics,
    unsigned nX,
    unsigned nY,
    unsigned nW,
    unsigned nH)
{
    (void) nW;

    Graphics.DrawText(nX + 24, nY + 46, UI_COLOR_ACCENT, "ARCADE OS - BARE-METAL EMULATION SYSTEM");
    Graphics.DrawText(nX + 24, nY + 74, UI_COLOR_TEXT, "Hardware: Raspberry Pi 3 Model B (ARM32)");
    Graphics.DrawText(nX + 24, nY + 96, UI_COLOR_TEXT, "Base: Circle + FatFs + DEFLATE RFC 1951");
#ifdef ARM_ALLOW_MULTI_CORE
    Graphics.DrawText(nX + 24, nY + 118, UI_COLOR_TEXT, "Video: RGB565 Double-Buffer | Blit+Filtros no Core 1");
#else
    Graphics.DrawText(nX + 24, nY + 118, UI_COLOR_TEXT, "Video: Framebuffer RGB565 Double-Buffer + VSync");
#endif
    Graphics.DrawText(nX + 24, nY + 140, UI_COLOR_TEXT, "Audio: HDMI / PWM Stereo S16LE 48 kHz");
#ifdef ARCADEOS_HAS_MAME2003PLUS
    Graphics.DrawText(nX + 24, nY + 162, UI_COLOR_OK, "Core ativo: mame2003-plus FULL (libretro)");
#else
    Graphics.DrawText(nX + 24, nY + 162, UI_COLOR_AMBER, "Core alvo: mame2003-plus (libretro)");
#endif
    Graphics.DrawText(nX + 24, nY + 196, UI_COLOR_TEXT_DIM, "Licenca: GNU General Public License v3.0");

    Graphics.DrawText(
        nX + 14,
        nY + nH - 22,
        UI_COLOR_TEXT_DIM,
        "ESC / B / CIRCLE: VOLTAR");
}

void CMenuManager::Render(C2DGraphics &Graphics)
{
    unsigned nW = Graphics.GetWidth();
    unsigned nH = Graphics.GetHeight();
    unsigned nHeaderH = (nH >= 680) ? 68u : 46u;
    unsigned nPanelX = (nW >= 960) ? 20u : 10u;
    unsigned nPanelY = nHeaderH + 12u;
    unsigned nPanelW = (nW > nPanelX * 2) ? (nW - nPanelX * 2) : nW;
    unsigned nPanelH = (nH > nPanelY + 8u) ? (nH - nPanelY - 8u) : 160u;

    if (m_Page == MenuPageMain)
    {
        RenderFrame(Graphics, "MENU PRINCIPAL");
        RenderMainPage(Graphics, nPanelX, nPanelY, nPanelW, nPanelH);
        return;
    }

    if (m_Page == MenuPageGames)
    {
        RenderFrame(Graphics, "GAMES");
        RenderGamesPage(Graphics, nPanelX, nPanelY, nPanelW, nPanelH);
        return;
    }

    if (m_Page == MenuPageGameDetails)
    {
        char TitleBuf[96];
        TitleBuf[0] = '\0';
        unsigned nSelFile = GetSelectedFileIndex();
        if (m_pInventory != 0 && nSelFile < m_pInventory->nFileCount)
        {
            char FallbackBuf[64];
            const char *pTitle = CGameDB::GetDisplayTitle(
                m_pInventory->Files[nSelFile].Path,
                FallbackBuf,
                sizeof(FallbackBuf));
            char BaseBuf[64];
            FormatTruncated(BaseBuf, sizeof(BaseBuf), pTitle, 44);
            AppendText(TitleBuf, sizeof(TitleBuf), BaseBuf);

            TGameMetadata Meta;
            if (CGameDB::Lookup(m_pInventory->Files[nSelFile].Path, &Meta))
            {
                if (Meta.nYear > 0)
                {
                    AppendText(TitleBuf, sizeof(TitleBuf), " (");
                    AppendUnsigned(TitleBuf, sizeof(TitleBuf), Meta.nYear);
                    AppendText(TitleBuf, sizeof(TitleBuf), ")");
                }
            }
        }
        else
        {
            AppendText(TitleBuf, sizeof(TitleBuf), "DETALHES DA ROM");
        }
        RenderFrame(Graphics, TitleBuf);
        RenderGameDetailsPage(Graphics, nPanelX, nPanelY, nPanelW, nPanelH);
        return;
    }

    if (m_Page == MenuPageSettings)
    {
        RenderFrame(Graphics, "SETTINGS");
        RenderSettingsPage(Graphics, nPanelX, nPanelY, nPanelW, nPanelH);
        if (m_bRemapping)
            RenderRemapOverlay(Graphics, nPanelX, nPanelY, nPanelW, nPanelH);
        return;
    }

    RenderFrame(Graphics, "SOBRE");
    RenderAboutPage(Graphics, nPanelX, nPanelY, nPanelW, nPanelH);
}
