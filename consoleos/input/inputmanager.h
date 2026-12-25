#ifndef _inputmanager_h
#define _inputmanager_h

#include <circle/types.h>
#include <circle/usb/usbgamepad.h>

#define INPUT_QUEUE_SIZE 64
#define INPUT_MAX_GAMEPADS 2

enum TInputEventType
{
    InputKeyDown,
    InputKeyUp,
    InputButtonDown,
    InputButtonUp,
    InputAxis,
    InputHat,
    InputDeviceConnected,
    InputDeviceDisconnected
};

struct TInputEvent
{
    TInputEventType type;
    unsigned char device;
    unsigned char modifiers;
    unsigned code;
    int value;
};

class CInputManager
{
public:
    CInputManager(void);

    void KeyboardStatus(
        unsigned char ucModifiers,
        const unsigned char RawKeys[6]);

    void GamePadConnected(
        unsigned nDeviceIndex,
        const TGamePadState *pState);

    void GamePadDisconnected(unsigned nDeviceIndex);

    void GamePadStatus(
        unsigned nDeviceIndex,
        const TGamePadState *pState);

    boolean GetNextEvent(TInputEvent *pEvent);

    unsigned GetDroppedEvents(void) const;

    boolean GetGamePadAxisBounds(
        unsigned char nDevice,
        unsigned nAxis,
        int *pMin,
        int *pMax) const;

private:
    void PushEvent(const TInputEvent *pEvent);

    static boolean ContainsKey(
        const unsigned char Keys[6],
        unsigned char ucKey);

private:
    TInputEvent m_Events[INPUT_QUEUE_SIZE];

    volatile unsigned m_Head;
    volatile unsigned m_Tail;
    volatile unsigned m_DroppedEvents;

    unsigned char m_LastModifiers;
    unsigned char m_LastKeys[6];

    TGamePadState m_GamePadStates[INPUT_MAX_GAMEPADS];
    boolean m_GamePadConnected[INPUT_MAX_GAMEPADS];
};

#endif
