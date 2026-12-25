#include "audiomanager.h"

#include <circle/sound/hdmisoundbasedevice.h>
#include <circle/sound/pwmsoundbasedevice.h>
#include <circle/util.h>

static const char FromAudio[] = "AUDIO";

static const unsigned AUDIO_SAMPLE_RATE = 48000;
static const unsigned AUDIO_QUEUE_MS = 100;
static const unsigned AUDIO_TONE_CHUNK_FRAMES = 256;

// 64-entry quarter-wave-derived full-cycle sine LUT scaled to [-8192 .. 8192]
// (comfortable volume without clipping).
static const s16 s_SineLUT[64] =
{
        0,   803,  1598,  2378,  3135,  3861,  4551,  5197,
     5793,  6333,  6812,  7226,  7568,  7838,  8035,  8153,
     8192,  8153,  8035,  7838,  7568,  7226,  6812,  6333,
     5793,  5197,  4551,  3861,  3135,  2378,  1598,   803,
        0,  -803, -1598, -2378, -3135, -3861, -4551, -5197,
    -5793, -6333, -6812, -7226, -7568, -7838, -8035, -8153,
    -8192, -8153, -8035, -7838, -7568, -7226, -6812, -6333,
    -5793, -5197, -4551, -3861, -3135, -2378, -1598,  -803
};

// Fixed-point 16.16 phase step frequencies (C5 = 523 Hz, E5 = 659 Hz, G5 = 784 Hz)
static const unsigned s_ChimeFreqHz[3] = { 523, 659, 784 };
static const unsigned s_ChimeNoteMs = 85;

CAudioManager::CAudioManager(
    CInterruptSystem *pInterrupt,
    CTimer *pTimer,
    CLogger *pLogger)
:
    m_pInterrupt(pInterrupt),
    m_pTimer(pTimer),
    m_pLogger(pLogger),
    m_pSoundDevice(0),
    m_Output(AudioOutputHDMI),
    m_nSampleRate(AUDIO_SAMPLE_RATE),
    m_bReady(FALSE),
    m_bMuted(FALSE),
    m_bToneActive(FALSE),
    m_nToneNote(0),
    m_nToneNoteSamplesLeft(0),
    m_nTonePhase(0),
    m_nTonePhaseStep(0)
{
}

CAudioManager::~CAudioManager(void)
{
    Shutdown();
}

boolean CAudioManager::Initialize(TAudioOutput Output)
{
    return StartDevice(Output);
}

boolean CAudioManager::SetOutput(TAudioOutput Output)
{
    if (Output == m_Output && m_bReady)
        return TRUE;

    StopDevice();
    return StartDevice(Output);
}

void CAudioManager::Shutdown(void)
{
    StopDevice();
}

boolean CAudioManager::StartDevice(TAudioOutput Output)
{
    m_Output = Output;
    m_nSampleRate = AUDIO_SAMPLE_RATE;
    m_bReady = FALSE;
    m_bToneActive = FALSE;

    if (m_pInterrupt == 0)
        return FALSE;

    if (Output == AudioOutputHDMI)
    {
        m_pSoundDevice = new CHDMISoundBaseDevice(m_pInterrupt, m_nSampleRate);
    }
    else
    {
        m_pSoundDevice = new CPWMSoundBaseDevice(m_pInterrupt, m_nSampleRate);
    }

    if (m_pSoundDevice == 0)
    {
        if (m_pLogger != 0)
            m_pLogger->Write(FromAudio, LogError, "Audio allocation failed");
        return FALSE;
    }

    if (!m_pSoundDevice->AllocateQueue(AUDIO_QUEUE_MS))
    {
        if (m_pLogger != 0)
            m_pLogger->Write(FromAudio, LogError, "Audio queue allocation failed");
        delete m_pSoundDevice;
        m_pSoundDevice = 0;
        return FALSE;
    }

    m_pSoundDevice->SetWriteFormat(SoundFormatSigned16, 2);

    if (!m_pSoundDevice->Start())
    {
        if (m_pLogger != 0)
        {
            m_pLogger->Write(
                FromAudio,
                LogWarning,
                "Audio start failed (%s)",
                GetOutputName());
        }
        delete m_pSoundDevice;
        m_pSoundDevice = 0;
        return FALSE;
    }

    m_bReady = TRUE;

    if (m_pLogger != 0)
    {
        m_pLogger->Write(
            FromAudio,
            LogNotice,
            "Audio ready: %s %u Hz S16 stereo",
            GetOutputName(),
            m_nSampleRate);
    }

    return TRUE;
}

void CAudioManager::StopDevice(void)
{
    m_bReady = FALSE;
    m_bToneActive = FALSE;

    if (m_pSoundDevice == 0)
        return;

    m_pSoundDevice->Cancel();

    unsigned nWaited = 0;
    while (m_pSoundDevice->IsActive() && nWaited < 200)
    {
        if (m_pTimer != 0)
            m_pTimer->MsDelay(1);
        nWaited++;
    }

    delete m_pSoundDevice;
    m_pSoundDevice = 0;
}

s16 CAudioManager::SampleSine(unsigned nPhase)
{
    return s_SineLUT[(nPhase >> 16) & 63u];
}

void CAudioManager::TriggerTestTone(void)
{
    if (!m_bReady || m_bMuted)
        return;

    m_bToneActive = TRUE;
    m_nToneNote = 0;
    m_nToneNoteSamplesLeft = (m_nSampleRate * s_ChimeNoteMs) / 1000u;
    m_nTonePhase = 0;
    m_nTonePhaseStep = (unsigned) (((u64) s_ChimeFreqHz[0] * 64u * 65536u) / m_nSampleRate);

    if (m_pLogger != 0)
    {
        m_pLogger->Write(
            FromAudio,
            LogNotice,
            "Audio test chime started (%s)",
            GetOutputName());
    }
}

void CAudioManager::Update(void)
{
    if (!m_bReady || m_pSoundDevice == 0 || !m_bToneActive)
        return;

    if (m_bMuted)
    {
        m_bToneActive = FALSE;
        return;
    }

    unsigned nQueueSize = m_pSoundDevice->GetQueueSizeFrames();
    unsigned nQueueAvail = m_pSoundDevice->GetQueueFramesAvail();

    while (nQueueAvail + AUDIO_TONE_CHUNK_FRAMES <= nQueueSize && m_bToneActive)
    {
        s16 Buffer[AUDIO_TONE_CHUNK_FRAMES * 2];
        unsigned nFrames = 0;

        while (nFrames < AUDIO_TONE_CHUNK_FRAMES && m_bToneActive)
        {
            s16 Sample = SampleSine(m_nTonePhase);
            // Simple linear fade-out at the end of each note to avoid clicks.
            unsigned nFadeSamples = (m_nSampleRate * 10u) / 1000u;
            if (m_nToneNoteSamplesLeft < nFadeSamples && nFadeSamples > 0)
            {
                Sample = (s16) (((int) Sample * (int) m_nToneNoteSamplesLeft) / (int) nFadeSamples);
            }

            Buffer[nFrames * 2] = Sample;
            Buffer[nFrames * 2 + 1] = Sample;
            nFrames++;

            m_nTonePhase += m_nTonePhaseStep;
            m_nToneNoteSamplesLeft--;

            if (m_nToneNoteSamplesLeft == 0)
            {
                m_nToneNote++;
                if (m_nToneNote >= 3)
                {
                    m_bToneActive = FALSE;
                    break;
                }

                m_nToneNoteSamplesLeft = (m_nSampleRate * s_ChimeNoteMs) / 1000u;
                m_nTonePhaseStep =
                    (unsigned) (((u64) s_ChimeFreqHz[m_nToneNote] * 64u * 65536u) / m_nSampleRate);
            }
        }

        if (nFrames > 0)
        {
            m_pSoundDevice->Write(Buffer, nFrames * 2u * sizeof(s16));
            nQueueAvail += nFrames;
        }
    }
}

unsigned CAudioManager::PushSamples(const s16 *pStereoFrames, unsigned nFrames)
{
    if (!m_bReady || m_pSoundDevice == 0 || pStereoFrames == 0 || nFrames == 0)
        return 0;

    if (m_bMuted)
        return nFrames;

    int nBytesWritten = m_pSoundDevice->Write(
        pStereoFrames,
        (size_t) nFrames * 2u * sizeof(s16));

    if (nBytesWritten <= 0)
        return 0;

    return (unsigned) nBytesWritten / (2u * sizeof(s16));
}

void CAudioManager::SetMuted(boolean bMuted)
{
    m_bMuted = bMuted;
    if (bMuted)
        m_bToneActive = FALSE;
}

boolean CAudioManager::IsMuted(void) const
{
    return m_bMuted;
}

TAudioOutput CAudioManager::GetOutput(void) const
{
    return m_Output;
}

const char *CAudioManager::GetOutputName(void) const
{
    return (m_Output == AudioOutputHDMI) ? "HDMI" : "PWM";
}

unsigned CAudioManager::GetSampleRate(void) const
{
    return m_nSampleRate;
}

boolean CAudioManager::IsReady(void) const
{
    return m_bReady;
}

boolean CAudioManager::IsTonePlaying(void) const
{
    return m_bToneActive;
}

unsigned CAudioManager::GetQueueFramesAvail(void) const
{
    if (!m_bReady || m_pSoundDevice == 0)
        return 0;

    return m_pSoundDevice->GetQueueFramesAvail();
}

unsigned CAudioManager::GetQueueSizeFrames(void) const
{
    if (!m_bReady || m_pSoundDevice == 0)
        return 0;

    return m_pSoundDevice->GetQueueSizeFrames();
}
