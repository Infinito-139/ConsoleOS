#include "configmanager.h"

#ifdef ARCADEOS_HAS_MAME2003PLUS
#include <wrap_fatfs.h>
#else
#include <fatfs/ff.h>
#endif

#include <string.h>

static const char *s_BtnKeySuffix[ARCADE_PAD_MAP_COUNT] =
{
    "b", "a", "y", "x", "l1", "r1", "l2", "r2", "select", "start"
};

static const unsigned s_DefaultGenericMap[ARCADE_PAD_MAP_COUNT] =
{
    0x002u, // B
    0x001u, // A
    0x010u, // Y
    0x008u, // X
    0x040u, // L1
    0x080u, // R1
    0x100u, // L2
    0x200u, // R2
    0x400u, // Select
    0x800u  // Start
};

static void TrimLine(char *pLine)
{
    unsigned nLen = strlen(pLine);
    while (nLen > 0 && (pLine[nLen - 1] == '\r' || pLine[nLen - 1] == '\n'
        || pLine[nLen - 1] == ' ' || pLine[nLen - 1] == '\t'))
    {
        pLine[--nLen] = '\0';
    }
}

static boolean StrEq(const char *a, const char *b)
{
    return strcmp(a, b) == 0;
}

static const char *FilterToString(TVideoFilter Filter)
{
    switch (Filter)
    {
    case VideoFilterNearest:       return "nearest";
    case VideoFilterBilinear:      return "bilinear";
    case VideoFilterSharpBilinear: return "sharp_bilinear";
    case VideoFilterCRT:           return "crt";
    default:                       return "sharp_bilinear";
    }
}

static TVideoFilter StringToFilter(const char *pValue)
{
    if (StrEq(pValue, "nearest") || StrEq(pValue, "raw") || StrEq(pValue, "0"))
        return VideoFilterNearest;
    if (StrEq(pValue, "bilinear") || StrEq(pValue, "smooth") || StrEq(pValue, "1"))
        return VideoFilterBilinear;
    if (StrEq(pValue, "crt") || StrEq(pValue, "crt-pi") || StrEq(pValue, "3"))
        return VideoFilterCRT;
    return VideoFilterSharpBilinear;
}

static unsigned ParseUint(const char *pText)
{
    if (pText == 0 || pText[0] == '\0')
        return 0;

    if (pText[0] == '0' && (pText[1] == 'x' || pText[1] == 'X'))
    {
        unsigned nVal = 0;
        for (unsigned i = 2; pText[i] != '\0'; i++)
        {
            char c = pText[i];
            unsigned d;
            if (c >= '0' && c <= '9') d = (unsigned) (c - '0');
            else if (c >= 'a' && c <= 'f') d = (unsigned) (c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (unsigned) (c - 'A' + 10);
            else break;
            nVal = (nVal << 4) | d;
        }
        return nVal;
    }

    unsigned nVal = 0;
    for (unsigned i = 0; pText[i] >= '0' && pText[i] <= '9'; i++)
        nVal = nVal * 10u + (unsigned) (pText[i] - '0');
    return nVal;
}

static void AppendText(char *pDest, unsigned nDestSize, const char *pText)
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
    AppendText(pDest, nDestSize, Text);
}

void CConfigManager::SetDefaultPadMap(unsigned pMap[ARCADE_PAD_MAP_COUNT])
{
    if (pMap == 0)
        return;
    for (unsigned i = 0; i < ARCADE_PAD_MAP_COUNT; i++)
        pMap[i] = s_DefaultGenericMap[i];
}

void CConfigManager::SetDefaults(TArcadeConfig *pConfig)
{
    if (pConfig == 0)
        return;

    pConfig->AudioOutput = AudioOutputHDMI;
    pConfig->bAudioMuted = FALSE;
    pConfig->bSwapRB = FALSE;
    pConfig->VideoFilter = VideoFilterSharpBilinear;
    SetDefaultPadMap(pConfig->PadMap[0]);
    SetDefaultPadMap(pConfig->PadMap[1]);
}

boolean CConfigManager::Load(TArcadeConfig *pConfig, const char *pPath)
{
    if (pConfig == 0 || pPath == 0)
        return FALSE;

    SetDefaults(pConfig);

    FIL File;
    if (f_open(&File, pPath, FA_READ) != FR_OK)
        return FALSE;

    char Buf[1024];
    UINT nRead = 0;
    FRESULT Res = f_read(&File, Buf, sizeof(Buf) - 1, &nRead);
    f_close(&File);

    if (Res != FR_OK)
        return FALSE;

    Buf[nRead] = '\0';

    char *pPos = Buf;
    while (*pPos != '\0')
    {
        char *pEnd = pPos;
        while (*pEnd != '\0' && *pEnd != '\n')
            pEnd++;

        char cSaved = *pEnd;
        *pEnd = '\0';

        TrimLine(pPos);

        if (pPos[0] != '\0' && pPos[0] != '#')
        {
            char *pEq = strchr(pPos, '=');
            if (pEq != 0)
            {
                *pEq = '\0';
                char *pKey = pPos;
                char *pVal = pEq + 1;
                TrimLine(pKey);
                while (*pVal == ' ' || *pVal == '\t')
                    pVal++;

                if (StrEq(pKey, "audio_output"))
                {
                    pConfig->AudioOutput = StrEq(pVal, "pwm") ? AudioOutputPWM : AudioOutputHDMI;
                }
                else if (StrEq(pKey, "audio_muted"))
                {
                    pConfig->bAudioMuted = (StrEq(pVal, "1") || StrEq(pVal, "true")) ? TRUE : FALSE;
                }
                else if (StrEq(pKey, "swap_rb"))
                {
                    pConfig->bSwapRB = (StrEq(pVal, "1") || StrEq(pVal, "true")) ? TRUE : FALSE;
                }
                else if (StrEq(pKey, "video_filter"))
                {
                    pConfig->VideoFilter = StringToFilter(pVal);
                }
                else if ((pKey[0] == 'p') && (pKey[1] == '1' || pKey[1] == '2')
                         && strncmp(pKey + 2, "_btn_", 5) == 0)
                {
                    unsigned nPort = (unsigned) (pKey[1] - '1');
                    const char *pSuffix = pKey + 7;
                    for (unsigned i = 0; i < ARCADE_PAD_MAP_COUNT; i++)
                    {
                        if (StrEq(pSuffix, s_BtnKeySuffix[i]))
                        {
                            unsigned nCode = ParseUint(pVal);
                            if (nCode != 0)
                                pConfig->PadMap[nPort][i] = nCode;
                            break;
                        }
                    }
                }
            }
        }

        if (cSaved == '\0')
            break;
        pPos = pEnd + 1;
    }

    return TRUE;
}

boolean CConfigManager::Save(const TArcadeConfig *pConfig, const char *pPath)
{
    if (pConfig == 0 || pPath == 0)
        return FALSE;

    char Buf[768];
    Buf[0] = '\0';

    AppendText(Buf, sizeof(Buf), "# ArcadeOS configuration\n");
    AppendText(Buf, sizeof(Buf), "audio_output=");
    AppendText(Buf, sizeof(Buf), (pConfig->AudioOutput == AudioOutputPWM) ? "pwm\n" : "hdmi\n");
    AppendText(Buf, sizeof(Buf), "audio_muted=");
    AppendText(Buf, sizeof(Buf), pConfig->bAudioMuted ? "1\n" : "0\n");
    AppendText(Buf, sizeof(Buf), "swap_rb=");
    AppendText(Buf, sizeof(Buf), pConfig->bSwapRB ? "1\n" : "0\n");
    AppendText(Buf, sizeof(Buf), "video_filter=");
    AppendText(Buf, sizeof(Buf), FilterToString(pConfig->VideoFilter));
    AppendText(Buf, sizeof(Buf), "\n");

    for (unsigned p = 0; p < 2; p++)
    {
        for (unsigned i = 0; i < ARCADE_PAD_MAP_COUNT; i++)
        {
            AppendText(Buf, sizeof(Buf), (p == 0) ? "p1_btn_" : "p2_btn_");
            AppendText(Buf, sizeof(Buf), s_BtnKeySuffix[i]);
            AppendText(Buf, sizeof(Buf), "=");
            AppendUint(Buf, sizeof(Buf), pConfig->PadMap[p][i]);
            AppendText(Buf, sizeof(Buf), "\n");
        }
    }

    FIL File;
    if (f_open(&File, pPath, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
        return FALSE;

    UINT nLen = strlen(Buf);
    UINT nWritten = 0;
    FRESULT Res = f_write(&File, Buf, nLen, &nWritten);
    f_close(&File);

    return (Res == FR_OK && nWritten == nLen);
}
