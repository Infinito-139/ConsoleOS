#ifndef _arcadeos_inputaction_h
#define _arcadeos_inputaction_h

#include <circle/types.h>
#include <circle/usb/usbgamepad.h>

#include "inputmanager.h"
#include "../configmanager.h"

enum TInputAction
{
    InputActionNone = 0,
    InputActionUp,
    InputActionDown,
    InputActionLeft,
    InputActionRight,
    InputActionConfirm,
    InputActionBack,
    InputActionStart,
    InputActionSelect
};

class CInputActionMapper
{
public:
    CInputActionMapper(void)
    {
        Reset();
    }

    void Reset(void)
    {
        for (unsigned i = 0; i < INPUT_MAX_GAMEPADS; i++)
        {
            m_AxisDirX[i] = 0;
            m_AxisDirY[i] = 0;
        }
    }

    TInputAction MapEvent(
        const TInputEvent *pEvent,
        const CInputManager *pInputManager = 0,
        boolean bIsKnownGamePad = FALSE,
        const unsigned *pCustomMap = 0)
    {
        if (pEvent == 0)
            return InputActionNone;

        if (pEvent->type == InputDeviceDisconnected)
        {
            if (pEvent->device >= 1 && pEvent->device <= INPUT_MAX_GAMEPADS)
            {
                unsigned nIdx = pEvent->device - 1;
                m_AxisDirX[nIdx] = 0;
                m_AxisDirY[nIdx] = 0;
            }
            return InputActionNone;
        }

        // Teclado USB (scan codes HID).
        if (pEvent->type == InputKeyDown)
        {
            switch (pEvent->code)
            {
            case 0x52: // Seta cima
            case 0x1A: // W
                return InputActionUp;

            case 0x51: // Seta baixo
            case 0x16: // S
                return InputActionDown;

            case 0x50: // Seta esquerda
            case 0x04: // A
                return InputActionLeft;

            case 0x4F: // Seta direita
            case 0x07: // D
                return InputActionRight;

            case 0x28: // Enter
            case 0x2C: // Space
                return InputActionConfirm;

            case 0x29: // Escape
            case 0x2A: // Backspace
                return InputActionBack;

            case 0x13: // P
                return InputActionStart;

            case 0x2B: // Tab
                return InputActionSelect;

            default:
                return InputActionNone;
            }
        }

        // Direcional digital (HAT).
        if (pEvent->type == InputHat)
        {
            switch (pEvent->value)
            {
            case 0: return InputActionUp;
            case 2: return InputActionRight;
            case 4: return InputActionDown;
            case 6: return InputActionLeft;
            default: return InputActionNone;
            }
        }

        // Botoes digitais: usa perfil do Circle apenas se o gamepad for conhecido;
        // caso contrario, usa o perfil generico exato (sem colisao com L2/R2).
        if (pEvent->type == InputButtonDown)
        {
            unsigned Button = pEvent->code;

            if (Button == GamePadButtonUp)    return InputActionUp;
            if (Button == GamePadButtonDown)  return InputActionDown;
            if (Button == GamePadButtonLeft)  return InputActionLeft;
            if (Button == GamePadButtonRight) return InputActionRight;

            if (bIsKnownGamePad)
            {
                if (Button == GamePadButtonA)      return InputActionConfirm;
                if (Button == GamePadButtonB)      return InputActionBack;
                if (Button == GamePadButtonStart)  return InputActionStart;
                if (Button == GamePadButtonSelect) return InputActionSelect;
            }
            else
            {
                unsigned nA = (pCustomMap != 0) ? pCustomMap[PadMapA] : 0x1u;
                unsigned nB = (pCustomMap != 0) ? pCustomMap[PadMapB] : 0x2u;
                unsigned nSel = (pCustomMap != 0) ? pCustomMap[PadMapSelect] : 0x400u;
                unsigned nSta = (pCustomMap != 0) ? pCustomMap[PadMapStart] : 0x800u;

                if (Button == nA)   return InputActionConfirm; // A
                if (Button == nB)   return InputActionBack;    // B
                if (Button == nSel) return InputActionSelect;  // Select
                if (Button == nSta) return InputActionStart;   // Start
            }

            return InputActionNone;
        }

        // Eixo analogico esquerdo (eixos 0 = X, 1 = Y) com deadzone/histerese.
        if (pEvent->type == InputAxis
            && pEvent->device >= 1
            && pEvent->device <= INPUT_MAX_GAMEPADS
            && (pEvent->code == 0 || pEvent->code == 1))
        {
            int nMin = GAMEPAD_AXIS_DEFAULT_MINIMUM;
            int nMax = GAMEPAD_AXIS_DEFAULT_MAXIMUM;

            if (pInputManager != 0)
            {
                pInputManager->GetGamePadAxisBounds(
                    pEvent->device,
                    pEvent->code,
                    &nMin,
                    &nMax);
            }

            if (nMax <= nMin)
                return InputActionNone;

            int nCenter = (nMin + nMax) / 2;
            int nHalfSpan = (nMax - nMin) / 2;
            if (nHalfSpan <= 0)
                return InputActionNone;

            int nDelta = pEvent->value - nCenter;
            int nPressThreshold = (nHalfSpan * 60) / 100;
            int nReleaseThreshold = (nHalfSpan * 35) / 100;

            unsigned nIdx = pEvent->device - 1;
            int *pDir = (pEvent->code == 0) ? &m_AxisDirX[nIdx] : &m_AxisDirY[nIdx];

            int nPrev = *pDir;
            int nNew = nPrev;

            if (nDelta >= nPressThreshold)
                nNew = 1;
            else if (nDelta <= -nPressThreshold)
                nNew = -1;
            else if (nDelta > -nReleaseThreshold && nDelta < nReleaseThreshold)
                nNew = 0;

            *pDir = nNew;

            if (nNew != nPrev && nNew != 0)
            {
                if (pEvent->code == 0)
                    return (nNew < 0) ? InputActionLeft : InputActionRight;
                else
                    return (nNew < 0) ? InputActionUp : InputActionDown;
            }
        }

        return InputActionNone;
    }

private:
    int m_AxisDirX[INPUT_MAX_GAMEPADS];
    int m_AxisDirY[INPUT_MAX_GAMEPADS];
};

#endif
