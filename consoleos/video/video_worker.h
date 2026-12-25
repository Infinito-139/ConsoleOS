#ifndef _arcadeos_video_worker_h
#define _arcadeos_video_worker_h

#include <circle/bcmframebuffer.h>
#include <circle/multicore.h>
#include <circle/spinlock.h>
#include <circle/timer.h>
#include <circle/types.h>

#include "video_blit.h"

#ifdef ARM_ALLOW_MULTI_CORE

#define VIDEO_STAGE_MAX_W 640u
#define VIDEO_STAGE_MAX_H 480u
#define VIDEO_STAGE_COUNT 3u

struct TVideoJob
{
    CBcmFrameBuffer *pFB;
    u8 *pFBBase;
    unsigned nDstW;
    unsigned nDstH;
    unsigned nDstPitch;
    unsigned nFBPage;
    unsigned nVPageCount;
    boolean bClearBothPages;
    boolean bClearTopStrip;

    unsigned nSrcW;
    unsigned nSrcH;
    unsigned nAspectNum;
    unsigned nAspectDen;
    unsigned nFilter;
    boolean bSwapRB;
    boolean bDrawExitBar;
    unsigned nStartHoldMs;
};

// Dedicated Core 1 worker that executes 4:3 scaling, Raw / Sharp / Smooth / CRT
// filtering, and VSync triple-buffered page flipping in parallel with Core 0.
class CVideoWorker : public CMultiCoreSupport
{
public:
    CVideoWorker(CMemorySystem *pMemorySystem, CTimer *pTimer);
    ~CVideoWorker(void);

    boolean Start(void);

    // Acquires the next free ping-pong staging buffer (VIDEO_STAGE_MAX_W * H).
    u16 *BeginFrameBuffer(void);

    // Submits the filled staging buffer + metadata to Core 1 (non-blocking
    // unless both ping-pong buffers are still in flight).
    void SubmitFrame(const TVideoJob &Job);

    // Waits until Core 1 has finished all queued frames.
    void Flush(void);

    unsigned GetLastBlitUs(void) const;
    unsigned GetVisiblePage(void) const;
    boolean IsRunning(void) const;

    // Guards shared COHERENT_SLOT_PROP_MAILBOX access between Core 0 and Core 1.
    static void LockMailbox(void);
    static void UnlockMailbox(void);
    static void RunParallel(void (*pTask)(unsigned nWorkerId));

protected:
    void Run(unsigned nCore) override;

private:
    static void DrawExitBar(
        u8 *pPageBase,
        unsigned nPitchBytes,
        unsigned nDstW,
        unsigned nStartHoldMs);

private:
    CTimer *m_pTimer;

    volatile boolean m_bStarted;
    volatile boolean m_bCore1Ready;
    volatile unsigned m_nSubmitSeq;
    volatile unsigned m_nDoneSeq;
    volatile unsigned m_nLastBlitUs;
    volatile unsigned m_nVisiblePage;

    TVideoJob m_Jobs[VIDEO_STAGE_COUNT];
    static CSpinLock s_MailboxLock;
};

#endif // ARM_ALLOW_MULTI_CORE

#endif
