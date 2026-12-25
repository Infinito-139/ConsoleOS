#include "inputmanager.h"

#include <circle/synchronize.h>
#include <circle/util.h>
#include <string.h>

CInputManager::CInputManager(void)
:
    m_Head(0),
    m_Tail(0),
    m_DroppedEvents(0),
    m_LastModifiers(0)
{
    memset(m_LastKeys, 0, sizeof(m_LastKeys));
    memset(m_GamePadStates, 0, sizeof(m_GamePadStates));
    memset(m_GamePadConnected, 0, sizeof(m_GamePadConnected));
    memset(m_Events, 0, sizeof(m_Events));
}

void CInputManager::PushEvent(const TInputEvent *pEvent)
{
    unsigned nHead = m_Head;
    unsigned nNext = (nHead + 1) % INPUT_QUEUE_SIZE;

    if (nNext == m_Tail)
    {
        m_DroppedEvents++;
        return;
    }

    m_Events[nHead] = *pEvent;
    DataMemBarrier();
    m_Head = nNext;
}

boolean CInputManager::GetNextEvent(TInputEvent *pEvent)
{
    unsigned nTail = m_Tail;

    if (pEvent == 0 || nTail == m_Head)
    {
        return FALSE;
    }

    DataMemBarrier();
    *pEvent = m_Events[nTail];
    DataMemBarrier();

    m_Tail = (nTail + 1) % INPUT_QUEUE_SIZE;

    return TRUE;
}

unsigned CInputManager::GetDroppedEvents(void) const
{
    return m_DroppedEvents;
}

boolean CInputManager::GetGamePadAxisBounds(
    unsigned char nDevice,
    unsigned nAxis,
    int *pMin,
    int *pMax) const
{
    if (pMin == 0 || pMax == 0)
        return FALSE;

    *pMin = GAMEPAD_AXIS_DEFAULT_MINIMUM;
    *pMax = GAMEPAD_AXIS_DEFAULT_MAXIMUM;

    if (nDevice < 1 || nDevice > INPUT_MAX_GAMEPADS)
        return FALSE;

    unsigned nIndex = nDevice - 1;
    if (!m_GamePadConnected[nIndex])
        return FALSE;

    const TGamePadState *pState = &m_GamePadStates[nIndex];
    if ((int) nAxis >= pState->naxes)
        return FALSE;

    *pMin = pState->axes[nAxis].minimum;
    *pMax = pState->axes[nAxis].maximum;
    return TRUE;
}

boolean CInputManager::ContainsKey(
    const unsigned char Keys[6],
    unsigned char ucKey)
{
    for (unsigned i = 0; i < 6; i++)
    {
        if (Keys[i] == ucKey)
        {
            return TRUE;
        }
    }

    return FALSE;
}

void CInputManager::KeyboardStatus(
    unsigned char ucModifiers,
    const unsigned char RawKeys[6])
{
    TInputEvent Event;

    Event.device = 0;
    Event.modifiers = ucModifiers;
    Event.value = 0;

    // Modificadores USB HID: Ctrl, Shift, Alt e GUI.
    unsigned char ChangedModifiers =
        m_LastModifiers ^ ucModifiers;

    for (unsigned i = 0; i < 8; i++)
    {
        unsigned char Mask = 1 << i;

        if (ChangedModifiers & Mask)
        {
            Event.code = 0xE0 + i;

            Event.type = (ucModifiers & Mask)
                       ? InputKeyDown
                       : InputKeyUp;

            PushEvent(&Event);
        }
    }

    // Teclas que foram soltas.
    for (unsigned i = 0; i < 6; i++)
    {
        unsigned char Key = m_LastKeys[i];

        if (Key == 0 || Key == 1)
        {
            continue;
        }

        if (!ContainsKey(RawKeys, Key))
        {
            Event.type = InputKeyUp;
            Event.code = Key;

            PushEvent(&Event);
        }
    }

    // Teclas que foram pressionadas.
    for (unsigned i = 0; i < 6; i++)
    {
        unsigned char Key = RawKeys[i];

        if (Key == 0 || Key == 1)
        {
            continue;
        }

        if (!ContainsKey(m_LastKeys, Key))
        {
            Event.type = InputKeyDown;
            Event.code = Key;

            PushEvent(&Event);
        }
    }

    m_LastModifiers = ucModifiers;
    memcpy(m_LastKeys, RawKeys, sizeof(m_LastKeys));
}

void CInputManager::GamePadConnected(
    unsigned nDeviceIndex,
    const TGamePadState *pState)
{
    if (nDeviceIndex >= INPUT_MAX_GAMEPADS || pState == 0)
    {
        return;
    }

    memcpy(
        &m_GamePadStates[nDeviceIndex],
        pState,
        sizeof(TGamePadState));

    m_GamePadConnected[nDeviceIndex] = TRUE;

    TInputEvent Event;

    Event.type = InputDeviceConnected;
    Event.device = nDeviceIndex + 1;
    Event.modifiers = 0;
    Event.code = 0;
    Event.value = 0;

    PushEvent(&Event);
}

void CInputManager::GamePadDisconnected(unsigned nDeviceIndex)
{
    if (nDeviceIndex >= INPUT_MAX_GAMEPADS)
    {
        return;
    }

    if (!m_GamePadConnected[nDeviceIndex])
    {
        return;
    }

    TInputEvent Event;

    Event.type = InputDeviceDisconnected;
    Event.device = nDeviceIndex + 1;
    Event.modifiers = 0;
    Event.code = 0;
    Event.value = 0;

    PushEvent(&Event);

    m_GamePadConnected[nDeviceIndex] = FALSE;

    memset(
        &m_GamePadStates[nDeviceIndex],
        0,
        sizeof(TGamePadState));
}

void CInputManager::GamePadStatus(
    unsigned nDeviceIndex,
    const TGamePadState *pState)
{
    if (nDeviceIndex >= INPUT_MAX_GAMEPADS ||
        pState == 0 ||
        !m_GamePadConnected[nDeviceIndex])
    {
        return;
    }

    TGamePadState *pOld = &m_GamePadStates[nDeviceIndex];

    TInputEvent Event;

    Event.device = nDeviceIndex + 1;
    Event.modifiers = 0;

    // Alterações dos botões.
    unsigned ChangedButtons =
        pOld->buttons ^ pState->buttons;

    for (unsigned Bit = 1; Bit != 0; Bit <<= 1)
    {
        if (ChangedButtons & Bit)
        {
            Event.type = (pState->buttons & Bit)
                       ? InputButtonDown
                       : InputButtonUp;

            Event.code = Bit;
            Event.value = 0;

            PushEvent(&Event);
        }
    }

    // Alterações dos eixos analógicos.
    for (int i = 0; i < pState->naxes; i++)
    {
        if (i >= pOld->naxes ||
            pOld->axes[i].value != pState->axes[i].value)
        {
            Event.type = InputAxis;
            Event.code = i;
            Event.value = pState->axes[i].value;

            PushEvent(&Event);
        }
    }

    // Alterações do direcional digital (HAT).
    for (int i = 0; i < pState->nhats; i++)
    {
        if (i >= pOld->nhats ||
            pOld->hats[i] != pState->hats[i])
        {
            Event.type = InputHat;
            Event.code = i;
            Event.value = pState->hats[i];

            PushEvent(&Event);
        }
    }

    memcpy(pOld, pState, sizeof(TGamePadState));
}
