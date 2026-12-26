/*
 * ConsoleOS v0.2 — Minimal KMS/DRM + GLES2 Frontend & Libretro Loader
 *
 * Boots directly to full-screen HDMI (zero X11/Wayland) on Raspberry Pi 3B
 * using SDL2 KMSDRM + Mesa vc4 OpenGL ES 2.0 + ALSA + evdev gamepads.
 */
#include <SDL.h>
#include <GLES2/gl2.h>
#include <dirent.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <GLES2/gl2ext.h>

#define DATA_DIR "/data"
#define MEDIA_DIR "/media"
#define MAX_ROMS 1024
#define MAX_USB_DRIVES 16
#define PATH_MAX_LEN 512

typedef struct {
    char name[256];
    char path[PATH_MAX_LEN];
    bool is_usb;
} rom_entry_t;

/* Minimal libretro ABI types (API v1) */
#define RETRO_ENVIRONMENT_GET_CAN_DUPE          3
#define RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY  9
#define RETRO_ENVIRONMENT_SET_PIXEL_FORMAT     10
#define RETRO_ENVIRONMENT_SET_HW_RENDER        14
#define RETRO_ENVIRONMENT_GET_VARIABLE         15
#define RETRO_ENVIRONMENT_SET_VARIABLES        16
#define RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE  17
#define RETRO_ENVIRONMENT_GET_LOG_INTERFACE    27
#define RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY   31
#define RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER 56
#define RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK 62

typedef void (*retro_audio_buffer_status_callback_t)(bool active, unsigned occupancy, bool underrun_likely);
struct retro_audio_buffer_status_callback {
    retro_audio_buffer_status_callback_t callback;
};

#define RETRO_HW_FRAME_BUFFER_VALID ((const void *)(intptr_t)-1)
#define RETRO_HW_CONTEXT_OPENGLES2  2
#define RETRO_HW_CONTEXT_OPENGLES3  3

#define RETRO_PIXEL_FORMAT_0RGB1555 0
#define RETRO_PIXEL_FORMAT_XRGB8888 1
#define RETRO_PIXEL_FORMAT_RGB565   2

#define RETRO_DEVICE_JOYPAD 1
#define RETRO_DEVICE_ANALOG 5
#define RETRO_DEVICE_INDEX_ANALOG_LEFT 0
#define RETRO_DEVICE_ID_ANALOG_X 0
#define RETRO_DEVICE_ID_ANALOG_Y 1
#define RETRO_DEVICE_ID_JOYPAD_B      0
#define RETRO_DEVICE_ID_JOYPAD_Y      1
#define RETRO_DEVICE_ID_JOYPAD_SELECT 2
#define RETRO_DEVICE_ID_JOYPAD_START  3
#define RETRO_DEVICE_ID_JOYPAD_UP     4
#define RETRO_DEVICE_ID_JOYPAD_DOWN   5
#define RETRO_DEVICE_ID_JOYPAD_LEFT   6
#define RETRO_DEVICE_ID_JOYPAD_RIGHT  7
#define RETRO_DEVICE_ID_JOYPAD_A      8
#define RETRO_DEVICE_ID_JOYPAD_X      9
#define RETRO_DEVICE_ID_JOYPAD_L      10
#define RETRO_DEVICE_ID_JOYPAD_R      11

#define RETRO_MEMORY_SAVE_RAM 0

typedef void (*retro_hw_context_reset_t)(void);
typedef uintptr_t (*retro_hw_get_current_framebuffer_t)(void);
typedef void *(*retro_proc_address_t)(void);
typedef retro_proc_address_t (*retro_hw_get_proc_address_t)(const char *sym);

struct retro_hw_render_callback {
    unsigned context_type;
    retro_hw_context_reset_t context_reset;
    retro_hw_get_current_framebuffer_t get_current_framebuffer;
    retro_hw_get_proc_address_t get_proc_address;
    bool depth;
    bool stencil;
    bool bottom_left_origin;
    unsigned version_major;
    unsigned version_minor;
    bool cache_context;
    retro_hw_context_reset_t context_destroy;
    bool debug_context;
};

struct retro_log_callback {
    void (*log)(int level, const char *fmt, ...);
};

struct retro_variable {
    const char *key;
    const char *value;
};

#define MAX_VARS 128
typedef struct {
    char key[64];
    char value[64];
} stored_var_t;
static stored_var_t g_vars[MAX_VARS];
static int g_num_vars = 0;

struct retro_game_info {
    const char *path;
    const void *data;
    size_t size;
    const char *meta;
};

struct retro_game_geometry {
    unsigned base_width;
    unsigned base_height;
    unsigned max_width;
    unsigned max_height;
    float aspect_ratio;
};

struct retro_system_timing {
    double fps;
    double sample_rate;
};

struct retro_system_av_info {
    struct retro_game_geometry geometry;
    struct retro_system_timing timing;
};

struct retro_system_info {
    const char *library_name;
    const char *library_version;
    const char *valid_extensions;
    bool need_fullpath;
    bool block_extract;
};

typedef bool (*retro_env_t)(unsigned cmd, void *data);
typedef void (*retro_video_t)(const void *data, unsigned w, unsigned h, size_t pitch);
typedef void (*retro_audio_t)(int16_t left, int16_t right);
typedef size_t (*retro_audio_batch_t)(const int16_t *data, size_t frames);
typedef void (*retro_input_poll_t)(void);
typedef int16_t (*retro_input_state_t)(unsigned port, unsigned device, unsigned index, unsigned id);

typedef struct {
    const char *id;
    const char *name;
    const char *core;
} system_def_t;

static const system_def_t g_systems[] = {
    { "n64",       "Nintendo 64",     "mupen64plus_libretro.so" },
    { "psx",       "PlayStation 1",   "pcsx_rearmed_libretro.so" },
    { "snes",      "Super Nintendo",  "snes9x2010_libretro.so" },
    { "nes",       "Nintendo NES",    "nestopia_libretro.so" },
    { "gba",       "Game Boy Adv",    "mgba_libretro.so" },
    { "gbc",       "Game Boy Color",  "gambatte_libretro.so" },
    { "gb",        "Game Boy",        "gambatte_libretro.so" },
    { "megadrive", "Mega Drive",      "picodrive_libretro.so" },
    { "sms",       "Master System",   "picodrive_libretro.so" },
    { "sega32x",   "Sega 32X",        "picodrive_libretro.so" },
    { "segacd",    "Sega CD",         "picodrive_libretro.so" },
    { "atari2600", "Atari 2600",      "stella2014_libretro.so" },
};
static const int NUM_SYSTEMS = (int)(sizeof(g_systems) / sizeof(g_systems[0]));

/* Compact 5x7 ASCII bitmap font (32..95) — zero external font files required */
static const uint8_t g_font5x7[64][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},{0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},{0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00},{0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},{0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},{0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},{0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E},{0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},{0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40},{0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63},{0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},{0x40,0x40,0x40,0x40,0x40},
};

static uint32_t g_ui_fb[640 * 360];
static GLuint g_tex = 0;
static unsigned g_tex_w = 0, g_tex_h = 0;
static GLenum g_tex_fmt = GL_RGBA, g_tex_type = GL_UNSIGNED_BYTE;
static GLuint g_prog = 0;
static GLint g_pos_loc = 0, g_uv_loc = 0, g_tex_loc = 0;
static float g_game_aspect = 0.0f;

/* Lock-friendly stereo S16 ringbuffer for click-free audio */
#define AUDIO_RING_FRAMES 16384
static int16_t g_aud_ring[AUDIO_RING_FRAMES * 2];
static volatile unsigned g_aud_r = 0, g_aud_w = 0;
static int16_t g_aud_last_l = 0, g_aud_last_r = 0;

static unsigned aud_ring_used(void) {
    unsigned r = g_aud_r, w = g_aud_w;
    return (w >= r) ? (w - r) : (AUDIO_RING_FRAMES - r + w);
}

static void sdl_audio_pull_cb(void *userdata, Uint8 *stream, int len) {
    (void)userdata;
    int16_t *out = (int16_t *)stream;
    unsigned frames = (unsigned)(len / 4);
    unsigned r = g_aud_r, w = g_aud_w;
    for (unsigned i = 0; i < frames; i++) {
        if (r != w) {
            int16_t l = g_aud_ring[r * 2];
            int16_t rv = g_aud_ring[r * 2 + 1];
            out[i * 2] = l;
            out[i * 2 + 1] = rv;
            g_aud_last_l = l;
            g_aud_last_r = rv;
            r = (r + 1) % AUDIO_RING_FRAMES;
        } else {
            /* Gentle decay to zero on underrun instead of hard pop */
            g_aud_last_l = (int16_t)((g_aud_last_l * 31) / 32);
            g_aud_last_r = (int16_t)((g_aud_last_r * 31) / 32);
            out[i * 2] = g_aud_last_l;
            out[i * 2 + 1] = g_aud_last_r;
        }
    }
    g_aud_r = r;
}
static SDL_Window *g_win = NULL;
static SDL_GLContext g_gl = NULL;
static SDL_AudioDeviceID g_audio = 0;
static SDL_GameController *g_pad = NULL;

static int g_pixel_fmt = RETRO_PIXEL_FORMAT_RGB565;
static uint32_t g_conv_buf[1024 * 1024];
static uint8_t g_pad_state[16];
static int16_t g_analog_lx = 0, g_analog_ly = 0;
static bool g_quit_core = false;

static bool g_hw_active = false;
static struct retro_hw_render_callback g_hw_cb;
static GLuint g_hw_fbo = 0, g_hw_tex = 0, g_hw_rbo = 0;
static unsigned g_hw_w = 0, g_hw_h = 0;
static unsigned g_vid_calls = 0, g_vid_null = 0, g_vid_hw = 0, g_vid_sw = 0;
static unsigned g_run_calls = 0;
static retro_audio_buffer_status_callback_t g_aud_status_cb = NULL;
static bool g_aud_started = false;
static unsigned g_aud_target_frames = 4096;
static unsigned g_aud_prebuf_frames = 3072;
static int g_hw_logged = 0;

static void sync_log_to_usb(void);

static void hw_fbo_ensure(unsigned w, unsigned h) {
    if (w == 0) w = 640;
    if (h == 0) h = 480;
    if (g_hw_fbo && g_hw_w == w && g_hw_h == h) return;
    if (!g_hw_fbo) glGenFramebuffers(1, &g_hw_fbo);
    if (!g_hw_tex) glGenTextures(1, &g_hw_tex);
    if (!g_hw_rbo) glGenRenderbuffers(1, &g_hw_rbo);
    glBindTexture(GL_TEXTURE_2D, g_hw_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindRenderbuffer(GL_RENDERBUFFER, g_hw_rbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_hw_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_hw_tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
    if (g_hw_cb.stencil) {
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8_OES, (GLsizei)w, (GLsizei)h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_hw_rbo);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_hw_rbo);
    } else if (g_hw_cb.depth) {
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, (GLsizei)w, (GLsizei)h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_hw_rbo);
    }
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE && g_hw_cb.stencil) {
        fprintf(stderr, "HW FBO DEPTH24_STENCIL8 incomplete (0x%x), falling back to DEPTH16\n", st);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, (GLsizei)w, (GLsizei)h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_hw_rbo);
        st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    }
    fprintf(stderr, "HW FBO %ux%u (depth=%d stencil=%d bl=%d) status=0x%x\n",
            w, h, g_hw_cb.depth, g_hw_cb.stencil, g_hw_cb.bottom_left_origin, st);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_hw_w = w; g_hw_h = h;
}

static uintptr_t hw_get_current_fb(void) {
    return (uintptr_t)g_hw_fbo;
}

static retro_proc_address_t hw_get_proc_addr(const char *sym) {
    return (retro_proc_address_t)SDL_GL_GetProcAddress(sym);
}

static void core_log_cb(int level, const char *fmt, ...) {
    (void)level;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

static void draw_rect(int x, int y, int w, int h, uint32_t col) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > 640) w = 640 - x;
    if (y + h > 360) h = 360 - y;
    for (int py = y; py < y + h; py++) {
        uint32_t *row = &g_ui_fb[py * 640];
        for (int px = x; px < x + w; px++) row[px] = col;
    }
}

static void draw_text(int x, int y, const char *s, uint32_t col, int scale) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c < 32 || c > 95) c = 32;
        const uint8_t *g = g_font5x7[c - 32];
        for (int cx = 0; cx < 5; cx++)
            for (int cy = 0; cy < 7; cy++)
                if (g[cx] & (1u << cy))
                    draw_rect(x + cx * scale, y + cy * scale, scale, scale, col);
        x += 6 * scale;
    }
}

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    return sh;
}

static void init_gl(void) {
    static const char *vs =
        "attribute vec2 aPos; attribute vec2 aUv; varying vec2 vUv;"
        "void main(){ vUv = aUv; gl_Position = vec4(aPos, 0.0, 1.0); }";
    static const char *fs =
        "precision mediump float; varying vec2 vUv; uniform sampler2D uTex;"
        "void main(){ gl_FragColor = texture2D(uTex, vUv); }";
    GLuint v = compile_shader(GL_VERTEX_SHADER, vs);
    GLuint f = compile_shader(GL_FRAGMENT_SHADER, fs);
    g_prog = glCreateProgram();
    glAttachShader(g_prog, v);
    glAttachShader(g_prog, f);
    glLinkProgram(g_prog);
    g_pos_loc = glGetAttribLocation(g_prog, "aPos");
    g_uv_loc  = glGetAttribLocation(g_prog, "aUv");
    g_tex_loc = glGetUniformLocation(g_prog, "uTex");
    glGenTextures(1, &g_tex);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static void sanitize_gl_for_blit(int dw, int dh) {
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, dw, dh);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(g_prog);
    glUniform1i(g_tex_loc, 0);
}

static void upload_and_draw_tex(const void *pixels, unsigned w, unsigned h,
                                GLenum fmt, GLenum type, float aspect, bool smooth) {
    int dw = 0, dh = 0;
    SDL_GL_GetDrawableSize(g_win, &dw, &dh);
    sanitize_gl_for_blit(dw, dh);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, smooth ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, smooth ? GL_LINEAR : GL_NEAREST);
    if (g_tex_w != w || g_tex_h != h || g_tex_fmt != fmt || g_tex_type != type) {
        glTexImage2D(GL_TEXTURE_2D, 0, (GLint)fmt, (GLsizei)w, (GLsizei)h, 0, fmt, type, pixels);
        g_tex_w = w; g_tex_h = h;
        g_tex_fmt = fmt; g_tex_type = type;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)w, (GLsizei)h, fmt, type, pixels);
    }
    float sx = 1.0f, sy = 1.0f;
    if (aspect > 0.1f && dw > 0 && dh > 0) {
        float disp_ar = (float)dw / (float)dh;
        if (aspect > disp_ar) sy = disp_ar / aspect;
        else                  sx = aspect / disp_ar;
    }
    GLfloat verts[8] = { -sx, -sy,  sx, -sy,  -sx, sy,  sx, sy };
    static const GLfloat uvs[8] = { 0, 1,  1, 1,  0, 0,  1, 0 };
    glEnableVertexAttribArray(g_pos_loc);
    glEnableVertexAttribArray(g_uv_loc);
    glVertexAttribPointer(g_pos_loc, 2, GL_FLOAT, GL_FALSE, 0, verts);
    glVertexAttribPointer(g_uv_loc,  2, GL_FLOAT, GL_FALSE, 0, uvs);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    SDL_GL_SwapWindow(g_win);
}

static void present_rgba(const uint32_t *rgba, unsigned w, unsigned h) {
    /* Menu fills full 16:9 screen */
    upload_and_draw_tex(rgba, w, h, GL_RGBA, GL_UNSIGNED_BYTE, 0.0f, false);
}

static void poll_input(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) g_quit_core = true;
        if (e.type == SDL_CONTROLLERDEVICEADDED && !g_pad)
            g_pad = SDL_GameControllerOpen(e.cdevice.which);
        if (e.type == SDL_CONTROLLERDEVICEREMOVED && g_pad) {
            SDL_GameControllerClose(g_pad);
            g_pad = NULL;
        }
    }
    const Uint8 *k = SDL_GetKeyboardState(NULL);
    memset(g_pad_state, 0, sizeof(g_pad_state));
    if (k[SDL_SCANCODE_UP])     g_pad_state[RETRO_DEVICE_ID_JOYPAD_UP] = 1;
    if (k[SDL_SCANCODE_DOWN])   g_pad_state[RETRO_DEVICE_ID_JOYPAD_DOWN] = 1;
    if (k[SDL_SCANCODE_LEFT])   g_pad_state[RETRO_DEVICE_ID_JOYPAD_LEFT] = 1;
    if (k[SDL_SCANCODE_RIGHT])  g_pad_state[RETRO_DEVICE_ID_JOYPAD_RIGHT] = 1;
    if (k[SDL_SCANCODE_Z])      g_pad_state[RETRO_DEVICE_ID_JOYPAD_B] = 1;
    if (k[SDL_SCANCODE_X])      g_pad_state[RETRO_DEVICE_ID_JOYPAD_A] = 1;
    if (k[SDL_SCANCODE_A])      g_pad_state[RETRO_DEVICE_ID_JOYPAD_Y] = 1;
    if (k[SDL_SCANCODE_S])      g_pad_state[RETRO_DEVICE_ID_JOYPAD_X] = 1;
    if (k[SDL_SCANCODE_Q])      g_pad_state[RETRO_DEVICE_ID_JOYPAD_L] = 1;
    if (k[SDL_SCANCODE_W])      g_pad_state[RETRO_DEVICE_ID_JOYPAD_R] = 1;
    if (k[SDL_SCANCODE_RETURN]) g_pad_state[RETRO_DEVICE_ID_JOYPAD_START] = 1;
    if (k[SDL_SCANCODE_RSHIFT]) g_pad_state[RETRO_DEVICE_ID_JOYPAD_SELECT] = 1;
    if (k[SDL_SCANCODE_ESCAPE]) g_quit_core = true;
    if (g_pad) {
        g_analog_lx = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTX);
        g_analog_ly = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTY);
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_UP))    g_pad_state[RETRO_DEVICE_ID_JOYPAD_UP] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_DOWN] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_LEFT] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) g_pad_state[RETRO_DEVICE_ID_JOYPAD_RIGHT] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_A))          g_pad_state[RETRO_DEVICE_ID_JOYPAD_B] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_B))          g_pad_state[RETRO_DEVICE_ID_JOYPAD_A] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_X))          g_pad_state[RETRO_DEVICE_ID_JOYPAD_Y] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_Y))          g_pad_state[RETRO_DEVICE_ID_JOYPAD_X] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_L] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) g_pad_state[RETRO_DEVICE_ID_JOYPAD_R] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_START))      g_pad_state[RETRO_DEVICE_ID_JOYPAD_START] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_BACK))       g_pad_state[RETRO_DEVICE_ID_JOYPAD_SELECT] = 1;
        if (g_pad_state[RETRO_DEVICE_ID_JOYPAD_START] && g_pad_state[RETRO_DEVICE_ID_JOYPAD_SELECT])
            g_quit_core = true;
    } else {
        g_analog_lx = 0; g_analog_ly = 0;
    }
}

static bool retro_env_cb(unsigned cmd, void *data) {
    switch (cmd) {
        case RETRO_ENVIRONMENT_GET_CAN_DUPE:
            if (data) *(bool *)data = true;
            return true;
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
            if (data) g_pixel_fmt = *(int *)data;
            return true;
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
            if (data) *(const char **)data = DATA_DIR "/bios";
            return true;
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
            if (data) *(const char **)data = DATA_DIR "/saves";
            return true;
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            if (data) ((struct retro_log_callback *)data)->log = core_log_cb;
            return true;
        case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
            if (data) *(unsigned *)data = RETRO_HW_CONTEXT_OPENGLES2;
            return true;
        case RETRO_ENVIRONMENT_SET_HW_RENDER:
            if (data) {
                struct retro_hw_render_callback *cb = (struct retro_hw_render_callback *)data;
                if (cb->context_type == RETRO_HW_CONTEXT_OPENGLES2 || cb->context_type == RETRO_HW_CONTEXT_OPENGLES3) {
                    cb->get_current_framebuffer = hw_get_current_fb;
                    cb->get_proc_address = hw_get_proc_addr;
                    g_hw_cb = *cb;
                    g_hw_active = true;
                    return true;
                }
            }
            return false;
        case RETRO_ENVIRONMENT_SET_VARIABLES:
            if (data) {
                const struct retro_variable *vars = (const struct retro_variable *)data;
                g_num_vars = 0;
                for (int i = 0; vars[i].key && vars[i].value && g_num_vars < MAX_VARS; i++) {
                    const char *p = strchr(vars[i].value, ';');
                    if (!p) continue;
                    p++;
                    while (*p == ' ') p++;
                    const char *end = strchr(p, '|');
                    size_t vlen = end ? (size_t)(end - p) : strlen(p);
                    if (vlen >= sizeof(g_vars[0].value)) vlen = sizeof(g_vars[0].value) - 1;
                    snprintf(g_vars[g_num_vars].key, sizeof(g_vars[0].key), "%s", vars[i].key);
                    memcpy(g_vars[g_num_vars].value, p, vlen);
                    g_vars[g_num_vars].value[vlen] = '\0';
                    g_num_vars++;
                }
                return true;
            }
            return false;
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
            if (data) *(bool *)data = false;
            return true;
        case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:
            if (data)
                g_aud_status_cb = ((struct retro_audio_buffer_status_callback *)data)->callback;
            else
                g_aud_status_cb = NULL;
            return true;
        case RETRO_ENVIRONMENT_GET_VARIABLE:
            if (data) {
                struct retro_variable *var = (struct retro_variable *)data;
                if (var->key) {
                    /* Performance / visual overrides for Raspberry Pi 3B */
                    if (strcmp(var->key, "nestopia_blargg_ntsc_filter") == 0) {
                        var->value = "disabled";
                        return true;
                    }
                    if (strcmp(var->key, "mgba_interframe_blending") == 0 ||
                        strcmp(var->key, "mgba_color_correction") == 0) {
                        var->value = "OFF";
                        return true;
                    }
                    if (strcmp(var->key, "mgba_audio_low_pass_filter") == 0) {
                        var->value = "disabled";
                        return true;
                    }
                    if (strcmp(var->key, "mgba_frameskip") == 0) {
                        var->value = "disabled";
                        return true;
                    }
                    if (strcmp(var->key, "mgba_frameskip_threshold") == 0) {
                        var->value = "33";
                        return true;
                    }
                    for (int i = 0; i < g_num_vars; i++) {
                        if (strcmp(g_vars[i].key, var->key) == 0) {
                            var->value = g_vars[i].value;
                            return true;
                        }
                    }
                }
            }
            return false;
        default:
            return false;
    }
}

static void retro_video_cb(const void *data, unsigned w, unsigned h, size_t pitch) {
    g_vid_calls++;
    if (!data || w == 0 || h == 0) {
        g_vid_null++;
        if (g_vid_null == 1 || g_vid_null == 60)
            fprintf(stderr, "video_cb NULL/empty: data=%p w=%u h=%u (total=%u)\n", data, w, h, g_vid_calls);
        return;
    }
    if (data == RETRO_HW_FRAME_BUFFER_VALID && g_hw_active) {
        g_vid_hw++;
        int dw = 0, dh = 0;
        SDL_GL_GetDrawableSize(g_win, &dw, &dh);
        sanitize_gl_for_blit(dw, dh);
        glBindTexture(GL_TEXTURE_2D, g_hw_tex);
        float ar = (g_game_aspect > 0.1f) ? g_game_aspect : ((float)w / (float)h);
        float sx = 1.0f, sy = 1.0f;
        if (dw > 0 && dh > 0) {
            float disp_ar = (float)dw / (float)dh;
            if (ar > disp_ar) sy = disp_ar / ar;
            else              sx = ar / disp_ar;
        }
        GLfloat verts[8] = { -sx, -sy,  sx, -sy,  -sx, sy,  sx, sy };
        static const GLfloat uvs_bl[8] = {  0, 0,  1, 0,   0,1,  1,1 };
        static const GLfloat uvs_tl[8] = {  0, 1,  1, 1,   0,0,  1,0 };
        glEnableVertexAttribArray(g_pos_loc);
        glEnableVertexAttribArray(g_uv_loc);
        glVertexAttribPointer(g_pos_loc, 2, GL_FLOAT, GL_FALSE, 0, verts);
        glVertexAttribPointer(g_uv_loc,  2, GL_FLOAT, GL_FALSE, 0, g_hw_cb.bottom_left_origin ? uvs_bl : uvs_tl);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (!g_hw_logged) {
            g_hw_logged = 1;
            fprintf(stderr, "First HW frame presented: core=%ux%u drawable=%dx%d ar=%.3f fbo=%u err=0x%x\n",
                    w, h, dw, dh, ar, g_hw_fbo, glGetError());
            sync_log_to_usb();
        }
        SDL_GL_SwapWindow(g_win);
        return;
    }
    g_vid_sw++;
    if (w * h > 1024 * 1024) return;
    float ar = (g_game_aspect > 0.1f) ? g_game_aspect : ((float)w / (float)h);
    if (g_pixel_fmt == RETRO_PIXEL_FORMAT_RGB565) {
        const uint16_t *pixels = (const uint16_t *)data;
        if (pitch != w * 2) {
            uint16_t *dst = (uint16_t *)g_conv_buf;
            for (unsigned y = 0; y < h; y++) {
                memcpy(dst + y * w, (const uint8_t *)data + y * pitch, w * 2);
            }
            pixels = dst;
        }
        upload_and_draw_tex(pixels, w, h, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, ar, false);
        return;
    }
    if (g_pixel_fmt == RETRO_PIXEL_FORMAT_XRGB8888) {
        for (unsigned y = 0; y < h; y++) {
            const uint32_t *src = (const uint32_t *)((const uint8_t *)data + y * pitch);
            uint32_t *dst = &g_conv_buf[y * w];
            for (unsigned x = 0; x < w; x++) {
                uint32_t c = src[x];
                dst[x] = 0xFF000000u | ((c & 0x00FF0000u) >> 16) | (c & 0x0000FF00u) | ((c & 0x000000FFu) << 16);
            }
        }
    } else {
        for (unsigned y = 0; y < h; y++) {
            const uint16_t *src = (const uint16_t *)((const uint8_t *)data + y * pitch);
            uint32_t *dst = &g_conv_buf[y * w];
            for (unsigned x = 0; x < w; x++) {
                uint16_t c = src[x];
                uint32_t r = ((c >> 10) & 0x1Fu) << 3;
                uint32_t g = ((c >> 5) & 0x1Fu) << 3;
                uint32_t b = (c & 0x1Fu) << 3;
                dst[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
            }
        }
    }
    upload_and_draw_tex(g_conv_buf, w, h, GL_RGBA, GL_UNSIGNED_BYTE, ar, false);
}

static size_t retro_audio_batch_cb(const int16_t *data, size_t frames) {
    if (!g_audio || !data || frames == 0) return frames;
    unsigned w = g_aud_w;
    unsigned r = g_aud_r;
    for (size_t i = 0; i < frames; i++) {
        unsigned next = (w + 1) % AUDIO_RING_FRAMES;
        if (next == r) break; /* ring full */
        g_aud_ring[w * 2]     = data[i * 2];
        g_aud_ring[w * 2 + 1] = data[i * 2 + 1];
        w = next;
    }
    g_aud_w = w;
    if (g_audio && !g_aud_started && aud_ring_used() >= g_aud_prebuf_frames) {
        g_aud_started = true;
        SDL_PauseAudioDevice(g_audio, 0);
    }
    return frames;
}

static void retro_audio_cb(int16_t l, int16_t r) {
    int16_t s[2] = { l, r };
    retro_audio_batch_cb(s, 1);
}

static int16_t retro_input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port != 0) return 0;
    if (device == RETRO_DEVICE_ANALOG && index == RETRO_DEVICE_INDEX_ANALOG_LEFT) {
        if (id == RETRO_DEVICE_ID_ANALOG_X) return g_analog_lx;
        if (id == RETRO_DEVICE_ID_ANALOG_Y) return g_analog_ly;
        return 0;
    }
    if (device != RETRO_DEVICE_JOYPAD || id >= 16) return 0;
    return g_pad_state[id];
}

static bool has_ext_ci(const char *name, const char *ext) {
    size_t nl = strlen(name), el = strlen(ext);
    if (nl < el + 1) return false;
    return name[nl - el - 1] == '.' && strcasecmp(name + nl - el, ext) == 0;
}

static bool ext_in_list(const char *name, const char *valid_exts) {
    if (!valid_exts || !valid_exts[0]) return false;
    const char *p = valid_exts;
    while (*p) {
        const char *sep = strchr(p, '|');
        size_t len = sep ? (size_t)(sep - p) : strlen(p);
        if (len > 0 && len < 32) {
            char ext[32];
            memcpy(ext, p, len);
            ext[len] = '\0';
            if (has_ext_ci(name, ext)) return true;
        }
        if (!sep) break;
        p = sep + 1;
    }
    return false;
}

static void clear_dir_files(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char p[PATH_MAX_LEN];
        int len = snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
        if (len > 0 && (size_t)len < sizeof(p)) unlink(p);
    }
    closedir(d);
}

static bool extract_zip_rom(const char *zip_path, const char *valid_exts,
                            char *out_path, size_t out_sz) {
    const char *tmpdir = "/tmp/consoleos_zip";
    mkdir(tmpdir, 0755);
    clear_dir_files(tmpdir);

    pid_t pid = fork();
    if (pid == 0) {
        execlp("unzip", "unzip", "-o", "-j", zip_path, "-d", tmpdir, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) return false;
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "unzip failed for %s (status=%d)\n", zip_path, status);
        return false;
    }

    DIR *d = opendir(tmpdir);
    if (!d) return false;
    struct dirent *de;
    char best_match[PATH_MAX_LEN] = "";
    char best_any[PATH_MAX_LEN] = "";
    off_t best_size = -1;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char full[PATH_MAX_LEN];
        struct stat st;
        int len = snprintf(full, sizeof(full), "%s/%s", tmpdir, de->d_name);
        if (len < 0 || (size_t)len >= sizeof(full)) continue;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (!best_match[0] && ext_in_list(de->d_name, valid_exts)) {
            snprintf(best_match, sizeof(best_match), "%s", full);
        }
        if (st.st_size > best_size && !has_ext_ci(de->d_name, "txt") && !has_ext_ci(de->d_name, "nfo")) {
            best_size = st.st_size;
            snprintf(best_any, sizeof(best_any), "%s", full);
        }
    }
    closedir(d);

    const char *chosen = best_match[0] ? best_match : best_any;
    if (!chosen[0]) return false;
    snprintf(out_path, out_sz, "%s", chosen);
    fprintf(stderr, "Extracted ZIP ROM: %s -> %s\n", zip_path, out_path);
    return true;
}

static void run_libretro_game(const char *core_path, const char *rom_path) {
    void *h = dlopen(core_path, RTLD_LAZY);
    if (!h) { fprintf(stderr, "dlopen(%s): %s\n", core_path, dlerror()); return; }

    void (*set_env)(retro_env_t) = dlsym(h, "retro_set_environment");
    void (*set_vid)(retro_video_t) = dlsym(h, "retro_set_video_refresh");
    void (*set_aud)(retro_audio_t) = dlsym(h, "retro_set_audio_sample");
    void (*set_ab)(retro_audio_batch_t) = dlsym(h, "retro_set_audio_sample_batch");
    void (*set_ip)(retro_input_poll_t) = dlsym(h, "retro_set_input_poll");
    void (*set_is)(retro_input_state_t) = dlsym(h, "retro_set_input_state");
    void (*r_init)(void) = dlsym(h, "retro_init");
    void (*r_deinit)(void) = dlsym(h, "retro_deinit");
    void (*r_get_info)(struct retro_system_info *) = dlsym(h, "retro_get_system_info");
    void (*r_get_av)(struct retro_system_av_info *) = dlsym(h, "retro_get_system_av_info");
    bool (*r_load)(const struct retro_game_info *) = dlsym(h, "retro_load_game");
    void (*r_unload)(void) = dlsym(h, "retro_unload_game");
    void (*r_run)(void) = dlsym(h, "retro_run");
    void *(*r_mem)(unsigned) = dlsym(h, "retro_get_memory_data");
    size_t (*r_memsz)(unsigned) = dlsym(h, "retro_get_memory_size");

    g_pixel_fmt = RETRO_PIXEL_FORMAT_RGB565;
    g_hw_active = false;
    g_hw_logged = 0;
    g_aud_status_cb = NULL;
    g_num_vars = 0;
    memset(&g_hw_cb, 0, sizeof(g_hw_cb));
    set_env(retro_env_cb);
    set_vid(retro_video_cb);
    set_aud(retro_audio_cb);
    set_ab(retro_audio_batch_cb);
    set_ip(poll_input);
    set_is(retro_input_state_cb);
    r_init();

    struct retro_system_info sinfo;
    memset(&sinfo, 0, sizeof(sinfo));
    r_get_info(&sinfo);

    char effective_rom[PATH_MAX_LEN];
    const char *load_path = rom_path;
    bool used_zip = false;
    if (has_ext_ci(rom_path, "zip")) {
        if (extract_zip_rom(rom_path, sinfo.valid_extensions, effective_rom, sizeof(effective_rom))) {
            load_path = effective_rom;
            used_zip = true;
        } else {
            fprintf(stderr, "Could not extract ROM from %s\n", rom_path);
            r_deinit();
            dlclose(h);
            return;
        }
    }

    struct retro_game_info gi;
    memset(&gi, 0, sizeof(gi));
    gi.path = load_path;
    uint8_t *rom_buf = NULL;
    if (!sinfo.need_fullpath) {
        FILE *f = fopen(load_path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            gi.size = (size_t)ftell(f);
            fseek(f, 0, SEEK_SET);
            rom_buf = malloc(gi.size);
            if (rom_buf) { fread(rom_buf, 1, gi.size, f); gi.data = rom_buf; }
            fclose(f);
        }
    }

    if (r_load(&gi)) {
        struct retro_system_av_info av;
        memset(&av, 0, sizeof(av));
        r_get_av(&av);
        SDL_AudioSpec want, have;
        memset(&want, 0, sizeof(want));
        want.freq = (int)(av.timing.sample_rate > 8000 ? av.timing.sample_rate : 48000);
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 2048;
        want.callback = sdl_audio_pull_cb;
        g_aud_r = g_aud_w = 0;
        g_aud_last_l = g_aud_last_r = 0;
        g_aud_started = false;
        g_aud_prebuf_frames = (unsigned)(want.freq * 7 / 100);  /* ~70 ms prebuffer */
        g_aud_target_frames = (unsigned)(want.freq * 16 / 100); /* ~160 ms nominal */
        g_audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        /* Audio starts paused and unpauses automatically once prebuffered */
        g_game_aspect = (av.geometry.aspect_ratio > 0.1f)
            ? av.geometry.aspect_ratio
            : (av.geometry.base_height > 0 ? (float)av.geometry.base_width / (float)av.geometry.base_height : 4.0f / 3.0f);
        fprintf(stderr, "AV: %ux%u ar=%.3f fps=%.3f audio_want=%d audio_have=%d/%d\n",
                av.geometry.base_width, av.geometry.base_height, g_game_aspect,
                av.timing.fps, want.freq, have.freq, have.samples);

        /* Load SRAM if present */
        char srm_path[PATH_MAX_LEN];
        const char *base = strrchr(rom_path, '/');
        snprintf(srm_path, sizeof(srm_path), DATA_DIR "/saves/%s.srm", base ? base + 1 : rom_path);
        if (r_mem && r_memsz) {
            size_t sz = r_memsz(RETRO_MEMORY_SAVE_RAM);
            void *ptr = r_mem(RETRO_MEMORY_SAVE_RAM);
            if (ptr && sz > 0) {
                FILE *sf = fopen(srm_path, "rb");
                if (sf) { fread(ptr, 1, sz, sf); fclose(sf); }
            }
        }

        if (g_hw_active) {
            fprintf(stderr, "HW_RENDER active: ctx=%u depth=%d stencil=%d bl=%d av=%ux%u\n",
                    g_hw_cb.context_type, g_hw_cb.depth, g_hw_cb.stencil,
                    g_hw_cb.bottom_left_origin, av.geometry.base_width, av.geometry.base_height);
            hw_fbo_ensure(av.geometry.base_width, av.geometry.base_height);
            if (g_hw_cb.context_reset) g_hw_cb.context_reset();
            fprintf(stderr, "context_reset() done\n");
            sync_log_to_usb();
        } else {
            fprintf(stderr, "SW render active: av=%ux%u fmt=%d\n",
                    av.geometry.base_width, av.geometry.base_height, g_pixel_fmt);
        }
        g_vid_calls = g_vid_null = g_vid_hw = g_vid_sw = 0;
        g_run_calls = 0;
        g_quit_core = false;

        double target_fps = av.timing.fps;
        if (target_fps < 25.0 || target_fps > 75.0) target_fps = 60.0;
        uint64_t freq = SDL_GetPerformanceFrequency();
        uint64_t frame_ticks = (uint64_t)((double)freq / target_fps);
        uint64_t next_tick = SDL_GetPerformanceCounter() + frame_ticks;
        unsigned max_audio_frames = (unsigned)(want.freq * 22 / 100); /* ~220 ms headroom */
        if (max_audio_frames > AUDIO_RING_FRAMES - 2048)
            max_audio_frames = AUDIO_RING_FRAMES - 2048;
        uint64_t t_start = SDL_GetPerformanceCounter();
        fprintf(stderr, "Frame pacing: %.3f fps (audio=%d Hz, prebuf=%u, max_ring=%u fr)\n",
                target_fps, want.freq, g_aud_prebuf_frames, max_audio_frames);

        while (!g_quit_core) {
            if (g_aud_status_cb) {
                unsigned used = aud_ring_used();
                unsigned occ = (used >= g_aud_target_frames) ? 100 : (used * 100 / g_aud_target_frames);
                g_aud_status_cb(g_aud_started, occ, occ < 25);
            }
            r_run();
            g_run_calls++;
            if (g_run_calls == 30 || g_run_calls == 180) {
                double el = (double)(SDL_GetPerformanceCounter() - t_start) / (double)freq;
                double mfps = el > 0.001 ? (double)g_run_calls / el : 0.0;
                fprintf(stderr, "stats run=%u vid=%u (hw=%u sw=%u null=%u) aud=%u fps=%.1f\n",
                        g_run_calls, g_vid_calls, g_vid_hw, g_vid_sw, g_vid_null, aud_ring_used(), mfps);
                sync_log_to_usb();
            }

            /* Pace loop to core's exact refresh rate (avoids fast-forward) */
            uint64_t now = SDL_GetPerformanceCounter();
            if (now < next_tick) {
                uint64_t rem = next_tick - now;
                double rem_ms = (double)rem * 1000.0 / (double)freq;
                if (rem_ms > 2.0) SDL_Delay((Uint32)(rem_ms - 1.0));
                while (SDL_GetPerformanceCounter() < next_tick) {
                    /* fine wait */
                }
            } else if (now - next_tick > frame_ticks * 4) {
                /* Don't burst-catch-up after loading spikes */
                next_tick = now;
            }
            next_tick += frame_ticks;

            /* Gentle audio backpressure when ringbuffer gets full */
            if (g_audio && aud_ring_used() > max_audio_frames) {
                SDL_Delay(1);
                next_tick = SDL_GetPerformanceCounter() + frame_ticks;
            }
        }
        fprintf(stderr, "Exiting core: run=%u vid=%u (hw=%u sw=%u null=%u)\n",
                g_run_calls, g_vid_calls, g_vid_hw, g_vid_sw, g_vid_null);
        sync_log_to_usb();

        if (g_hw_active && g_hw_cb.context_destroy)
            g_hw_cb.context_destroy();
        glBindFramebuffer(GL_FRAMEBUFFER, 0);

        /* Save SRAM on exit */
        if (r_mem && r_memsz) {
            size_t sz = r_memsz(RETRO_MEMORY_SAVE_RAM);
            void *ptr = r_mem(RETRO_MEMORY_SAVE_RAM);
            if (ptr && sz > 0) {
                FILE *sf = fopen(srm_path, "wb");
                if (sf) { fwrite(ptr, 1, sz, sf); fclose(sf); }
            }
        }
        if (g_audio) { SDL_CloseAudioDevice(g_audio); g_audio = 0; }
        r_unload();
    }
    free(rom_buf);
    if (used_zip) clear_dir_files("/tmp/consoleos_zip");
    r_deinit();
    dlclose(h);
}

static int list_usb_drives(char out[MAX_USB_DRIVES][64]) {
    DIR *d = opendir(MEDIA_DIR);
    if (!d) return 0;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) && n < MAX_USB_DRIVES) {
        if (de->d_name[0] == '.') continue;
        char p[PATH_MAX_LEN];
        struct stat st;
        snprintf(p, sizeof(p), MEDIA_DIR "/%s", de->d_name);
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(out[n++], 64, "%s", de->d_name);
        }
    }
    closedir(d);
    return n;
}

static void sync_log_to_usb(void) {
    fflush(stdout);
    fflush(stderr);
    char usb[MAX_USB_DRIVES][64];
    int n = list_usb_drives(usb);
    if (n <= 0) return;
    FILE *src = fopen("/tmp/consoleos.log", "rb");
    if (!src) return;
    char dst_path[PATH_MAX_LEN];
    snprintf(dst_path, sizeof(dst_path), MEDIA_DIR "/%s/consoleos.log", usb[0]);
    FILE *dst = fopen(dst_path, "wb");
    if (dst) {
        char buf[4096];
        size_t r;
        while ((r = fread(buf, 1, sizeof(buf), src)) > 0)
            fwrite(buf, 1, r, dst);
        fclose(dst);
        sync();
    }
    fclose(src);
}

static bool resolve_core_path(const char *core_name, char *out, size_t out_sz) {
    char usb[MAX_USB_DRIVES][64];
    int n = list_usb_drives(usb);
    struct stat st;
    for (int i = 0; i < n; i++) {
        snprintf(out, out_sz, MEDIA_DIR "/%s/cores/%s", usb[i], core_name);
        if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) {
            fprintf(stderr, "Using USB core override: %s\n", out);
            return true;
        }
    }
    snprintf(out, out_sz, DATA_DIR "/cores/%s", core_name);
    return (stat(out, &st) == 0);
}

static int scan_roms_dir(const char *dirpath, bool is_usb, rom_entry_t *out, int count) {
    DIR *d = opendir(dirpath);
    if (!d) return count;
    struct dirent *de;
    while ((de = readdir(d)) && count < MAX_ROMS) {
        if (de->d_name[0] == '.') continue;
        char full[PATH_MAX_LEN];
        struct stat st;
        int len = snprintf(full, sizeof(full), "%s/%s", dirpath, de->d_name);
        if (len < 0 || (size_t)len >= sizeof(full)) continue;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        snprintf(out[count].name, sizeof(out[count].name), "%s", de->d_name);
        snprintf(out[count].path, sizeof(out[count].path), "%s", full);
        out[count].is_usb = is_usb;
        count++;
    }
    closedir(d);
    return count;
}

static int scan_roms(const char *sys_id, rom_entry_t *out) {
    int n = 0;
    char dirpath[PATH_MAX_LEN];
    char usb[MAX_USB_DRIVES][64];
    int nu = list_usb_drives(usb);
    for (int i = 0; i < nu; i++) {
        snprintf(dirpath, sizeof(dirpath), MEDIA_DIR "/%s/roms/%s", usb[i], sys_id);
        n = scan_roms_dir(dirpath, true, out, n);
        snprintf(dirpath, sizeof(dirpath), MEDIA_DIR "/%s/%s", usb[i], sys_id);
        n = scan_roms_dir(dirpath, true, out, n);
    }
    snprintf(dirpath, sizeof(dirpath), DATA_DIR "/roms/%s", sys_id);
    n = scan_roms_dir(dirpath, false, out, n);
    return n;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    fprintf(stderr, "ConsoleOS v0.2 starting...\n");
    {
        FILE *cf = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "r");
        FILE *cg = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "r");
        char freq_s[32] = "?", gov_s[32] = "?";
        if (cf) { if (fgets(freq_s, sizeof(freq_s), cf)) freq_s[strcspn(freq_s, "\n")] = 0; fclose(cf); }
        if (cg) { if (fgets(gov_s, sizeof(gov_s), cg)) gov_s[strcspn(gov_s, "\n")] = 0; fclose(cg); }
        fprintf(stderr, "CPU: %s kHz (governor=%s)\n", freq_s, gov_s);
    }
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);

    g_win = SDL_CreateWindow("ConsoleOS", 0, 0, 1280, 720,
                             SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN_DESKTOP);
    if (!g_win) { fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
    SDL_ShowCursor(SDL_DISABLE);
    g_gl = SDL_GL_CreateContext(g_win);
    SDL_GL_SetSwapInterval(1);
    init_gl();

    const char *gl_ren = (const char *)glGetString(GL_RENDERER);
    if (!gl_ren) gl_ren = "UNKNOWN GPU";

    int sel_sys = 0, sel_rom = 0, in_roms = 0, rom_count = 0;
    static rom_entry_t roms[MAX_ROMS];
    char usb_drives[MAX_USB_DRIVES][64];
    int usb_count = 0;
    uint32_t usb_poll_tick = 0;
    uint8_t prev_up = 0, prev_dn = 0, prev_ok = 0, prev_bk = 0;

    while (1) {
        if ((usb_poll_tick++ % 60) == 0)
            usb_count = list_usb_drives(usb_drives);

        poll_input();
        uint8_t up = g_pad_state[RETRO_DEVICE_ID_JOYPAD_UP];
        uint8_t dn = g_pad_state[RETRO_DEVICE_ID_JOYPAD_DOWN];
        uint8_t ok = g_pad_state[RETRO_DEVICE_ID_JOYPAD_B] || g_pad_state[RETRO_DEVICE_ID_JOYPAD_START];
        uint8_t bk = g_pad_state[RETRO_DEVICE_ID_JOYPAD_A];

        if (!in_roms) {
            if (up && !prev_up) sel_sys = (sel_sys + NUM_SYSTEMS - 1) % NUM_SYSTEMS;
            if (dn && !prev_dn) sel_sys = (sel_sys + 1) % NUM_SYSTEMS;
            if (ok && !prev_ok) {
                rom_count = scan_roms(g_systems[sel_sys].id, roms);
                sel_rom = 0;
                in_roms = 1;
            }
        } else {
            if (bk && !prev_bk) in_roms = 0;
            if (rom_count > 0) {
                if (up && !prev_up) sel_rom = (sel_rom + rom_count - 1) % rom_count;
                if (dn && !prev_dn) sel_rom = (sel_rom + 1) % rom_count;
                if (ok && !prev_ok) {
                    char core_p[PATH_MAX_LEN];
                    resolve_core_path(g_systems[sel_sys].core, core_p, sizeof(core_p));
                    run_libretro_game(core_p, roms[sel_rom].path);
                }
            }
        }
        prev_up = up; prev_dn = dn; prev_ok = ok; prev_bk = bk;

        /* Render crisp ConsoleOS v0.2 UI */
        draw_rect(0, 0, 640, 360, 0xFF190E0Au);
        draw_rect(0, 0, 640, 42, 0xFF2E1A12u);
        draw_rect(0, 42, 640, 2, 0xFFE68A20u);
        draw_text(20, 12, "CONSOLEOS V0.2", 0xFFFFFFFFu, 2);
        draw_text(440, 16, "LINUX + VC4 GLES2", 0xFF66D8FFu, 1);

        if (!in_roms) {
            for (int i = 0; i < NUM_SYSTEMS; i++) {
                int y = 60 + i * 22;
                if (i == sel_sys) draw_rect(18, y - 3, 280, 19, 0xFFCC6E18u);
                draw_text(26, y, g_systems[i].name, i == sel_sys ? 0xFFFFFFFFu : 0xFFB8C4D0u, 2);
            }
            draw_text(330, 80, "CORE:", 0xFF8899AAu, 1);
            draw_text(330, 96, g_systems[sel_sys].core, 0xFFFFFFFFu, 1);
            draw_text(330, 130, "ROMS:", 0xFF8899AAu, 1);
            char dir_lbl[64];
            snprintf(dir_lbl, sizeof(dir_lbl), "/DATA/ROMS/%s", g_systems[sel_sys].id);
            draw_text(330, 146, dir_lbl, 0xFFFFFFFFu, 1);
            draw_text(330, 180, "USB:", 0xFF8899AAu, 1);
            if (usb_count > 0) {
                char usb_lbl[96];
                snprintf(usb_lbl, sizeof(usb_lbl), "%s (%d MOUNTED)", usb_drives[0], usb_count);
                draw_text(330, 196, usb_lbl, 0xFF66FF99u, 1);
            } else {
                draw_text(330, 196, "NONE", 0xFF667788u, 1);
            }
        } else {
            draw_text(20, 56, g_systems[sel_sys].name, 0xFF66D8FFu, 2);
            if (rom_count == 0) {
                draw_text(20, 100, "NO ROMS FOUND", 0xFF8899AAu, 2);
                draw_text(20, 130, "COPY TO /DATA/ROMS/ OR USB DRIVE", 0xFF667788u, 1);
            } else {
                int start = (sel_rom > 8) ? sel_rom - 8 : 0;
                for (int i = 0; i < 11 && start + i < rom_count; i++) {
                    int idx = start + i;
                    int y = 86 + i * 21;
                    if (idx == sel_rom) draw_rect(18, y - 3, 604, 18, 0xFFCC6E18u);
                    char line[64];
                    if (roms[idx].is_usb)
                        snprintf(line, sizeof(line), "[USB] %.49s", roms[idx].name);
                    else
                        snprintf(line, sizeof(line), "%.56s", roms[idx].name);
                    draw_text(26, y, line, idx == sel_rom ? 0xFFFFFFFFu : 0xFFB8C4D0u, 1);
                }
            }
        }

        draw_rect(0, 332, 640, 28, 0xFF120A07u);
        char gpu_lbl[96];
        snprintf(gpu_lbl, sizeof(gpu_lbl), "GPU: %.32s  USB:%d  START+SEL:MENU", gl_ren, usb_count);
        draw_text(20, 342, gpu_lbl, 0xFF88AABB, 1);

        present_rgba(g_ui_fb, 640, 360);
        SDL_Delay(16);
    }
    return 0;
}
