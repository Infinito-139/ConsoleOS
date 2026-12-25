#include "gamedb.h"

#include <string.h>

static void ExtractRomName(const char *pInput, char *pOut, unsigned nOutSize)
{
    if (pOut == 0 || nOutSize == 0)
        return;

    pOut[0] = '\0';
    if (pInput == 0)
        return;

    const char *pBase = pInput;
    for (unsigned i = 0; pInput[i] != '\0'; i++)
    {
        if (pInput[i] == '/' || pInput[i] == '\\')
            pBase = &pInput[i + 1];
    }

    unsigned nLen = strlen(pBase);
    if (nLen > 4
        && pBase[nLen - 4] == '.'
        && (pBase[nLen - 3] == 'z' || pBase[nLen - 3] == 'Z')
        && (pBase[nLen - 2] == 'i' || pBase[nLen - 2] == 'I')
        && (pBase[nLen - 1] == 'p' || pBase[nLen - 1] == 'P'))
    {
        nLen -= 4;
    }

    if (nLen >= nOutSize)
        nLen = nOutSize - 1;

    for (unsigned i = 0; i < nLen; i++)
    {
        char c = pBase[i];
        if (c >= 'A' && c <= 'Z')
            c = (char) (c + ('a' - 'A'));
        pOut[i] = c;
    }
    pOut[nLen] = '\0';
}

boolean CGameDB::Lookup(const char *pPathOrName, TGameMetadata *pOut)
{
    if (pPathOrName == 0 || pOut == 0 || g_GameDBCount == 0)
        return FALSE;

    char Key[64];
    ExtractRomName(pPathOrName, Key, sizeof(Key));
    if (Key[0] == '\0')
        return FALSE;

    int nLow = 0;
    int nHigh = (int) g_GameDBCount - 1;

    while (nLow <= nHigh)
    {
        int nMid = nLow + ((nHigh - nLow) >> 1);
        const TGameDBRecord *pRec = &g_GameDBRecords[nMid];
        const char *pName = g_GameDBStrings + pRec->nNameOff;
        int nCmp = strcmp(Key, pName);

        if (nCmp == 0)
        {
            pOut->pName = pName;
            pOut->pTitle = g_GameDBStrings + pRec->nDescOff;
            pOut->pManufacturer = g_GameDBStrings + pRec->nMfgOff;
            pOut->pCategory = g_GameDBStrings + pRec->nCatOff;
            pOut->nYear = pRec->nYear;
            pOut->nPlayers = pRec->nPlayers;
            pOut->bClone = (pRec->nFlags & GAMEDB_FLAG_CLONE) != 0;
            pOut->bVertical = (pRec->nFlags & GAMEDB_FLAG_VERTICAL) != 0;
            pOut->bGood = (pRec->nFlags & GAMEDB_FLAG_GOOD) != 0;
            pOut->bFight6 = (pRec->nFlags & GAMEDB_FLAG_FIGHT6) != 0;
            return TRUE;
        }
        else if (nCmp < 0)
        {
            nHigh = nMid - 1;
        }
        else
        {
            nLow = nMid + 1;
        }
    }

    return FALSE;
}

const char *CGameDB::GetDisplayTitle(
    const char *pPathOrName,
    char *pFallbackBuf,
    unsigned nBufSize)
{
    TGameMetadata Meta;
    if (Lookup(pPathOrName, &Meta) && Meta.pTitle != 0 && Meta.pTitle[0] != '\0')
        return Meta.pTitle;

    if (pFallbackBuf != 0 && nBufSize > 0)
    {
        const char *pBase = pPathOrName ? pPathOrName : "";
        for (unsigned i = 0; pPathOrName != 0 && pPathOrName[i] != '\0'; i++)
        {
            if (pPathOrName[i] == '/' || pPathOrName[i] == '\\')
                pBase = &pPathOrName[i + 1];
        }
        strncpy(pFallbackBuf, pBase, nBufSize - 1);
        pFallbackBuf[nBufSize - 1] = '\0';
        return pFallbackBuf;
    }

    return "";
}

unsigned CGameDB::GetCount(void)
{
    return g_GameDBCount;
}
