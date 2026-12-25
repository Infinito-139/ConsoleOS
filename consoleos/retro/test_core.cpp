#include "test_core.h"

#include <string.h>

static const unsigned CORE_W = 320;
static const unsigned CORE_H = 240;
static const unsigned CORE_AUDIO_RATE = 48000;
static const unsigned CORE_AUDIO_SAMPLES = CORE_AUDIO_RATE / 60; // 800 frames/frame

#define RGB565(r, g, b) ((uint16_t) ((((r) & 0xF8u) << 8) | (((g) & 0xFCu) << 3) | (((b) & 0xF8u) >> 3)))

static const uint16_t COL_BG     = RGB565(10, 14, 24);
static const uint16_t COL_LINE   = RGB565(42, 58, 90);
static const uint16_t COL_P1     = RGB565(56, 189, 248);
static const uint16_t COL_P2     = RGB565(251, 191, 36);
static const uint16_t COL_BALL   = RGB565(248, 250, 252);
static const uint16_t COL_SCORE  = RGB565(148, 163, 184);

// Minimal 3x5 bitmap font for digits 0-9.
static const uint8_t s_Digits[10][5] =
{
    { 7, 5, 5, 5, 7 },
    { 2, 6, 2, 2, 7 },
    { 7, 1, 7, 4, 7 },
    { 7, 1, 7, 1, 7 },
    { 5, 5, 7, 1, 1 },
    { 7, 4, 7, 1, 7 },
    { 7, 4, 7, 5, 7 },
    { 7, 1, 1, 1, 1 },
    { 7, 5, 7, 5, 7 },
    { 7, 5, 7, 1, 7 }
};

static retro_environment_t        s_Env = 0;
static retro_video_refresh_t      s_Video = 0;
static retro_audio_sample_t       s_AudioSample = 0;
static retro_audio_sample_batch_t s_AudioBatch = 0;
static retro_input_poll_t         s_InputPoll = 0;
static retro_input_state_t        s_InputState = 0;

static uint16_t s_FrameBuf[CORE_W * CORE_H];
static int16_t  s_AudioBuf[CORE_AUDIO_SAMPLES * 2];

static int s_P1Y = 96;
static int s_P2Y = 96;
static int s_BallX = 160;
static int s_BallY = 120;
static int s_BallVX = 3;
static int s_BallVY = 2;
static int s_ScoreP1 = 0;
static int s_ScoreP2 = 0;
static int s_BeepSamplesLeft = 0;
static unsigned s_BeepFreqHz = 440;
static unsigned s_BeepPhase = 0;

static void FillRect(int x, int y, int w, int h, uint16_t Color)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int) CORE_W) w = (int) CORE_W - x;
    if (y + h > (int) CORE_H) h = (int) CORE_H - y;
    if (w <= 0 || h <= 0) return;

    for (int row = y; row < y + h; row++)
    {
        uint16_t *pDst = s_FrameBuf + row * CORE_W + x;
        for (int col = 0; col < w; col++)
            pDst[col] = Color;
    }
}

static void DrawDigit(int x, int y, int Digit, int Scale, uint16_t Color)
{
    if (Digit < 0 || Digit > 9)
        return;

    for (int r = 0; r < 5; r++)
    {
        uint8_t Bits = s_Digits[Digit][r];
        for (int c = 0; c < 3; c++)
        {
            if (Bits & (1u << (2 - c)))
                FillRect(x + c * Scale, y + r * Scale, Scale, Scale, Color);
        }
    }
}

static void DrawScore(int CenterX, int Score, uint16_t Color)
{
    if (Score > 99) Score = 99;
    int Tens = Score / 10;
    int Ones = Score % 10;
    DrawDigit(CenterX - 18, 22, Tens, 4, Color);
    DrawDigit(CenterX + 4, 22, Ones, 4, Color);
}

static void TriggerBeep(unsigned FreqHz, unsigned Ms)
{
    s_BeepFreqHz = FreqHz;
    s_BeepSamplesLeft = (int) ((CORE_AUDIO_RATE * Ms) / 1000u);
}

static void ResetMatch(void)
{
    s_P1Y = 96;
    s_P2Y = 96;
    s_BallX = 160;
    s_BallY = 120;
    s_BallVX = 3;
    s_BallVY = 2;
    s_ScoreP1 = 0;
    s_ScoreP2 = 0;
    s_BeepSamplesLeft = 0;
}

static void core_set_environment(retro_environment_t cb)       { s_Env = cb; }
static void core_set_video_refresh(retro_video_refresh_t cb)   { s_Video = cb; }
static void core_set_audio_sample(retro_audio_sample_t cb)     { s_AudioSample = cb; }
static void core_set_audio_sample_batch(retro_audio_sample_batch_t cb) { s_AudioBatch = cb; }
static void core_set_input_poll(retro_input_poll_t cb)         { s_InputPoll = cb; }
static void core_set_input_state(retro_input_state_t cb)       { s_InputState = cb; }

static unsigned core_api_version(void) { return RETRO_API_VERSION; }

static void core_get_system_info(struct retro_system_info *info)
{
    if (info == 0) return;
    info->library_name = "ArcadeOS TestCore";
    info->library_version = "0.1";
    info->valid_extensions = "";
    info->need_fullpath = 0;
    info->block_extract = 0;
}

static void core_get_system_av_info(struct retro_system_av_info *info)
{
    if (info == 0) return;
    info->geometry.base_width = CORE_W;
    info->geometry.base_height = CORE_H;
    info->geometry.max_width = CORE_W;
    info->geometry.max_height = CORE_H;
    info->geometry.aspect_ratio = 4.0f / 3.0f;
    info->timing.fps = 60.0;
    info->timing.sample_rate = (double) CORE_AUDIO_RATE;
}

static void core_init(void)
{
    if (s_Env != 0)
    {
        enum retro_pixel_format Fmt = RETRO_PIXEL_FORMAT_RGB565;
        s_Env(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &Fmt);

        int NoGame = 1;
        s_Env(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &NoGame);
    }

    ResetMatch();
}

static void core_deinit(void) {}
static void core_reset(void) { ResetMatch(); }
static int core_load_game(const struct retro_game_info *game)
{
    (void) game;
    ResetMatch();
    TriggerBeep(523, 60);
    return 1;
}
static void core_unload_game(void) {}

static void core_run(void)
{
    if (s_InputPoll != 0)
        s_InputPoll();

    // P1 input
    if (s_InputState != 0)
    {
        if (s_InputState(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP))
            s_P1Y -= 4;
        if (s_InputState(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN))
            s_P1Y += 4;

        // P2 input if pressed, otherwise gentle AI tracking
        int16_t P2Up = s_InputState(1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP);
        int16_t P2Down = s_InputState(1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN);
        if (P2Up || P2Down)
        {
            if (P2Up) s_P2Y -= 4;
            if (P2Down) s_P2Y += 4;
        }
        else
        {
            int Target = s_BallY - 22;
            if (s_P2Y + 3 < Target) s_P2Y += 3;
            else if (s_P2Y - 3 > Target) s_P2Y -= 3;
        }
    }

    const int PaddleH = 44;
    if (s_P1Y < 20) s_P1Y = 20;
    if (s_P1Y > (int) CORE_H - PaddleH - 6) s_P1Y = (int) CORE_H - PaddleH - 6;
    if (s_P2Y < 20) s_P2Y = 20;
    if (s_P2Y > (int) CORE_H - PaddleH - 6) s_P2Y = (int) CORE_H - PaddleH - 6;

    // Move ball
    s_BallX += s_BallVX;
    s_BallY += s_BallVY;

    if (s_BallY <= 20)
    {
        s_BallY = 20;
        s_BallVY = -s_BallVY;
        TriggerBeep(330, 30);
    }
    else if (s_BallY >= (int) CORE_H - 12)
    {
        s_BallY = (int) CORE_H - 12;
        s_BallVY = -s_BallVY;
        TriggerBeep(330, 30);
    }

    // Paddle collisions
    if (s_BallVX < 0 && s_BallX <= 22 && s_BallX >= 12
        && s_BallY + 6 >= s_P1Y && s_BallY <= s_P1Y + PaddleH)
    {
        s_BallX = 22;
        s_BallVX = -s_BallVX;
        TriggerBeep(660, 35);
    }
    else if (s_BallVX > 0 && s_BallX + 6 >= (int) CORE_W - 22 && s_BallX <= (int) CORE_W - 12
             && s_BallY + 6 >= s_P2Y && s_BallY <= s_P2Y + PaddleH)
    {
        s_BallX = (int) CORE_W - 28;
        s_BallVX = -s_BallVX;
        TriggerBeep(587, 35);
    }

    // Score
    if (s_BallX < 0)
    {
        s_ScoreP2++;
        s_BallX = 160; s_BallY = 120; s_BallVX = 3;
        TriggerBeep(220, 120);
    }
    else if (s_BallX > (int) CORE_W)
    {
        s_ScoreP1++;
        s_BallX = 160; s_BallY = 120; s_BallVX = -3;
        TriggerBeep(880, 120);
    }

    // Render frame (RGB565)
    for (unsigned i = 0; i < CORE_W * CORE_H; i++)
        s_FrameBuf[i] = COL_BG;

    for (int y = 20; y < (int) CORE_H; y += 12)
        FillRect((int) CORE_W / 2 - 1, y, 2, 6, COL_LINE);

    DrawScore(100, s_ScoreP1, COL_SCORE);
    DrawScore(220, s_ScoreP2, COL_SCORE);
    FillRect(14, s_P1Y, 8, PaddleH, COL_P1);
    FillRect((int) CORE_W - 22, s_P2Y, 8, PaddleH, COL_P2);
    FillRect(s_BallX, s_BallY, 6, 6, COL_BALL);

    if (s_Video != 0)
        s_Video(s_FrameBuf, CORE_W, CORE_H, CORE_W * sizeof(uint16_t));

    // Generate 60 Hz frame audio (800 stereo S16LE frames)
    for (unsigned i = 0; i < CORE_AUDIO_SAMPLES; i++)
    {
        int16_t Sample = 0;
        if (s_BeepSamplesLeft > 0)
        {
            s_BeepPhase += s_BeepFreqHz;
            if (s_BeepPhase >= CORE_AUDIO_RATE)
                s_BeepPhase -= CORE_AUDIO_RATE;
            Sample = (s_BeepPhase < (CORE_AUDIO_RATE / 2u)) ? 3000 : -3000;
            s_BeepSamplesLeft--;
        }
        s_AudioBuf[i * 2] = Sample;
        s_AudioBuf[i * 2 + 1] = Sample;
    }

    if (s_AudioBatch != 0)
        s_AudioBatch(s_AudioBuf, CORE_AUDIO_SAMPLES);
    else if (s_AudioSample != 0)
        s_AudioSample(s_AudioBuf[0], s_AudioBuf[1]);
}

static const retro_core_api s_TestCoreAPI =
{
    core_set_environment,
    core_set_video_refresh,
    core_set_audio_sample,
    core_set_audio_sample_batch,
    core_set_input_poll,
    core_set_input_state,
    core_api_version,
    core_get_system_info,
    core_get_system_av_info,
    core_init,
    core_deinit,
    core_reset,
    core_run,
    core_load_game,
    core_unload_game,
    0
};

const retro_core_api *GetRetroTestCoreAPI(void)
{
    return &s_TestCoreAPI;
}
