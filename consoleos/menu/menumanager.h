#ifndef _menumanager_h
#define _menumanager_h

#include <circle/2dgraphics.h>
#include <circle/types.h>

#include "../audio/audiomanager.h"
#include "../input/inputaction.h"
#include "../retro/retro_host.h"
#include "../video/png_loader.h"
#include "../video/ui_draw.h"
#include "../zipreader.h"

enum TMenuPage
{
    MenuPageMain,
    MenuPageGames,
    MenuPageGameDetails,
    MenuPageSettings,
    MenuPageAbout
};

struct TZipVerifyResult
{
    unsigned nTotalEntries;
    unsigned nOkEntries;
    unsigned nFailedEntries;
    unsigned nSkippedEntries;
    unsigned nTotalBytes;
    unsigned nElapsedMs;
};

typedef boolean (*TZipVerifyCallback)(
    void *pContext,
    unsigned nFileIndex,
    TZipVerifyResult *pResult);

typedef void (*TLaunchCoreCallback)(void *pContext);
typedef void (*TLaunchGameCallback)(void *pContext, unsigned nFileIndex);
typedef void (*TSettingsChangedCallback)(void *pContext);
typedef void (*TSystemActionCallback)(void *pContext);

class CMenuManager
{
public:
    CMenuManager(void);

    void SetZipInventory(const TZipInventory *pInventory);
    void SetZipVerifyCallback(TZipVerifyCallback pCallback, void *pContext);
    void SetAudioManager(CAudioManager *pAudio);
    void SetRetroHost(CRetroHost *pRetroHost);
    void SetLaunchTestCoreCallback(TLaunchCoreCallback pCallback, void *pContext);
    void SetLaunchGameCallback(TLaunchGameCallback pCallback, void *pContext);
    void SetSettingsChangedCallback(TSettingsChangedCallback pCallback, void *pContext);
    void SetScanGamesCallback(TSystemActionCallback pCallback, void *pContext);
    void SetSettingsMessage(const char *pMsg);
    void SetRestartCallback(TSystemActionCallback pCallback, void *pContext);
    void SetShutdownCallback(TSystemActionCallback pCallback, void *pContext);
    void SetPortIsKnownGamePad(unsigned nPort, boolean bIsKnown);
    void SetGamepadConnected(unsigned nPort, boolean bConnected);
    void SetGamepadStyle(unsigned nPort, TPadGlyphStyle Style);

    boolean HandleAction(TInputAction Action);
    boolean HandleEvent(const TInputEvent *pEvent, const CInputManager *pInputManager = 0);
    boolean IsRemapping(void) const;
    boolean HandleRemapEvent(const TInputEvent *pEvent);
    void Render(C2DGraphics &Graphics);

private:
    unsigned GetGameListCount(void) const;
    unsigned GetSelectedFileIndex(void) const;
    unsigned GetGameEntriesCount(unsigned nFileIndex) const;
    void RebuildSortedOrder(void);
    static int CompareStringsNoCase(const char *a, const char *b);
    unsigned GetEntryGlobalIndex(unsigned nFileIndex, unsigned nLocalIndex) const;
    const char *GetZipMethodBadge(unsigned nFileIndex, T2DColor *pColor) const;
    static const char *GetBaseName(const char *pPath);
    static void AppendText(char *pDest, unsigned nDestSize, const char *pText);
    static void AppendUnsigned(char *pDest, unsigned nDestSize, unsigned nValue);
    static void FormatTruncated(char *pDest, unsigned nDestSize, const char *pText, unsigned nMaxChars);

    void MoveSelection(int nDirection);
    void ChangePage(int nDirection);
    void ConfirmSelection(void);
    void ToggleSetting(void);
    void GoBack(void);

    void RenderFrame(C2DGraphics &Graphics, const char *pPageTitle);
    void RenderMainPage(C2DGraphics &Graphics, unsigned nX, unsigned nY, unsigned nW, unsigned nH);
    void RenderGamesPage(C2DGraphics &Graphics, unsigned nX, unsigned nY, unsigned nW, unsigned nH);
    void RenderGameDetailsPage(C2DGraphics &Graphics, unsigned nX, unsigned nY, unsigned nW, unsigned nH);
    void RenderSettingsPage(C2DGraphics &Graphics, unsigned nX, unsigned nY, unsigned nW, unsigned nH);
    void RenderRemapOverlay(C2DGraphics &Graphics, unsigned nX, unsigned nY, unsigned nW, unsigned nH);
    void RenderAboutPage(C2DGraphics &Graphics, unsigned nX, unsigned nY, unsigned nW, unsigned nH);

private:
    TMenuPage m_Page;
    unsigned m_Selection;
    unsigned m_GameSelection;
    unsigned m_EntrySelection;
    unsigned m_SettingsSelection;
    unsigned m_LastVisibleRows;
    unsigned m_SortedOrder[ZIP_INVENTORY_MAX_FILES];

    const TZipInventory *m_pInventory;
    TZipVerifyCallback m_pVerifyCallback;
    void *m_pVerifyContext;
    TLaunchCoreCallback m_pLaunchTestCore;
    TLaunchGameCallback m_pLaunchGame;
    void *m_pLaunchContext;
    void *m_pLaunchGameContext;
    TSettingsChangedCallback m_pSettingsChanged;
    void *m_pSettingsChangedContext;
    TSystemActionCallback m_pScanGamesCallback;
    void *m_pScanGamesContext;
    TSystemActionCallback m_pRestartCallback;
    void *m_pRestartContext;
    TSystemActionCallback m_pShutdownCallback;
    void *m_pShutdownContext;
    CAudioManager *m_pAudio;
    CRetroHost *m_pRetroHost;

    boolean m_bHasVerifyResult;
    unsigned m_nVerifyFileIndex;
    TZipVerifyResult m_VerifyResult;

    boolean m_bPortKnownGamePad[INPUT_MAX_GAMEPADS];
    boolean m_bPortConnected[INPUT_MAX_GAMEPADS];
    TPadGlyphStyle m_PortStyle[INPUT_MAX_GAMEPADS];
    boolean m_bRemapping;
    unsigned m_nRemapPort;
    unsigned m_nRemapStep;
    unsigned m_TempRemap[ARCADE_PAD_MAP_COUNT];
    const char *m_pSettingsMsg;
    unsigned m_nThumbFileIndex;
    TThumbImage m_Thumb;
    CInputActionMapper m_ActionMapper;
};

#endif
