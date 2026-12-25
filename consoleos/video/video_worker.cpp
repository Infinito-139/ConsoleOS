#include "video_worker.h"

#ifdef ARM_ALLOW_MULTI_CORE

#include <circle/synchronize.h>
#include <circle/util.h>

static u16 s_StageBuf[VIDEO_STAGE_COUNT][VIDEO_STAGE_MAX_W * VIDEO_STAGE_MAX_H] __attribute__((aligned(64)));
static u16 s_WorkerRowBuf[BLIT_MAX_DST_W] __attribute__((aligned(16)));
static u16 s_WorkerHRow0[BLIT_MAX_DST_W] __attribute__((aligned(16)));
static u16 s_WorkerHRow1[BLIT_MAX_DST_W] __attribute__((aligned(16)));
static TBlitCache s_WorkerBlitCache;

CSpinLock CVideoWorker::s_MailboxLock (TASK_LEVEL);

static volatile unsigned s_nParGen = 0;
static void (* volatile s_pParTask)(unsigned) = 0;
static volatile unsigned s_nParDone[4] = { 0, 0, 0, 0 };
static volatile boolean s_bParReady[4] = { FALSE, FALSE, FALSE, FALSE };

void CVideoWorker::RunParallel(void (*pTask)(unsigned nWorkerId))
{
    if (pTask == 0)
        return;

    if (!s_bParReady[2] || !s_bParReady[3])
    {
        pTask(0);
        return;
    }

    s_pParTask = pTask;
    DataMemBarrier();
    unsigned nGen = s_nParGen + 1u;
    s_nParGen = nGen;
    DataMemBarrier();
    SendEvent();

    pTask(0);

    while (s_nParDone[2] != nGen || s_nParDone[3] != nGen)
    {
        WaitForEvent();
    }
    DataMemBarrier();
}

void CVideoWorker::LockMailbox(void)
{
    s_MailboxLock.Acquire();
}

void CVideoWorker::UnlockMailbox(void)
{
    s_MailboxLock.Release();
}

CVideoWorker::CVideoWorker(CMemorySystem *pMemorySystem, CTimer *pTimer)
:
    CMultiCoreSupport(pMemorySystem),
    m_pTimer(pTimer),
    m_bStarted(FALSE),
    m_bCore1Ready(FALSE),
    m_nSubmitSeq(0),
    m_nDoneSeq(0),
    m_nLastBlitUs(0),
    m_nVisiblePage(0)
{
    memset(m_Jobs, 0, sizeof(m_Jobs));
    memset(&s_WorkerBlitCache, 0, sizeof(s_WorkerBlitCache));
}

CVideoWorker::~CVideoWorker(void)
{
}

boolean CVideoWorker::Start(void)
{
    if (m_bStarted)
        return TRUE;

    if (!Initialize())
        return FALSE;

    m_bStarted = TRUE;

    unsigned nWaited = 0;
    while (!m_bCore1Ready && nWaited < 500)
    {
        if (m_pTimer != 0)
            m_pTimer->MsDelay(1);
        nWaited++;
    }

    return m_bCore1Ready;
}

boolean CVideoWorker::IsRunning(void) const
{
    return m_bStarted && m_bCore1Ready;
}

u16 *CVideoWorker::BeginFrameBuffer(void)
{
    // Wait only if all 3 triple-buffer staging slots are still queued on Core 1.
    while ((unsigned) (m_nSubmitSeq - m_nDoneSeq) >= VIDEO_STAGE_COUNT)
    {
        WaitForEvent();
    }

    unsigned nSlot = m_nSubmitSeq % VIDEO_STAGE_COUNT;
    return s_StageBuf[nSlot];
}

void CVideoWorker::SubmitFrame(const TVideoJob &Job)
{
    unsigned nSlot = m_nSubmitSeq % VIDEO_STAGE_COUNT;
    m_Jobs[nSlot] = Job;

    DataMemBarrier();
    m_nSubmitSeq++;
    DataMemBarrier();
    SendEvent();
}

void CVideoWorker::Flush(void)
{
    if (!m_bStarted || !m_bCore1Ready)
        return;

    while (m_nDoneSeq != m_nSubmitSeq)
    {
        WaitForEvent();
    }
}

unsigned CVideoWorker::GetLastBlitUs(void) const
{
    return m_nLastBlitUs;
}

unsigned CVideoWorker::GetVisiblePage(void) const
{
    return m_nVisiblePage;
}

void CVideoWorker::DrawExitBar(
    u8 *pPageBase,
    unsigned nPitchBytes,
    unsigned nDstW,
    unsigned nStartHoldMs)
{
    unsigned nBarW = (nDstW >= 400) ? 300u : (nDstW / 2u);
    unsigned nBarH = 12u;
    unsigned nBarX = (nDstW - nBarW) / 2u;
    unsigned nBarY = 6u;
    unsigned nFillW = (nStartHoldMs >= 3000u) ? nBarW : ((nStartHoldMs * nBarW) / 3000u);

    // MAME logo blue (#00ADEF -> RGB565: 0x057D)
    const u16 ColBorder = 0x057Du;
    const u16 ColBg = 0x0086u;
    const u16 ColFill = 0x057Du;

    for (unsigned y = 0; y < nBarH; y++)
    {
        u16 *pRow = (u16 *) (pPageBase + (nBarY + y) * nPitchBytes) + nBarX;
        for (unsigned x = 0; x < nBarW; x++)
        {
            boolean bEdge = (y == 0 || y == nBarH - 1 || x == 0 || x == nBarW - 1);
            if (bEdge)
                pRow[x] = ColBorder;
            else
                pRow[x] = (x < nFillW) ? ColFill : ColBg;
        }
    }
}

void CVideoWorker::Run(unsigned nCore)
{
    if (nCore == 2 || nCore == 3)
    {
        unsigned nWorkerId = nCore - 1u; // Core 2 -> worker 1, Core 3 -> worker 2
        unsigned nSeenGen = s_nParGen;
        s_bParReady[nCore] = TRUE;
        DataMemBarrier();
        SendEvent();

        for (;;)
        {
            unsigned nGen = s_nParGen;
            if (nGen == nSeenGen)
            {
                WaitForEvent();
                continue;
            }
            DataMemBarrier();
            void (*pTask)(unsigned) = s_pParTask;
            if (pTask != 0)
                pTask(nWorkerId);
            DataMemBarrier();
            s_nParDone[nCore] = nGen;
            nSeenGen = nGen;
            DataMemBarrier();
            SendEvent();
        }
    }

    if (nCore != 1)
    {
        for (;;)
        {
            WaitForInterrupt();
        }
    }

    m_bCore1Ready = TRUE;
    DataMemBarrier();
    SendEvent();

    for (;;)
    {
        unsigned nDone = m_nDoneSeq;
        if (nDone == m_nSubmitSeq)
        {
            WaitForEvent();
            continue;
        }

        DataMemBarrier();
        unsigned nSlot = nDone % VIDEO_STAGE_COUNT;
        const TVideoJob Job = m_Jobs[nSlot];
        const u16 *pSrc = s_StageBuf[nSlot];

        unsigned nStartUs = (m_pTimer != 0) ? m_pTimer->GetClockTicks() : 0;

        if (Job.pFB != 0 && Job.pFBBase != 0 && Job.nDstPitch != 0
            && Job.nSrcW > 0 && Job.nSrcH > 0)
        {
            unsigned nFBSize = Job.pFB->GetSize();
            unsigned nPageBytes = Job.nDstPitch * Job.nDstH;
            unsigned nMaxPagesBySize = (nPageBytes > 0u) ? (nFBSize / nPageBytes) : 1u;
            unsigned nPages = (Job.nVPageCount > 0u) ? Job.nVPageCount : 2u;
            if (nPages > nMaxPagesBySize)
                nPages = (nMaxPagesBySize > 0u) ? nMaxPagesBySize : 1u;
            unsigned nPage = (Job.nFBPage < nPages) ? Job.nFBPage : 0u;

            if (Job.bClearBothPages)
            {
                unsigned nClearBytes = nPageBytes * nPages;
                if (nClearBytes > nFBSize)
                    nClearBytes = nFBSize;
                memset(Job.pFBBase, 0, nClearBytes);
                s_WorkerBlitCache.nSrcW = 0;
            }
            else if (Job.bClearTopStrip)
            {
                for (unsigned p = 0; p < nPages; p++)
                {
                    unsigned nOff = p * nPageBytes;
                    if (nOff + Job.nDstPitch * 22u <= nFBSize)
                        memset(Job.pFBBase + nOff, 0, Job.nDstPitch * 22u);
                }
            }

            unsigned nAspectNum = (Job.nAspectNum > 0u && Job.nAspectDen > 0u) ? Job.nAspectNum : 4u;
            unsigned nAspectDen = (Job.nAspectNum > 0u && Job.nAspectDen > 0u) ? Job.nAspectDen : 3u;
            BlitCachePrepare(
                &s_WorkerBlitCache,
                Job.nSrcW,
                Job.nSrcH,
                Job.nDstW,
                Job.nDstH,
                nAspectNum,
                nAspectDen,
                Job.nFilter);

            u8 *pPageBase = Job.pFBBase + nPage * Job.nDstH * Job.nDstPitch;

            BlitRGB565Fast(
                pPageBase,
                Job.nDstPitch,
                &s_WorkerBlitCache,
                s_WorkerRowBuf,
                s_WorkerHRow0,
                s_WorkerHRow1,
                pSrc,
                Job.nSrcW,
                Job.bSwapRB);

            if (Job.bDrawExitBar)
            {
                DrawExitBar(pPageBase, Job.nDstPitch, Job.nDstW, Job.nStartHoldMs);
            }

            if (m_pTimer != 0)
                m_nLastBlitUs = m_pTimer->GetClockTicks() - nStartUs;

            // Queue page flip BEFORE waiting for VBlank so the VideoCore mailbox
            // round-trip never misses the VBlank edge and flips a full frame late.
            LockMailbox();
            Job.pFB->SetVirtualOffset(0, nPage * Job.nDstH);
            Job.pFB->WaitForVerticalSync();
            m_nVisiblePage = nPage;
            UnlockMailbox();
        }
        else if (m_pTimer != 0)
        {
            m_nLastBlitUs = m_pTimer->GetClockTicks() - nStartUs;
        }

        DataMemBarrier();
        m_nDoneSeq = nDone + 1u;
        DataMemBarrier();
        SendEvent();
    }
}

#endif // ARM_ALLOW_MULTI_CORE
