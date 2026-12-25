#ifndef _arcadeos_audiomanager_h
#define _arcadeos_audiomanager_h

#include <circle/interrupt.h>
#include <circle/logger.h>
#include <circle/sound/soundbasedevice.h>
#include <circle/timer.h>
#include <circle/types.h>

enum TAudioOutput
{
    AudioOutputHDMI = 0,
    AudioOutputPWM
};

class CAudioManager
{
public:
    CAudioManager(
        CInterruptSystem *pInterrupt,
        CTimer *pTimer,
        CLogger *pLogger);
    ~CAudioManager(void);

    boolean Initialize(TAudioOutput Output = AudioOutputHDMI);
    boolean SetOutput(TAudioOutput Output);
    void Shutdown(void);

    // Non-blocking pump for the test chime; call regularly from the main loop.
    void Update(void);

    void TriggerTestTone(void);

    // Pushes interleaved signed 16-bit stereo PCM frames (mame2003-plus native format).
    // Returns number of frames accepted.
    unsigned PushSamples(const s16 *pStereoFrames, unsigned nFrames);

    void SetMuted(boolean bMuted);
    boolean IsMuted(void) const;

    TAudioOutput GetOutput(void) const;
    const char *GetOutputName(void) const;
    unsigned GetSampleRate(void) const;
    boolean IsReady(void) const;
    boolean IsTonePlaying(void) const;

    unsigned GetQueueFramesAvail(void) const;
    unsigned GetQueueSizeFrames(void) const;

private:
    boolean StartDevice(TAudioOutput Output);
    void StopDevice(void);
    static s16 SampleSine(unsigned nPhase);

private:
    CInterruptSystem *m_pInterrupt;
    CTimer *m_pTimer;
    CLogger *m_pLogger;

    CSoundBaseDevice *m_pSoundDevice;
    TAudioOutput m_Output;
    unsigned m_nSampleRate;
    boolean m_bReady;
    boolean m_bMuted;

    // Arcade chime state (C5 -> E5 -> G5)
    boolean m_bToneActive;
    unsigned m_nToneNote;
    unsigned m_nToneNoteSamplesLeft;
    unsigned m_nTonePhase;
    unsigned m_nTonePhaseStep;
};

#endif
