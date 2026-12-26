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
#include <signal.h>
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
#define RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE 13
#define RETRO_ENVIRONMENT_SET_HW_RENDER        14
#define RETRO_ENVIRONMENT_GET_VARIABLE         15
#define RETRO_ENVIRONMENT_SET_VARIABLES        16
#define RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE  17
#define RETRO_ENVIRONMENT_GET_LOG_INTERFACE    27
#define RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY   31
#define RETRO_ENVIRONMENT_SET_GEOMETRY         37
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

#define RETRO_DEVICE_JOYPAD   1
#define RETRO_DEVICE_KEYBOARD 3
#define RETRO_DEVICE_ANALOG   5
#define RETRO_DEVICE_SUBCLASS(base, id) ((((id) + 1u) << 8) | (base))
#define RETROK_TAB            9
#define RETROK_F2             283
#define RETRO_DEVICE_INDEX_ANALOG_LEFT 0
#define RETRO_DEVICE_INDEX_ANALOG_RIGHT 1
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
#define RETRO_DEVICE_ID_JOYPAD_L2     12
#define RETRO_DEVICE_ID_JOYPAD_R2     13
#define RETRO_DEVICE_ID_JOYPAD_L3     14
#define RETRO_DEVICE_ID_JOYPAD_R3     15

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

struct retro_disk_control_callback {
    bool (*set_eject_state)(bool ejected);
    bool (*get_eject_state)(void);
    unsigned (*get_image_index)(void);
    bool (*set_image_index)(unsigned index);
    unsigned (*get_num_images)(void);
    bool (*replace_image_index)(unsigned index, const struct retro_game_info *info);
    bool (*add_image_index)(void);
};

static struct retro_disk_control_callback g_disk_cb;
static int g_initial_disc_index = 0;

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
    { "arcade",    "Arcade",          "mame2003_plus_libretro.so" },
    { "atari2600", "Atari 2600",      "stella2014_libretro.so" },
    { "gb",        "Game Boy",        "gambatte_libretro.so" },
    { "gba",       "Game Boy Adv",    "mgba_libretro.so" },
    { "gbc",       "Game Boy Color",  "gambatte_libretro.so" },
    { "sms",       "Master System",   "picodrive_libretro.so" },
    { "megadrive", "Mega Drive",      "picodrive_libretro.so" },
    { "n64",       "Nintendo 64",     "mupen64plus_libretro.so" },
    { "nes",       "Nintendo NES",    "nestopia_libretro.so" },
    { "psx",       "PlayStation 1",   "pcsx_rearmed_libretro.so" },
    { "ports",     "Ports",           "prboom_libretro.so" },
    { "sega32x",   "Sega 32X",        "picodrive_libretro.so" },
    { "segacd",    "Sega CD",         "picodrive_libretro.so" },
    { "snes",      "Super Nintendo",  "snes9x2010_libretro.so" },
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
static GLuint g_prog_sharp = 0;
static GLint g_s_pos_loc = 0, g_s_uv_loc = 0, g_s_tex_loc = 0;
static GLint g_s_size_loc = 0, g_s_scale_loc = 0;
static GLuint g_prog_crt = 0;
static GLint g_c_pos_loc = 0, g_c_uv_loc = 0, g_c_tex_loc = 0;
static GLint g_c_size_loc = 0, g_c_out_loc = 0;
static float g_game_aspect = 0.0f;

/* Lock-friendly stereo S16 ringbuffer for click-free audio */
#define AUDIO_RING_FRAMES 16384
static int16_t g_aud_ring[AUDIO_RING_FRAMES * 2];
static volatile unsigned g_aud_r = 0, g_aud_w = 0;
static int16_t g_aud_last_l = 0, g_aud_last_r = 0;
static int32_t g_aud_lp_l = 0, g_aud_lp_r = 0;
static volatile int g_aud_lp_enabled = 0;

static unsigned aud_ring_used(void) {
    unsigned r = g_aud_r, w = g_aud_w;
    return (w >= r) ? (w - r) : (AUDIO_RING_FRAMES - r + w);
}

static void sdl_audio_pull_cb(void *userdata, Uint8 *stream, int len) {
    (void)userdata;
    int16_t *out = (int16_t *)stream;
    unsigned frames = (unsigned)(len / 4);
    unsigned r = g_aud_r, w = g_aud_w;
    int use_lp = g_aud_lp_enabled;
    for (unsigned i = 0; i < frames; i++) {
        int16_t l, rv;
        if (r != w) {
            l = g_aud_ring[r * 2];
            rv = g_aud_ring[r * 2 + 1];
            g_aud_last_l = l;
            g_aud_last_r = rv;
            r = (r + 1) % AUDIO_RING_FRAMES;
        } else {
            /* Gentle decay to zero on underrun instead of hard pop */
            g_aud_last_l = (int16_t)((g_aud_last_l * 31) / 32);
            g_aud_last_r = (int16_t)((g_aud_last_r * 31) / 32);
            l = g_aud_last_l;
            rv = g_aud_last_r;
        }
        if (use_lp) {
            /* 1-pole low-pass filter (~60% strength) — works uniformly on all 8 cores */
            g_aud_lp_l += ((int32_t)l  - g_aud_lp_l) * 102 / 256;
            g_aud_lp_r += ((int32_t)rv - g_aud_lp_r) * 102 / 256;
            l  = (int16_t)g_aud_lp_l;
            rv = (int16_t)g_aud_lp_r;
        }
        out[i * 2]     = l;
        out[i * 2 + 1] = rv;
    }
    g_aud_r = r;
}
static SDL_Window *g_win = NULL;
static SDL_GLContext g_gl = NULL;
static SDL_AudioDeviceID g_audio = 0;
static SDL_GameController *g_pad = NULL;
static SDL_JoystickID g_pad_id = -1;
static SDL_Joystick *g_joy = NULL;
static SDL_JoystickID g_joy_id = -1;

static int g_pixel_fmt = RETRO_PIXEL_FORMAT_RGB565;
static uint32_t g_conv_buf[1024 * 1024];
static uint8_t g_pad_state[16];
static int16_t g_analog_lx = 0, g_analog_ly = 0;
static int16_t g_analog_rx = 0, g_analog_ry = 0;
static bool g_quit_core = false;
static bool g_pause_req = false;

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
static char g_save_name_override[256] = "";

/* Persistent user settings (/data/consoleos.cfg) */
typedef struct {
    int aspect_full;       /* 0=AUTO, 1=FULL 16:9 */
    int video_smooth;      /* 0=NEAREST, 1=SHARP BILINEAR, 2=LINEAR */
    int audio_filter;      /* 0=OFF, 1=LOW PASS 60% */
    int n64_res_480p;      /* 0=320x240, 1=640x480 */
    int nes_ntsc;          /* 0=OFF, 1=COMPOSITE */
    int audio_enabled;     /* 1=ON, 0=OFF */
    int cpu_perf;          /* 1=PERFORMANCE, 0=ONDEMAND */
    int usb_log;           /* 1=ON, 0=OFF */
} settings_t;

static settings_t g_cfg = {
    .aspect_full = 0,
    .video_smooth = 1, /* Default to crisp Sharp Bilinear */
    .audio_filter = 0,
    .n64_res_480p = 0,
    .nes_ntsc = 0,
    .audio_enabled = 1,
    .cpu_perf = 1,
    .usb_log = 1,
};

#define CFG_PATH DATA_DIR "/consoleos.cfg"

static void apply_cpu_governor(void) {
    const char *gov = g_cfg.cpu_perf ? "performance" : "ondemand";
    for (int i = 0; i < 4; i++) {
        char p[96];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", i);
        FILE *f = fopen(p, "w");
        if (f) { fprintf(f, "%s\n", gov); fclose(f); }
    }
}

static void save_settings(void) {
    g_aud_lp_enabled = g_cfg.audio_filter;
    mkdir(DATA_DIR, 0755);
    FILE *f = fopen(CFG_PATH, "w");
    if (!f) {
        fprintf(stderr, "Failed to save settings to %s\n", CFG_PATH);
        return;
    }
    fprintf(f, "aspect_full=%d\n", g_cfg.aspect_full);
    fprintf(f, "video_smooth=%d\n", g_cfg.video_smooth);
    fprintf(f, "audio_filter=%d\n", g_cfg.audio_filter);
    fprintf(f, "n64_res_480p=%d\n", g_cfg.n64_res_480p);
    fprintf(f, "nes_ntsc=%d\n", g_cfg.nes_ntsc);
    fprintf(f, "audio_enabled=%d\n", g_cfg.audio_enabled);
    fprintf(f, "cpu_perf=%d\n", g_cfg.cpu_perf);
    fprintf(f, "usb_log=%d\n", g_cfg.usb_log);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    sync();
}

static void load_settings(void) {
    FILE *f = fopen(CFG_PATH, "r");
    if (!f) {
        save_settings();
        return;
    }
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char key[64];
        int val = 0;
        if (sscanf(line, "%63[^=]=%d", key, &val) == 2) {
            if (strcmp(key, "aspect_full") == 0)        g_cfg.aspect_full = val ? 1 : 0;
            else if (strcmp(key, "video_smooth") == 0)  g_cfg.video_smooth = (val < 0 ? 0 : (val > 3 ? 3 : val));
            else if (strcmp(key, "audio_filter") == 0)  g_cfg.audio_filter = val ? 1 : 0;
            else if (strcmp(key, "n64_res_480p") == 0)  g_cfg.n64_res_480p = val ? 1 : 0;
            else if (strcmp(key, "nes_ntsc") == 0)      g_cfg.nes_ntsc = val ? 1 : 0;
            else if (strcmp(key, "audio_enabled") == 0) g_cfg.audio_enabled = val ? 1 : 0;
            else if (strcmp(key, "cpu_perf") == 0)      g_cfg.cpu_perf = val ? 1 : 0;
            else if (strcmp(key, "usb_log") == 0)       g_cfg.usb_log = val ? 1 : 0;
        }
    }
    fclose(f);
    g_aud_lp_enabled = g_cfg.audio_filter;
    fprintf(stderr, "Settings loaded: aspect=%d filter=%d audio=%d perf=%d usb_log=%d\n",
            g_cfg.aspect_full, g_cfg.video_smooth, g_cfg.audio_enabled, g_cfg.cpu_perf, g_cfg.usb_log);
}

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

#define RGBA(r, g, b) (0xFF000000u | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(r))

/* GarlicOS-inspired minimal dark palette */
#define COL_BG      RGBA(14, 14, 16)
#define COL_BAR     RGBA(20, 20, 23)
#define COL_PANEL   RGBA(26, 26, 30)
#define COL_SEL     RGBA(40, 40, 46)
#define COL_BORDER  RGBA(56, 56, 64)
#define COL_ACCENT  RGBA(242, 166, 73)
#define COL_TEXT    RGBA(240, 240, 242)
#define COL_MUTED   RGBA(138, 140, 148)
#define COL_GREEN   RGBA(104, 212, 130)
#define COL_CYAN    RGBA(110, 198, 232)

static void draw_rrect(int x, int y, int w, int h, uint32_t col) {
    if (w <= 4 || h <= 4) { draw_rect(x, y, w, h, col); return; }
    draw_rect(x + 2, y, w - 4, h, col);
    draw_rect(x + 1, y + 1, w - 2, h - 2, col);
    draw_rect(x, y + 2, w, h - 4, col);
}

static void draw_border(int x, int y, int w, int h, uint32_t col) {
    draw_rect(x + 2, y, w - 4, 1, col);
    draw_rect(x + 2, y + h - 1, w - 4, 1, col);
    draw_rect(x, y + 2, 1, h - 4, col);
    draw_rect(x + w - 1, y + 2, 1, h - 4, col);
    draw_rect(x + 1, y + 1, 1, 1, col);
    draw_rect(x + w - 2, y + 1, 1, 1, col);
    draw_rect(x + 1, y + h - 2, 1, 1, col);
    draw_rect(x + w - 2, y + h - 2, 1, 1, col);
}

static int text_width(const char *s, int scale) {
    int n = (int)strlen(s);
    return n > 0 ? (n * 6 - 1) * scale : 0;
}

static void draw_text_center(int cx, int y, const char *s, uint32_t col, int scale) {
    draw_text(cx - text_width(s, scale) / 2, y, s, col, scale);
}

static int draw_pill(int x, int y, const char *txt, uint32_t fg, uint32_t bg) {
    int w = text_width(txt, 1) + 10;
    draw_rrect(x, y, w, 13, bg);
    draw_text(x + 5, y + 3, txt, fg, 1);
    return w;
}

static int read_cpu_temp_c(void) {
    FILE *f = fopen("/sys/class/thermal/thermal_zone0/temp", "r");
    if (!f) return 0;
    int millic = 0;
    if (fscanf(f, "%d", &millic) != 1) millic = 0;
    fclose(f);
    return millic / 1000;
}

/* Crisp procedural pixel-art console icons (drawn inside a 48x36 area centered at cx,cy) */
static void draw_console_icon(int cx, int cy, int sys_idx, uint32_t fg, uint32_t accent) {
    if (sys_idx == NUM_SYSTEMS) {
        /* Gear icon for Settings */
        draw_rrect(cx - 10, cy - 10, 20, 20, fg);
        draw_rect(cx - 3, cy - 14, 6, 4, fg);
        draw_rect(cx - 3, cy + 10, 6, 4, fg);
        draw_rect(cx - 14, cy - 3, 4, 6, fg);
        draw_rect(cx + 10, cy - 3, 4, 6, fg);
        draw_rrect(cx - 5, cy - 5, 10, 10, COL_SEL);
        draw_rect(cx - 2, cy - 2, 4, 4, accent);
        return;
    }
    const char *id = g_systems[sys_idx].id;
    if (strcmp(id, "n64") == 0) {
        /* Bold 3D-style 'N' block */
        draw_rect(cx - 14, cy - 12, 6, 24, fg);
        draw_rect(cx + 8,  cy - 12, 6, 24, fg);
        draw_rect(cx - 8,  cy - 8,  5, 10, accent);
        draw_rect(cx - 3,  cy - 3,  6, 8,  accent);
        draw_rect(cx + 3,  cy + 2,  5, 10, accent);
    } else if (strcmp(id, "psx") == 0) {
        /* CD Disc */
        draw_rrect(cx - 14, cy - 14, 28, 28, fg);
        draw_rrect(cx - 5,  cy - 5,  10, 10, COL_SEL);
        draw_rect(cx - 2,  cy - 2,  4,  4,  accent);
        draw_rect(cx + 6,  cy - 8,  4,  4,  accent);
    } else if (strcmp(id, "snes") == 0 || strcmp(id, "nes") == 0) {
        /* Classic gamepad */
        draw_rrect(cx - 20, cy - 9, 40, 18, fg);
        draw_rect(cx - 14, cy - 1, 8, 2, COL_SEL);
        draw_rect(cx - 11, cy - 4, 2, 8, COL_SEL);
        draw_rect(cx + 8,  cy - 3, 3, 3, accent);
        draw_rect(cx + 12, cy + 1, 3, 3, accent);
        draw_rect(cx - 2,  cy + 2, 4, 2, COL_SEL);
    } else if (strcmp(id, "gba") == 0) {
        /* Wide handheld */
        draw_rrect(cx - 22, cy - 10, 44, 20, fg);
        draw_rect(cx - 10, cy - 6,  20, 12, accent);
        draw_rect(cx - 18, cy - 1,  5,  2,  COL_SEL);
        draw_rect(cx - 16, cy - 3,  2,  6,  COL_SEL);
        draw_rect(cx + 13, cy - 2,  3,  3,  COL_SEL);
        draw_rect(cx + 17, cy + 1,  3,  3,  COL_SEL);
    } else if (strcmp(id, "gb") == 0 || strcmp(id, "gbc") == 0) {
        /* Vertical Game Boy */
        draw_rrect(cx - 10, cy - 15, 20, 30, fg);
        draw_rect(cx - 7,  cy - 12, 14, 10, accent);
        draw_rect(cx - 7,  cy + 4,  6,  2,  COL_SEL);
        draw_rect(cx - 5,  cy + 2,  2,  6,  COL_SEL);
        draw_rect(cx + 3,  cy + 5,  2,  2,  COL_SEL);
        draw_rect(cx + 6,  cy + 3,  2,  2,  COL_SEL);
    } else if (strcmp(id, "atari2600") == 0) {
        /* Joystick */
        draw_rrect(cx - 14, cy + 4, 28, 8, fg);
        draw_rect(cx - 2,  cy - 12, 4, 16, fg);
        draw_rect(cx - 10, cy + 1,  4, 3,  accent);
    } else if (strcmp(id, "arcade") == 0) {
        /* Classic Arcade cabinet */
        draw_rrect(cx - 12, cy - 15, 24, 30, fg);
        draw_rect(cx - 9,  cy - 12, 18, 4,  accent); /* marquee */
        draw_rect(cx - 9,  cy - 6,  18, 10, COL_SEL); /* screen */
        draw_rect(cx - 6,  cy + 6,  3,  5,  accent); /* stick */
        draw_rect(cx + 2,  cy + 8,  3,  3,  accent); /* btn */
        draw_rect(cx + 6,  cy + 7,  3,  3,  COL_SEL);
    } else if (strcmp(id, "ports") == 0) {
        /* FPS Crosshair for Doom / Quake ports */
        draw_rrect(cx - 13, cy - 13, 26, 26, fg);
        draw_rrect(cx - 9,  cy - 9,  18, 18, COL_SEL);
        draw_rect(cx - 1,  cy - 15, 2,  30, accent);
        draw_rect(cx - 15, cy - 1,  30, 2,  accent);
        draw_rect(cx - 2,  cy - 2,  4,  4,  fg);
    } else {
        /* Sega cartridge */
        draw_rrect(cx - 16, cy - 11, 32, 22, fg);
        draw_rect(cx - 12, cy - 7,  24, 9,  accent);
        draw_rect(cx - 10, cy + 6,  20, 2,  COL_SEL);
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
    static const char *fs_sharp =
        "precision mediump float; varying vec2 vUv; uniform sampler2D uTex;"
        "uniform vec2 uTexSize; uniform vec2 uScale;"
        "void main(){"
        " vec2 texel = vUv * uTexSize;"
        " vec2 texel_floored = floor(texel);"
        " vec2 s = fract(texel);"
        " vec2 region = 0.5 - 0.5 / uScale;"
        " vec2 dist = s - 0.5;"
        " vec2 f = (dist - clamp(dist, -region, region)) * uScale + 0.5;"
        " gl_FragColor = texture2D(uTex, (texel_floored + f) / uTexSize);"
        "}";
    GLuint v2 = compile_shader(GL_VERTEX_SHADER, vs);
    GLuint f2 = compile_shader(GL_FRAGMENT_SHADER, fs_sharp);
    g_prog_sharp = glCreateProgram();
    glAttachShader(g_prog_sharp, v2);
    glAttachShader(g_prog_sharp, f2);
    glLinkProgram(g_prog_sharp);
    g_s_pos_loc   = glGetAttribLocation(g_prog_sharp, "aPos");
    g_s_uv_loc    = glGetAttribLocation(g_prog_sharp, "aUv");
    g_s_tex_loc   = glGetUniformLocation(g_prog_sharp, "uTex");
    g_s_size_loc  = glGetUniformLocation(g_prog_sharp, "uTexSize");
    g_s_scale_loc = glGetUniformLocation(g_prog_sharp, "uScale");

    /* CRT Lottes Fast — 1-tap lightweight GLES2 scanlines + phosphor mask for VideoCore IV */
    static const char *fs_crt =
        "precision mediump float; varying vec2 vUv; uniform sampler2D uTex;"
        "uniform vec2 uTexSize; uniform vec2 uOutSize;"
        "void main(){"
        " vec2 pos = vUv * uTexSize;"
        " vec2 f = fract(pos) - 0.5;"
        " vec3 col = texture2D(uTex, vUv).rgb;"
        " float luma = dot(col, vec3(0.299, 0.587, 0.114));"
        " float scan_depth = mix(0.42, 0.14, luma);"
        " float scan = 1.0 - scan_depth * (f.y * f.y * 4.0);"
        " float px = mod(floor(gl_FragCoord.x), 3.0);"
        " vec3 mask = vec3(0.92);"
        " if (px < 0.5) mask.r = 1.06;"
        " else if (px < 1.5) mask.g = 1.06;"
        " else mask.b = 1.06;"
        " col *= scan * mask * 1.15;"
        " gl_FragColor = vec4(clamp(col, 0.0, 1.0), 1.0);"
        "}";
    GLuint v3 = compile_shader(GL_VERTEX_SHADER, vs);
    GLuint f3 = compile_shader(GL_FRAGMENT_SHADER, fs_crt);
    g_prog_crt = glCreateProgram();
    glAttachShader(g_prog_crt, v3);
    glAttachShader(g_prog_crt, f3);
    glLinkProgram(g_prog_crt);
    g_c_pos_loc  = glGetAttribLocation(g_prog_crt, "aPos");
    g_c_uv_loc   = glGetAttribLocation(g_prog_crt, "aUv");
    g_c_tex_loc  = glGetUniformLocation(g_prog_crt, "uTex");
    g_c_size_loc = glGetUniformLocation(g_prog_crt, "uTexSize");
    g_c_out_loc  = glGetUniformLocation(g_prog_crt, "uOutSize");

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

static void draw_quad_with_filter(int dw, int dh, unsigned w, unsigned h,
                                  const GLfloat verts[8], const GLfloat uvs[8],
                                  int filter_mode) {
    float sx = (verts[2] - verts[0]) * 0.5f;
    float sy = (verts[5] - verts[1]) * 0.5f;
    float out_w = (float)dw * sx;
    float out_h = (float)dh * sy;
    if (filter_mode == 3 && g_prog_crt && w > 0 && h > 0) {
        /* CRT (Lottes Fast) */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glUseProgram(g_prog_crt);
        glUniform1i(g_c_tex_loc, 0);
        glUniform2f(g_c_size_loc, (GLfloat)w, (GLfloat)h);
        glUniform2f(g_c_out_loc, out_w, out_h);
        glEnableVertexAttribArray(g_c_pos_loc);
        glEnableVertexAttribArray(g_c_uv_loc);
        glVertexAttribPointer(g_c_pos_loc, 2, GL_FLOAT, GL_FALSE, 0, verts);
        glVertexAttribPointer(g_c_uv_loc,  2, GL_FLOAT, GL_FALSE, 0, uvs);
    } else if (filter_mode == 1 && g_prog_sharp && w > 0 && h > 0) {
        /* Sharp Bilinear */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glUseProgram(g_prog_sharp);
        glUniform1i(g_s_tex_loc, 0);
        glUniform2f(g_s_size_loc, (GLfloat)w, (GLfloat)h);
        float scx = out_w / (float)w; if (scx < 1.0f) scx = 1.0f;
        float scy = out_h / (float)h; if (scy < 1.0f) scy = 1.0f;
        glUniform2f(g_s_scale_loc, scx, scy);
        glEnableVertexAttribArray(g_s_pos_loc);
        glEnableVertexAttribArray(g_s_uv_loc);
        glVertexAttribPointer(g_s_pos_loc, 2, GL_FLOAT, GL_FALSE, 0, verts);
        glVertexAttribPointer(g_s_uv_loc,  2, GL_FLOAT, GL_FALSE, 0, uvs);
    } else {
        GLint glf = (filter_mode == 2) ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, glf);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, glf);
        glUseProgram(g_prog);
        glUniform1i(g_tex_loc, 0);
        glEnableVertexAttribArray(g_pos_loc);
        glEnableVertexAttribArray(g_uv_loc);
        glVertexAttribPointer(g_pos_loc, 2, GL_FLOAT, GL_FALSE, 0, verts);
        glVertexAttribPointer(g_uv_loc,  2, GL_FLOAT, GL_FALSE, 0, uvs);
    }
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void upload_and_draw_tex(const void *pixels, unsigned w, unsigned h,
                                GLenum fmt, GLenum type, float aspect, int filter_mode) {
    int dw = 0, dh = 0;
    SDL_GL_GetDrawableSize(g_win, &dw, &dh);
    sanitize_gl_for_blit(dw, dh);
    glBindTexture(GL_TEXTURE_2D, g_tex);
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
    draw_quad_with_filter(dw, dh, w, h, verts, uvs, filter_mode);
    SDL_GL_SwapWindow(g_win);
}

static void present_rgba(const uint32_t *rgba, unsigned w, unsigned h) {
    /* Menu fills full 16:9 screen, always crisp NEAREST */
    upload_and_draw_tex(rgba, w, h, GL_RGBA, GL_UNSIGNED_BYTE, 0.0f, 0);
}

static void poll_input(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) g_quit_core = true;
        if (e.type == SDL_CONTROLLERDEVICEADDED) {
            int idx = e.cdevice.which;
            if (!g_pad) {
                g_pad = SDL_GameControllerOpen(idx);
                if (g_pad) {
                    SDL_Joystick *js = SDL_GameControllerGetJoystick(g_pad);
                    g_pad_id = SDL_JoystickInstanceID(js);
                    char guid[64] = "";
                    SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(js), guid, sizeof(guid));
                    fprintf(stderr, "Controller connected: %s (vid=0x%04x pid=0x%04x guid=%s)\n",
                            SDL_GameControllerName(g_pad),
                            SDL_GameControllerGetVendor(g_pad),
                            SDL_GameControllerGetProduct(g_pad), guid);
                    sync_log_to_usb();
                    if (g_joy) {
                        SDL_JoystickClose(g_joy);
                        g_joy = NULL;
                        g_joy_id = -1;
                    }
                }
            }
        }
        if (e.type == SDL_CONTROLLERDEVICEREMOVED && g_pad && e.cdevice.which == g_pad_id) {
            fprintf(stderr, "Controller disconnected: %s\n", SDL_GameControllerName(g_pad));
            SDL_GameControllerClose(g_pad);
            g_pad = NULL;
            g_pad_id = -1;
        }
        if (e.type == SDL_JOYDEVICEADDED) {
            int idx = e.jdevice.which;
            if (!SDL_IsGameController(idx) && !g_pad && !g_joy) {
                g_joy = SDL_JoystickOpen(idx);
                if (g_joy) {
                    g_joy_id = SDL_JoystickInstanceID(g_joy);
                    char guid[64] = "";
                    SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(g_joy), guid, sizeof(guid));
                    fprintf(stderr, "Raw joystick fallback: %s (vid=0x%04x pid=0x%04x guid=%s btns=%d axes=%d hats=%d)\n",
                            SDL_JoystickName(g_joy),
                            SDL_JoystickGetVendor(g_joy),
                            SDL_JoystickGetProduct(g_joy), guid,
                            SDL_JoystickNumButtons(g_joy),
                            SDL_JoystickNumAxes(g_joy),
                            SDL_JoystickNumHats(g_joy));
                    sync_log_to_usb();
                }
            }
        }
        if (e.type == SDL_JOYDEVICEREMOVED && g_joy && e.jdevice.which == g_joy_id) {
            fprintf(stderr, "Raw joystick disconnected: %s\n", SDL_JoystickName(g_joy));
            SDL_JoystickClose(g_joy);
            g_joy = NULL;
            g_joy_id = -1;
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
    if (k[SDL_SCANCODE_RSHIFT] || k[SDL_SCANCODE_LSHIFT] || k[SDL_SCANCODE_TAB])
        g_pad_state[RETRO_DEVICE_ID_JOYPAD_SELECT] = 1;
    static bool prev_home = false;
    bool home_down = (k[SDL_SCANCODE_ESCAPE] != 0);
    if (g_pad) {
        g_analog_lx = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTX);
        g_analog_ly = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTY);
        g_analog_rx = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTX);
        g_analog_ry = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTY);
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
        if (SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 8000)  g_pad_state[RETRO_DEVICE_ID_JOYPAD_L2] = 1;
        if (SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 8000) g_pad_state[RETRO_DEVICE_ID_JOYPAD_R2] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_LEFTSTICK))     g_pad_state[RETRO_DEVICE_ID_JOYPAD_L3] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_RIGHTSTICK))    g_pad_state[RETRO_DEVICE_ID_JOYPAD_R3] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_START))      g_pad_state[RETRO_DEVICE_ID_JOYPAD_START] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_BACK))       g_pad_state[RETRO_DEVICE_ID_JOYPAD_SELECT] = 1;
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_GUIDE))
            home_down = true;
    } else if (g_joy) {
        int naxes = SDL_JoystickNumAxes(g_joy);
        int nbtns = SDL_JoystickNumButtons(g_joy);
        int nhats = SDL_JoystickNumHats(g_joy);
        g_analog_lx = (naxes > 0) ? SDL_JoystickGetAxis(g_joy, 0) : 0;
        g_analog_ly = (naxes > 1) ? SDL_JoystickGetAxis(g_joy, 1) : 0;
        g_analog_rx = (naxes > 2) ? SDL_JoystickGetAxis(g_joy, 2) : 0;
        g_analog_ry = (naxes > 3) ? SDL_JoystickGetAxis(g_joy, 3) : 0;
        if (nhats > 0) {
            Uint8 hat = SDL_JoystickGetHat(g_joy, 0);
            if (hat & SDL_HAT_UP)    g_pad_state[RETRO_DEVICE_ID_JOYPAD_UP] = 1;
            if (hat & SDL_HAT_DOWN)  g_pad_state[RETRO_DEVICE_ID_JOYPAD_DOWN] = 1;
            if (hat & SDL_HAT_LEFT)  g_pad_state[RETRO_DEVICE_ID_JOYPAD_LEFT] = 1;
            if (hat & SDL_HAT_RIGHT) g_pad_state[RETRO_DEVICE_ID_JOYPAD_RIGHT] = 1;
        }
        if (nbtns > 0 && SDL_JoystickGetButton(g_joy, 0))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_B] = 1;
        if (nbtns > 1 && SDL_JoystickGetButton(g_joy, 1))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_A] = 1;
        if (nbtns > 2 && SDL_JoystickGetButton(g_joy, 2))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_Y] = 1;
        if (nbtns > 3 && SDL_JoystickGetButton(g_joy, 3))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_X] = 1;
        if (nbtns > 4 && SDL_JoystickGetButton(g_joy, 4))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_L] = 1;
        if (nbtns > 5 && SDL_JoystickGetButton(g_joy, 5))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_R] = 1;
        if (nbtns > 6 && SDL_JoystickGetButton(g_joy, 6))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_SELECT] = 1;
        if (nbtns > 7 && SDL_JoystickGetButton(g_joy, 7))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_START] = 1;
        if (nbtns > 8 && SDL_JoystickGetButton(g_joy, 8))  home_down = true;
        if (nbtns > 9 && SDL_JoystickGetButton(g_joy, 9))  g_pad_state[RETRO_DEVICE_ID_JOYPAD_L3] = 1;
        if (nbtns > 10 && SDL_JoystickGetButton(g_joy, 10)) g_pad_state[RETRO_DEVICE_ID_JOYPAD_R3] = 1;
        if (naxes > 4 && SDL_JoystickGetAxis(g_joy, 4) > 8000) g_pad_state[RETRO_DEVICE_ID_JOYPAD_L2] = 1;
        if (naxes > 5 && SDL_JoystickGetAxis(g_joy, 5) > 8000) g_pad_state[RETRO_DEVICE_ID_JOYPAD_R2] = 1;
    } else {
        g_analog_lx = 0; g_analog_ly = 0;
        g_analog_rx = 0; g_analog_ry = 0;
    }
    if (home_down && !prev_home)
        g_pause_req = true;
    prev_home = home_down;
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
        case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
            if (data) {
                g_disk_cb = *(const struct retro_disk_control_callback *)data;
                return true;
            }
            return false;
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
        case RETRO_ENVIRONMENT_SET_GEOMETRY:
            if (data) {
                const struct retro_game_geometry *geom = (const struct retro_game_geometry *)data;
                if (geom->aspect_ratio > 0.1f) {
                    g_game_aspect = geom->aspect_ratio;
                } else if (geom->base_height > 0) {
                    g_game_aspect = (float)geom->base_width / (float)geom->base_height;
                }
                fprintf(stderr, "SET_GEOMETRY: %ux%u ar=%.3f\n",
                        geom->base_width, geom->base_height, g_game_aspect);
            }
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
                    /* Per-core optimized defaults for Raspberry Pi 3B:
                     * - No video/audio filters
                     * - Accurate 2D / Balanced 3D
                     * - Exact aspect ratio, no frameskip, no overclock
                     */
                    static const struct { const char *k; const char *v; } k_overrides[] = {
                        /* N64 (mupen64plus) — Balanced 3D */
                        { "mupen64plus-cpucore",               "dynamic_recompiler" },
                        { "mupen64plus-rspmode",               "HLE" },
                        { "mupen64plus-43screensize",          "320x240" },
                        { "mupen64plus-aspect",                "4:3" },
                        { "mupen64plus-BilinearMode",          "standard" },
                        { "mupen64plus-MultiSampling",         "0" },
                        { "mupen64plus-EnableFBEmulation",     "True" },
                        { "mupen64plus-EnableCopyColorToRDRAM","Off" },
                        { "mupen64plus-EnableCopyDepthToRDRAM","Off" },
                        { "mupen64plus-EnableHWLighting",      "False" },
                        { "mupen64plus-EnableLegacyBlending",  "True" },
                        { "mupen64plus-EnableFragmentDepthWrite","False" },
                        { "mupen64plus-EnableShadersStorage",  "True" },
                        { "mupen64plus-txFilterMode",          "None" },
                        { "mupen64plus-txEnhancementMode",     "None" },
                        { "mupen64plus-txHiresEnable",         "False" },
                        { "mupen64plus-CountPerOp",            "0" },

                        /* PSX (pcsx_rearmed) — Balanced 3D */
                        { "pcsx_rearmed_drc",                  "enabled" },
                        { "pcsx_rearmed_drc_thread",           "auto" },
                        { "pcsx_rearmed_gpu_thread_rendering", "auto" },
                        { "pcsx_rearmed_frameskip_type",       "disabled" },
                        { "pcsx_rearmed_psxclock",             "auto" },
                        { "pcsx_rearmed_neon_enhancement_enable","disabled" },
                        { "pcsx_rearmed_neon_enhancement_no_main","disabled" },
                        { "pcsx_rearmed_rgb32_output",         "disabled" },
                        { "pcsx_rearmed_show_overscan",        "disabled" },

                        /* SNES (snes9x2010) — Accurate 2D */
                        { "snes9x_2010_blargg",                "disabled" },
                        { "snes9x_2010_mode7_hires",           "disabled" },
                        { "snes9x_2010_pseudo_hires_blend",    "disabled" },
                        { "snes9x_2010_frameskip",             "disabled" },
                        { "snes9x_2010_overclock",             "disabled" },
                        { "snes9x_2010_overclock_cycles",      "disabled" },
                        { "snes9x_2010_superfx_cycle_accuracy","enabled" },
                        { "snes9x_2010_threaded_ppu",          "disabled" },

                        /* NES (nestopia) — Accurate 2D */
                        { "nestopia_blargg_ntsc_filter",       "disabled" },
                        { "nestopia_audio_filter",             "disabled" },
                        { "nestopia_aspect",                   "auto" },
                        { "nestopia_nospritelimit",            "disabled" },

                        /* GBA (mgba) — Accurate 2D */
                        { "mgba_color_correction",             "OFF" },
                        { "mgba_interframe_blending",          "OFF" },
                        { "mgba_audio_low_pass_filter",        "disabled" },
                        { "mgba_frameskip",                    "disabled" },

                        /* Mega Drive / SMS / 32X / CD (picodrive) — Accurate 2D */
                        { "picodrive_drc",                     "enabled" },
                        { "picodrive_renderer",                "accurate" },
                        { "picodrive_aspect",                  "4/3" },
                        { "picodrive_fm_filter",               "off" },
                        { "picodrive_audio_filter",            "disabled" },
                        { "picodrive_frameskip",               "disabled" },
                        { "picodrive_overclk68k",              "disabled" },
                        { "picodrive_sprlim",                  "disabled" },
                        { "picodrive_input1",                  "6 button pad" },
                        { "picodrive_input2",                  "6 button pad" },

                        /* Atari 2600 (stella2014) — Accurate 2D */
                        { "stella2014_low_pass_filter",        "disabled" },
                        { "stella2014_mix_frames",             "disabled" },

                        /* MAME 2003-Plus (Arcade) — Skip nag / warning screens, allow TAB/F2 pulses */
                        { "mame2003-plus_skip_disclaimer",    "enabled" },
                        { "mame2003-plus_skip_warnings",      "enabled" },
                        { "mame2003-plus_input_interface",    "simultaneous" },

                        /* Rednukem-Duke (Duke Nukem 3D) — 320x240 Native 4:3 */
                        { "rednukem_duke_resolution",          "320x240" },
                        { "rednukem_duke_freeaim",             "enabled" },

                        /* EDuke32 (Duke Nukem 3D) — 320x240 Native 4:3 */
                        { "eduke32_resolution",                "320x240" },
                        { "eduke32_freeaim",                   "enabled" },

                        /* VoidSW (Shadow Warrior) — 320x240 Native 4:3 */
                        { "voidsw_resolution",                 "320x240" },
                        { "voidsw_freeaim",                    "enabled" },

                        /* NBlood (Blood) — 320x240 Native 4:3 */
                        { "nblood_resolution",                 "320x240" },
                        { "nblood_freeaim",                    "enabled" },

                        /* PrBoom (Doom / Heretic / Hexen) — Classic 320x200 */
                        { "prboom-renderer",                   "software" },
                        { "prboom-resolution",                 "320x200" },
                        { "prboom-sound_samplerate",           "44100" },
                        { "prboom-find_recursive_on",          "enabled" },

                        /* TyrQuake (Quake 1) — Classic 320x200 */
                        { "tyrquake_renderer",                 "software" },
                        { "tyrquake_resolution",               "320x200" },
                        { "tyrquake_framerate",                "60" },
                        { "tyrquake_sound_samplerate",         "44100" },

                        /* VitaQuake2 (Quake 2) — 240p Balanced GLES2 */
                        { "vitaquakeii_renderer",              "opengl" },
                        { "vitaquakeii_resolution",            "320x240" },
                        { "vitaquakeii_framerate",             "60" },
                        { "vitaquakeii_sound_samplerate",      "44100" },
                        { "vitaquakeii_sw_colored_lighting",   "disabled" },
                        { "vitaquakeii_sw_dithered_filtering", "disabled" },
                        { "vitaquakeii_gl_texture_filtering",  "nearest" },

                        /* VitaQuake3 (Quake 3) — 480p Balanced GLES2 */
                        { "vitaquakeiii_renderer",             "auto" },
                        { "vitaquakeiii_resolution",           "640x480" },
                        { "vitaquakeiii_framerate",            "60" },
                        { "vitaquakeiii_audio_samplerate",     "44100" },
                        { "vitaquakeiii_shadows",              "disabled" },
                        { "vitaquakeiii_dynamic_lights",       "disabled" },
                        { "vitaquakeiii_filter",               "nearest" },
                    };
                    for (size_t i = 0; i < sizeof(k_overrides) / sizeof(k_overrides[0]); i++) {
                        if (strcmp(var->key, k_overrides[i].k) == 0) {
                            var->value = k_overrides[i].v;
                            return true;
                        }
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
        float ar = g_cfg.aspect_full ? 0.0f : ((g_game_aspect > 0.1f) ? g_game_aspect : ((float)w / (float)h));
        float sx = 1.0f, sy = 1.0f;
        if (ar > 0.1f && dw > 0 && dh > 0) {
            float disp_ar = (float)dw / (float)dh;
            if (ar > disp_ar) sy = disp_ar / ar;
            else              sx = ar / disp_ar;
        }
        GLfloat verts[8] = { -sx, -sy,  sx, -sy,  -sx, sy,  sx, sy };
        static const GLfloat uvs_bl[8] = {  0, 0,  1, 0,   0,1,  1,1 };
        static const GLfloat uvs_tl[8] = {  0, 1,  1, 1,   0,0,  1,0 };
        draw_quad_with_filter(dw, dh, w, h, verts, g_hw_cb.bottom_left_origin ? uvs_bl : uvs_tl, g_cfg.video_smooth);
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
    float ar = g_cfg.aspect_full ? 0.0f : ((g_game_aspect > 0.1f) ? g_game_aspect : ((float)w / (float)h));
    int filter_mode = g_cfg.video_smooth;
    if (g_pixel_fmt == RETRO_PIXEL_FORMAT_RGB565) {
        const uint16_t *pixels = (const uint16_t *)data;
        if (pitch != w * 2) {
            uint16_t *dst = (uint16_t *)g_conv_buf;
            for (unsigned y = 0; y < h; y++) {
                memcpy(dst + y * w, (const uint8_t *)data + y * pitch, w * 2);
            }
            pixels = dst;
        }
        upload_and_draw_tex(pixels, w, h, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, ar, filter_mode);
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
    upload_and_draw_tex(g_conv_buf, w, h, GL_RGBA, GL_UNSIGNED_BYTE, ar, filter_mode);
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

static bool g_is_mame = false;
static int  g_kbd_pulse_key = 0;
static int  g_kbd_pulse_frames = 0;

static int16_t retro_input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port != 0) return 0;
    if (device == RETRO_DEVICE_KEYBOARD) {
        return (g_kbd_pulse_frames > 0 && (int)id == g_kbd_pulse_key) ? 1 : 0;
    }
    if (device == RETRO_DEVICE_ANALOG) {
        if (index == RETRO_DEVICE_INDEX_ANALOG_LEFT) {
            if (id == RETRO_DEVICE_ID_ANALOG_X) return g_analog_lx;
            if (id == RETRO_DEVICE_ID_ANALOG_Y) return g_analog_ly;
        } else if (index == RETRO_DEVICE_INDEX_ANALOG_RIGHT) {
            if (id == RETRO_DEVICE_ID_ANALOG_X) return g_analog_rx;
            if (id == RETRO_DEVICE_ID_ANALOG_Y) return g_analog_ry;
        }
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

static void do_system_power(bool reboot) {
    save_settings();
    sync_log_to_usb();
    draw_rect(0, 0, 640, 360, COL_BG);
    draw_rrect(160, 128, 320, 84, COL_BAR);
    draw_border(160, 128, 320, 84, COL_ACCENT);
    draw_text_center(320, 154, reboot ? "REBOOTING..." : "SHUTTING DOWN...", COL_TEXT, 2);
    draw_text_center(320, 184, "SYNCING FILESYSTEM", COL_MUTED, 1);
    present_rgba(g_ui_fb, 640, 360);
    sync();
    SDL_Delay(400);
    sync();
    if (system(reboot ? "reboot" : "poweroff") != 0)
        fprintf(stderr, "power command failed\n");
    SDL_Delay(3000);
}

static void show_power_menu(void) {
    /* Wait until HOME / ESC is released so we don't bounce */
    for (int i = 0; i < 60; i++) {
        poll_input();
        bool home = g_pad && SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_GUIDE);
        const Uint8 *k = SDL_GetKeyboardState(NULL);
        if (!home && !k[SDL_SCANCODE_ESCAPE]) break;
        SDL_Delay(10);
    }
    g_pause_req = false;

    int sel = 0; /* 0=CANCEL, 1=REBOOT, 2=SHUTDOWN */
    uint8_t prev_up = 1, prev_dn = 1, prev_ok = 1, prev_bk = 1;
    const char *items[3] = { "CANCEL", "REBOOT", "SHUTDOWN" };

    while (1) {
        poll_input();
        uint8_t up = g_pad_state[RETRO_DEVICE_ID_JOYPAD_UP];
        uint8_t dn = g_pad_state[RETRO_DEVICE_ID_JOYPAD_DOWN];
        uint8_t ok = g_pad_state[RETRO_DEVICE_ID_JOYPAD_B] || g_pad_state[RETRO_DEVICE_ID_JOYPAD_START];
        uint8_t bk = g_pad_state[RETRO_DEVICE_ID_JOYPAD_A];

        if (g_pause_req) { g_pause_req = false; return; }
        if (up && !prev_up) sel = (sel + 2) % 3;
        if (dn && !prev_dn) sel = (sel + 1) % 3;
        if (bk && !prev_bk) return;
        if (ok && !prev_ok) {
            if (sel == 0) return;
            if (sel == 1) { do_system_power(true); return; }
            if (sel == 2) { do_system_power(false); return; }
        }
        prev_up = up; prev_dn = dn; prev_ok = ok; prev_bk = bk;

        draw_rect(0, 0, 640, 360, COL_BG);
        draw_rrect(150, 74, 340, 212, COL_BAR);
        draw_border(150, 74, 340, 212, COL_ACCENT);
        draw_text_center(320, 92, "POWER", COL_TEXT, 2);
        draw_text_center(320, 118, "CONSOLEOS V0.2", COL_MUTED, 1);
        draw_rect(170, 134, 300, 1, COL_BORDER);

        for (int i = 0; i < 3; i++) {
            int y = 148 + i * 38;
            bool active = (i == sel);
            draw_rrect(178, y, 284, 28, active ? COL_SEL : COL_PANEL);
            if (active) draw_border(178, y, 284, 28, COL_ACCENT);
            draw_text_center(320, y + 7, items[i], active ? COL_TEXT : COL_MUTED, 2);
        }

        draw_rect(0, 326, 640, 1, COL_BORDER);
        draw_rect(0, 327, 640, 33, COL_BAR);
        int bx = 18;
        bx += draw_pill(bx, 337, "A", COL_BG, COL_ACCENT) + 4;
        draw_text(bx, 340, "SELECT", COL_MUTED, 1); bx += 54;
        bx += draw_pill(bx, 337, "B", COL_BG, COL_TEXT) + 4;
        draw_text(bx, 340, "CANCEL", COL_MUTED, 1);
        present_rgba(g_ui_fb, 640, 360);
        SDL_Delay(16);
    }
}

static void swap_to_disc(unsigned idx) {
    if (!g_disk_cb.set_eject_state || !g_disk_cb.set_image_index) return;
    unsigned cur = g_disk_cb.get_image_index ? g_disk_cb.get_image_index() : 0;
    if (cur == idx) return;
    fprintf(stderr, "Swapping disc: %u -> %u\n", cur + 1, idx + 1);
    g_disk_cb.set_eject_state(true);
    g_disk_cb.set_image_index(idx);
    g_disk_cb.set_eject_state(false);
}

static int show_pause_menu(const char *rom_title) {
    if (g_audio) SDL_PauseAudioDevice(g_audio, 1);

    /* Wait until HOME / ESC is released so we don't bounce */
    for (int i = 0; i < 60; i++) {
        poll_input();
        bool home = g_pad && SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_GUIDE);
        const Uint8 *k = SDL_GetKeyboardState(NULL);
        if (!home && !k[SDL_SCANCODE_ESCAPE]) break;
        SDL_Delay(10);
    }
    g_pause_req = false;

    unsigned num_discs = (g_disk_cb.get_num_images) ? g_disk_cb.get_num_images() : 0;
    bool has_swap = (num_discs > 1 && g_disk_cb.set_eject_state && g_disk_cb.set_image_index);

    const char *items[6];
    int item_actions[6]; /* 0=RESUME, 1=RESET, 2=QUIT, 3=DIP_SWITCH, 4=SERVICE_MENU, 9=SWAP_SUBMENU */
    int num_items = 0;
    items[num_items] = "RESUME";       item_actions[num_items++] = 0;
    items[num_items] = "RESET";        item_actions[num_items++] = 1;
    if (has_swap) {
        items[num_items] = "SWAP DISC"; item_actions[num_items++] = 9;
    }
    if (g_is_mame) {
        items[num_items] = "DIP SWITCH";   item_actions[num_items++] = 3;
        items[num_items] = "SERVICE MENU"; item_actions[num_items++] = 4;
    }
    items[num_items] = "QUIT TO MENU"; item_actions[num_items++] = 2;

    int sel = 0;
    bool in_disc_swap = false;
    int sel_disc = g_disk_cb.get_image_index ? (int)g_disk_cb.get_image_index() : 0;

    uint8_t prev_up = 1, prev_dn = 1, prev_ok = 1, prev_bk = 1;

    int ret_action = 0; /* 0=RESUME, 1=RESET, 2=QUIT, 3=DIP_SWITCH, 4=SERVICE_MENU */
    while (1) {
        poll_input();
        uint8_t up = g_pad_state[RETRO_DEVICE_ID_JOYPAD_UP];
        uint8_t dn = g_pad_state[RETRO_DEVICE_ID_JOYPAD_DOWN];
        uint8_t ok = g_pad_state[RETRO_DEVICE_ID_JOYPAD_B] || g_pad_state[RETRO_DEVICE_ID_JOYPAD_START];
        uint8_t bk = g_pad_state[RETRO_DEVICE_ID_JOYPAD_A];

        if (g_pause_req) { g_pause_req = false; ret_action = 0; break; }
        if (!in_disc_swap) {
            if (up && !prev_up) sel = (sel + num_items - 1) % num_items;
            if (dn && !prev_dn) sel = (sel + 1) % num_items;
            if (bk && !prev_bk) { ret_action = 0; break; }
            if (ok && !prev_ok) {
                int act = item_actions[sel];
                if (act == 9) {
                    in_disc_swap = true;
                    sel_disc = g_disk_cb.get_image_index ? (int)g_disk_cb.get_image_index() : 0;
                    prev_ok = ok; prev_bk = bk; prev_up = up; prev_dn = dn;
                    continue;
                }
                ret_action = act;
                break;
            }
        } else {
            if (up && !prev_up) sel_disc = (sel_disc + (int)num_discs - 1) % (int)num_discs;
            if (dn && !prev_dn) sel_disc = (sel_disc + 1) % (int)num_discs;
            if (bk && !prev_bk) in_disc_swap = false;
            if (ok && !prev_ok) {
                swap_to_disc((unsigned)sel_disc);
                ret_action = 0;
                break;
            }
        }
        prev_up = up; prev_dn = dn; prev_ok = ok; prev_bk = bk;

        /* GarlicOS-style centered pause card */
        draw_rect(0, 0, 640, 360, COL_BG);
        int row_step = (num_items >= 5) ? 34 : 38;
        int card_h = 78 + num_items * row_step;
        if (card_h > 304) card_h = 304;
        int card_y = (326 - card_h) / 2;
        if (card_y < 8) card_y = 8;
        draw_rrect(150, card_y, 340, card_h, COL_BAR);
        draw_border(150, card_y, 340, card_h, COL_ACCENT);
        draw_text_center(320, card_y + 18, in_disc_swap ? "SWAP DISC" : "PAUSED", COL_TEXT, 2);
        char sub[48];
        snprintf(sub, sizeof(sub), "%.42s", rom_title);
        draw_text_center(320, card_y + 42, sub, COL_MUTED, 1);
        draw_rect(170, card_y + 56, 300, 1, COL_BORDER);

        if (!in_disc_swap) {
            for (int i = 0; i < num_items; i++) {
                int y = card_y + 66 + i * row_step;
                bool active = (i == sel);
                draw_rrect(178, y, 284, 26, active ? COL_SEL : COL_PANEL);
                if (active) draw_border(178, y, 284, 26, COL_ACCENT);
                draw_text_center(320, y + 6, items[i], active ? COL_TEXT : COL_MUTED, 2);
            }
        } else {
            unsigned cur_disc = g_disk_cb.get_image_index ? g_disk_cb.get_image_index() : 0;
            for (int i = 0; i < (int)num_discs && i < 5; i++) {
                int y = card_y + 68 + i * 32;
                bool active = (i == sel_disc);
                draw_rrect(178, y, 284, 24, active ? COL_SEL : COL_PANEL);
                if (active) draw_border(178, y, 284, 24, COL_ACCENT);
                char dlbl[32];
                snprintf(dlbl, sizeof(dlbl), "DISC %d", i + 1);
                draw_text(196, y + 5, dlbl, active ? COL_TEXT : COL_MUTED, 2);
                if ((unsigned)i == cur_disc) {
                    draw_pill(402, y + 5, "ACTIVE", COL_GREEN, COL_BG);
                }
            }
        }

        draw_rect(0, 326, 640, 1, COL_BORDER);
        draw_rect(0, 327, 640, 33, COL_BAR);
        int bx = 18;
        bx += draw_pill(bx, 337, "A", COL_BG, COL_ACCENT) + 4;
        draw_text(bx, 340, in_disc_swap ? "SWAP" : "SELECT", COL_MUTED, 1); bx += 54;
        bx += draw_pill(bx, 337, "B", COL_BG, COL_TEXT) + 4;
        draw_text(bx, 340, in_disc_swap ? "BACK" : "RESUME", COL_MUTED, 1);
        present_rgba(g_ui_fb, 640, 360);
        SDL_Delay(16);
    }

    if (g_audio && g_aud_started) SDL_PauseAudioDevice(g_audio, 0);
    return ret_action;
}

static void crash_signal_handler(int sig);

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
    void (*r_reset)(void) = dlsym(h, "retro_reset");
    void (*r_set_port_dev)(unsigned, unsigned) = dlsym(h, "retro_set_controller_port_device");
    void *(*r_mem)(unsigned) = dlsym(h, "retro_get_memory_data");
    size_t (*r_memsz)(unsigned) = dlsym(h, "retro_get_memory_size");

    g_pixel_fmt = RETRO_PIXEL_FORMAT_RGB565;
    g_hw_active = false;
    g_hw_logged = 0;
    g_is_mame = (strstr(core_path, "mame") != NULL);
    g_kbd_pulse_key = 0;
    g_kbd_pulse_frames = 0;
    g_aud_status_cb = NULL;
    memset(&g_disk_cb, 0, sizeof(g_disk_cb));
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
    if (has_ext_ci(rom_path, "zip") && !sinfo.block_extract && !strstr(core_path, "mame")) {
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
        /* Re-install crash handler after core init (loguru overrides signal handlers) */
        signal(SIGSEGV, crash_signal_handler);
        signal(SIGABRT, crash_signal_handler);
        signal(SIGBUS,  crash_signal_handler);
        signal(SIGFPE,  crash_signal_handler);
        signal(SIGILL,  crash_signal_handler);
        if (r_set_port_dev) {
            if (strstr(core_path, "tyrquake"))
                r_set_port_dev(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2)); /* RETRO_DEVICE_MODERN (dual-analog FPS) */
            else if (strstr(core_path, "vitaquake"))
                r_set_port_dev(0, RETRO_DEVICE_ANALOG);
        }
        if (g_initial_disc_index > 0) {
            swap_to_disc((unsigned)g_initial_disc_index);
            g_initial_disc_index = 0;
        }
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
        g_audio = g_cfg.audio_enabled ? SDL_OpenAudioDevice(NULL, 0, &want, &have, 0) : 0;
        /* Audio starts paused and unpauses automatically once prebuffered */
        g_game_aspect = (av.geometry.aspect_ratio > 0.1f)
            ? av.geometry.aspect_ratio
            : (av.geometry.base_height > 0 ? (float)av.geometry.base_width / (float)av.geometry.base_height : 4.0f / 3.0f);
        fprintf(stderr, "AV: %ux%u ar=%.3f fps=%.3f audio_want=%d audio_have=%d/%d\n",
                av.geometry.base_width, av.geometry.base_height, g_game_aspect,
                av.timing.fps, want.freq, have.freq, have.samples);

        /* Load SRAM if present (use M3U base name when launching a disc from a playlist) */
        char srm_path[PATH_MAX_LEN];
        const char *base = strrchr(rom_path, '/');
        const char *save_name = g_save_name_override[0] ? g_save_name_override : (base ? base + 1 : rom_path);
        snprintf(srm_path, sizeof(srm_path), DATA_DIR "/saves/%s.srm", save_name);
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
        g_pause_req = false;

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
            if (g_pause_req) {
                const char *bn = strrchr(rom_path, '/');
                int choice = show_pause_menu(bn ? bn + 1 : rom_path);
                if (choice == 1 && r_reset) {
                    r_reset();
                    g_aud_r = g_aud_w = 0;
                    g_aud_started = false;
                } else if (choice == 2) {
                    g_quit_core = true;
                    break;
                } else if (choice == 3) {
                    g_kbd_pulse_key = RETROK_TAB;
                    g_kbd_pulse_frames = 10;
                } else if (choice == 4) {
                    g_kbd_pulse_key = RETROK_F2;
                    g_kbd_pulse_frames = 10;
                }
                next_tick = SDL_GetPerformanceCounter() + frame_ticks;
                continue;
            }
            if (g_aud_status_cb) {
                unsigned used = aud_ring_used();
                unsigned occ = (used >= g_aud_target_frames) ? 100 : (used * 100 / g_aud_target_frames);
                g_aud_status_cb(g_aud_started, occ, occ < 25);
            }
            r_run();
            g_run_calls++;
            if (g_kbd_pulse_frames > 0) g_kbd_pulse_frames--;
            /* TyrQuake runs quake.rc/default.cfg (unbindall) on the first frame, wiping binds set before r_run(). */
            if (g_run_calls == 2 && r_set_port_dev && strstr(core_path, "tyrquake")) {
                r_set_port_dev(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2));
                fprintf(stderr, "tyrquake: applied RETRO_DEVICE_MODERN (0x%x) binds after frame 2\n",
                        RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2));
            }
            if (g_run_calls == 30 || g_run_calls == 180 || (g_run_calls <= 600 && (g_run_calls % 60) == 0)) {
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
    /* Build Engine cores (eduke32/rednukem/voidsw/nblood) keep dirty global/TLS state across reloads.
     * Relaunch ConsoleOS cleanly so exiting and re-entering never crashes. */
    if (strstr(core_path, "eduke32") || strstr(core_path, "rednukem") ||
        strstr(core_path, "voidsw")  || strstr(core_path, "nblood")) {
        sync_log_to_usb();
        /* Hide tty1 text/cursor during the brief KMSDRM relaunch */
        FILE *tty = fopen("/dev/tty1", "w");
        if (tty) { fputs("\033[2J\033[H\033[?25l", tty); fclose(tty); }
        SDL_Quit();
        execl("/usr/bin/consoleos", "consoleos", (char *)NULL);
        _exit(0);
    }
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
    if (!g_cfg.usb_log) return;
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

static int parse_m3u_discs(const char *m3u_path, char names[][256], char paths[][PATH_MAX_LEN], int max_discs) {
    FILE *f = fopen(m3u_path, "r");
    if (!f) return 0;
    char dir[PATH_MAX_LEN] = "";
    const char *slash = strrchr(m3u_path, '/');
    if (slash) {
        size_t dl = (size_t)(slash - m3u_path);
        if (dl >= sizeof(dir)) dl = sizeof(dir) - 1;
        memcpy(dir, m3u_path, dl);
        dir[dl] = '\0';
    }
    int n = 0;
    char line[PATH_MAX_LEN];
    while (fgets(line, sizeof(line), f) && n < max_discs) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t'))
            line[--len] = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#') continue;
        /* Convert Windows backslashes if present */
        for (char *q = p; *q; q++) if (*q == '\\') *q = '/';
        const char *bn = strrchr(p, '/');
        bn = bn ? (bn + 1) : p;
        snprintf(names[n], 256, "%s", bn);
        if (p[0] == '/')
            snprintf(paths[n], PATH_MAX_LEN, "%s", p);
        else if (dir[0])
            snprintf(paths[n], PATH_MAX_LEN, "%s/%s", dir, p);
        else
            snprintf(paths[n], PATH_MAX_LEN, "%s", p);
        n++;
    }
    fclose(f);
    return n;
}

static bool name_in_list_ci(const char *name, char list[][256], int count) {
    for (int i = 0; i < count; i++) {
        if (strcasecmp(name, list[i]) == 0) return true;
    }
    return false;
}

static bool find_port_entry_in_dir(const char *dir, char *out_path, size_t out_sz, int depth);

static int scan_roms_dir(const char *dirpath, bool is_usb, bool is_ports, rom_entry_t *out, int count) {
    DIR *d = opendir(dirpath);
    if (!d) return count;

    /* First pass: gather all disc filenames referenced by any .m3u in this dir */
    static char hidden_discs[MAX_ROMS][256];
    int num_hidden = 0;
    struct dirent *de;
    while ((de = readdir(d)) && num_hidden < MAX_ROMS) {
        if (de->d_name[0] == '.') continue;
        if (has_ext_ci(de->d_name, "m3u")) {
            char m3u_full[PATH_MAX_LEN];
            int len = snprintf(m3u_full, sizeof(m3u_full), "%s/%s", dirpath, de->d_name);
            if (len < 0 || (size_t)len >= sizeof(m3u_full)) continue;
            static char dnames[16][256];
            static char dpaths[16][PATH_MAX_LEN];
            int nd = parse_m3u_discs(m3u_full, dnames, dpaths, 16);
            for (int i = 0; i < nd && num_hidden < MAX_ROMS; i++) {
                snprintf(hidden_discs[num_hidden++], 256, "%s", dnames[i]);
            }
        }
    }
    rewinddir(d);

    /* Second pass: add ROMs (and game subfolders for Ports) */
    while ((de = readdir(d)) && count < MAX_ROMS) {
        if (de->d_name[0] == '.') continue;
        if (!has_ext_ci(de->d_name, "m3u") && name_in_list_ci(de->d_name, hidden_discs, num_hidden))
            continue;
        char full[PATH_MAX_LEN];
        struct stat st;
        int len = snprintf(full, sizeof(full), "%s/%s", dirpath, de->d_name);
        if (len < 0 || (size_t)len >= sizeof(full)) continue;
        if (stat(full, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            snprintf(out[count].name, sizeof(out[count].name), "%s", de->d_name);
            snprintf(out[count].path, sizeof(out[count].path), "%s", full);
            out[count].is_usb = is_usb;
            count++;
        } else if (is_ports && S_ISDIR(st.st_mode)) {
            char entry[PATH_MAX_LEN];
            if (find_port_entry_in_dir(full, entry, sizeof(entry), 0)) {
                snprintf(out[count].name, sizeof(out[count].name), "%s", de->d_name);
                snprintf(out[count].path, sizeof(out[count].path), "%s", entry);
                out[count].is_usb = is_usb;
                count++;
            }
        }
    }
    closedir(d);
    return count;
}

static int cmp_rom_entries(const void *a, const void *b) {
    const rom_entry_t *ra = (const rom_entry_t *)a;
    const rom_entry_t *rb = (const rom_entry_t *)b;
    return strcasecmp(ra->name, rb->name);
}

static const char *core_for_rom(const system_def_t *sys, const char *rom_name) {
    if (strcmp(sys->id, "ports") != 0) return sys->core;
    if (has_ext_ci(rom_name, "rff") || strcasestr(rom_name, "blood"))
        return "nblood_libretro.so";
    if (has_ext_ci(rom_name, "grp")) {
        if (strcasestr(rom_name, "sw") || strcasestr(rom_name, "shadow"))
            return "voidsw_libretro.so";
        return "rednukem_duke_libretro.so";
    }
    if (strcasestr(rom_name, "shadow") || strcasestr(rom_name, "voidsw"))
        return "voidsw_libretro.so";
    if (strcasestr(rom_name, "duke3d") || strcasestr(rom_name, "eduke") || strcasestr(rom_name, "rednukem"))
        return "rednukem_duke_libretro.so";
    if (has_ext_ci(rom_name, "wad") || strcasestr(rom_name, "doom") ||
        strcasestr(rom_name, "heretic") || strcasestr(rom_name, "hexen") ||
        strcasestr(rom_name, "prboom"))
        return "prboom_libretro.so";
    if (has_ext_ci(rom_name, "pk3") || strcasestr(rom_name, "quake3") ||
        strcasestr(rom_name, "q3") || strcasestr(rom_name, "baseq3"))
        return "vitaquake3_libretro.so";
    if (strcasestr(rom_name, "quake2") || strcasestr(rom_name, "q2") ||
        strcasestr(rom_name, "baseq2"))
        return "vitaquake2_libretro.so";
    return "tyrquake_libretro.so";
}

/* Find launch file inside a Ports game subfolder (handles pak0.pak, id1/pak0.pak, baseq2/pak0.pak, baseq3/pak0.pk3, *.wad) */
static bool find_port_entry_in_dir(const char *dir, char *out_path, size_t out_sz, int depth) {
    if (depth > 2) return false;
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *de;
    char fallback[PATH_MAX_LEN] = "";
    char subdirs[16][PATH_MAX_LEN];
    int nsub = 0;

    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char full[PATH_MAX_LEN];
        struct stat st;
        int len = snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        if (len < 0 || (size_t)len >= sizeof(full)) continue;
        if (stat(full, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            if (strcasecmp(de->d_name, "vacation.grp") == 0 ||
                strcasecmp(de->d_name, "nwinter.grp") == 0 ||
                strcasecmp(de->d_name, "dukedc.grp") == 0 ||
                strcasecmp(de->d_name, "pak0.pak") == 0 ||
                strcasecmp(de->d_name, "pak0.pk3") == 0 ||
                strcasecmp(de->d_name, "sw.grp") == 0 ||
                strcasecmp(de->d_name, "blood.rff") == 0) {
                snprintf(out_path, out_sz, "%s", full);
                closedir(d);
                return true;
            }
            if (strcasecmp(de->d_name, "duke3d.grp") == 0) {
                snprintf(fallback, sizeof(fallback), "%s", full);
            } else if (!fallback[0] && (has_ext_ci(de->d_name, "wad") ||
                                 has_ext_ci(de->d_name, "grp") ||
                                 has_ext_ci(de->d_name, "rff") ||
                                 has_ext_ci(de->d_name, "pak") ||
                                 has_ext_ci(de->d_name, "pk3"))) {
                snprintf(fallback, sizeof(fallback), "%s", full);
            }
        } else if (S_ISDIR(st.st_mode) && nsub < 16) {
            snprintf(subdirs[nsub++], PATH_MAX_LEN, "%s", full);
        }
    }
    closedir(d);
    if (fallback[0]) {
        snprintf(out_path, out_sz, "%s", fallback);
        return true;
    }
    for (int i = 0; i < nsub; i++) {
        if (find_port_entry_in_dir(subdirs[i], out_path, out_sz, depth + 1))
            return true;
    }
    return false;
}

static bool has_any_rom_in_dir(const char *dirpath, bool is_ports) {
    DIR *d = opendir(dirpath);
    if (!d) return false;
    struct dirent *de;
    bool found = false;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char full[PATH_MAX_LEN];
        struct stat st;
        int len = snprintf(full, sizeof(full), "%s/%s", dirpath, de->d_name);
        if (len <= 0 || (size_t)len >= sizeof(full)) continue;
        if (stat(full, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            found = true;
            break;
        }
        if (is_ports && S_ISDIR(st.st_mode)) {
            char dummy[PATH_MAX_LEN];
            if (find_port_entry_in_dir(full, dummy, sizeof(dummy), 0)) {
                found = true;
                break;
            }
        }
    }
    closedir(d);
    return found;
}

static int build_visible_systems(int out_idx[NUM_SYSTEMS]) {
    char usb[MAX_USB_DRIVES][64];
    int nu = list_usb_drives(usb);
    char dirpath[PATH_MAX_LEN];
    int count = 0;
    for (int s = 0; s < NUM_SYSTEMS; s++) {
        bool has = false;
        const char *id = g_systems[s].id;
        bool is_ports = (strcmp(id, "ports") == 0);
        for (int i = 0; i < nu && !has; i++) {
            snprintf(dirpath, sizeof(dirpath), MEDIA_DIR "/%s/roms/%s", usb[i], id);
            if (has_any_rom_in_dir(dirpath, is_ports)) { has = true; break; }
            snprintf(dirpath, sizeof(dirpath), MEDIA_DIR "/%s/%s", usb[i], id);
            if (has_any_rom_in_dir(dirpath, is_ports)) { has = true; break; }
        }
        if (!has) {
            snprintf(dirpath, sizeof(dirpath), DATA_DIR "/roms/%s", id);
            if (has_any_rom_in_dir(dirpath, is_ports)) has = true;
        }
        if (has) out_idx[count++] = s;
    }
    return count;
}

static int scan_roms(const char *sys_id, rom_entry_t *out) {
    int n = 0;
    bool is_ports = (strcmp(sys_id, "ports") == 0);
    char dirpath[PATH_MAX_LEN];
    char usb[MAX_USB_DRIVES][64];
    int nu = list_usb_drives(usb);
    for (int i = 0; i < nu; i++) {
        snprintf(dirpath, sizeof(dirpath), MEDIA_DIR "/%s/roms/%s", usb[i], sys_id);
        n = scan_roms_dir(dirpath, true, is_ports, out, n);
        snprintf(dirpath, sizeof(dirpath), MEDIA_DIR "/%s/%s", usb[i], sys_id);
        n = scan_roms_dir(dirpath, true, is_ports, out, n);
    }
    snprintf(dirpath, sizeof(dirpath), DATA_DIR "/roms/%s", sys_id);
    n = scan_roms_dir(dirpath, false, is_ports, out, n);
    if (n > 1) qsort(out, (size_t)n, sizeof(rom_entry_t), cmp_rom_entries);
    return n;
}

static void crash_signal_handler(int sig) {
    fprintf(stderr, "FATAL SIGNAL %d in ConsoleOS!\n", sig);
    sync_log_to_usb();
    _exit(128 + sig);
}

/* === Bluetooth pairing helpers (BlueZ bluetoothctl) === */
#define MAX_BT_DEVICES 16

typedef struct {
    char mac[20];
    char name[64];
    bool paired;
    bool connected;
} bt_device_t;

static bt_device_t g_bt_devs[MAX_BT_DEVICES];
static int g_bt_count = 0;
static bool g_bt_scanning = false;
static char g_bt_status[64] = "READY";

static int bt_find_mac(const char *mac) {
    for (int i = 0; i < g_bt_count; i++) {
        if (strcasecmp(g_bt_devs[i].mac, mac) == 0) return i;
    }
    return -1;
}

static void bt_parse_devices_cmd(const char *cmd, bool mark_paired, bool mark_connected) {
    FILE *p = popen(cmd, "r");
    if (!p) return;
    char line[256];
    while (fgets(line, sizeof(line), p)) {
        line[strcspn(line, "\r\n")] = '\0';
        /* Format: "Device XX:XX:XX:XX:XX:XX Friendly Name" */
        if (strncmp(line, "Device ", 7) != 0) continue;
        const char *mac_start = line + 7;
        if (strlen(mac_start) < 17) continue;
        char mac[20];
        memcpy(mac, mac_start, 17);
        mac[17] = '\0';
        const char *name = (strlen(mac_start) > 18) ? mac_start + 18 : mac;
        int idx = bt_find_mac(mac);
        if (idx < 0) {
            if (g_bt_count >= MAX_BT_DEVICES) continue;
            idx = g_bt_count++;
            memset(&g_bt_devs[idx], 0, sizeof(bt_device_t));
            snprintf(g_bt_devs[idx].mac, sizeof(g_bt_devs[idx].mac), "%s", mac);
            snprintf(g_bt_devs[idx].name, sizeof(g_bt_devs[idx].name), "%s", name);
        } else if (name[0] && strcasecmp(g_bt_devs[idx].name, mac) == 0) {
            snprintf(g_bt_devs[idx].name, sizeof(g_bt_devs[idx].name), "%s", name);
        }
        if (mark_paired) g_bt_devs[idx].paired = true;
        if (mark_connected) g_bt_devs[idx].connected = true;
    }
    pclose(p);
}

static void bt_refresh_devices(void) {
    g_bt_count = 0;
    bt_parse_devices_cmd("bluetoothctl devices 2>/dev/null", false, false);
    bt_parse_devices_cmd("bluetoothctl devices Paired 2>/dev/null", true, false);
    bt_parse_devices_cmd("bluetoothctl devices Connected 2>/dev/null", true, true);
}

static void bt_start_scan(void) {
    FILE *p = popen("bluetoothctl power on 2>&1", "r");
    char err[128] = "";
    int status = -1;
    if (p) {
        while (fgets(err, sizeof(err), p)) {
            err[strcspn(err, "\r\n")] = '\0';
        }
        status = pclose(p);
    }
    if (status != 0) {
        if (err[0]) snprintf(g_bt_status, sizeof(g_bt_status), "BT ERR: %.50s", err);
        else        snprintf(g_bt_status, sizeof(g_bt_status), "BT ADAPTER ERROR");
        g_bt_scanning = false;
        return;
    }
    if (system("bluetoothctl agent NoInputNoOutput >/dev/null 2>&1; bluetoothctl default-agent >/dev/null 2>&1") != 0) {
        /* ignore if agent already registered */
    }
    int rc = system("bluetoothctl --timeout 10 scan on >/dev/null 2>&1 &");
    (void)rc;
    g_bt_scanning = true;
    snprintf(g_bt_status, sizeof(g_bt_status), "SCANNING...");
}

static void bt_connect_device(int idx) {
    if (idx < 0 || idx >= g_bt_count) return;
    char cmd[512];
    const char *mac = g_bt_devs[idx].mac;
    if (g_bt_devs[idx].connected) {
        snprintf(cmd, sizeof(cmd), "bluetoothctl disconnect %s >/dev/null 2>&1", mac);
        int rc = system(cmd);
        snprintf(g_bt_status, sizeof(g_bt_status), rc == 0 ? "DISCONNECTED" : "DISCONNECT FAILED");
    } else {
        /* Keep NoInputNoOutput agent alive inside one bluetoothctl session during pair+trust+connect */
        snprintf(cmd, sizeof(cmd),
                 "{ printf 'agent NoInputNoOutput\\ndefault-agent\\npair %s\\n'; "
                 "sleep 6; "
                 "printf 'trust %s\\nconnect %s\\n'; "
                 "sleep 4; "
                 "printf 'quit\\n'; } | bluetoothctl >/tmp/bt-pair.log 2>&1",
                 mac, mac, mac);
        int rc = system(cmd);
        sync();
        snprintf(g_bt_status, sizeof(g_bt_status), rc == 0 ? "CONNECTED!" : "CONNECT FAILED");
        fprintf(stderr, "BT pair/connect %s rc=%d (SDL_NumJoysticks=%d)\n", mac, rc, SDL_NumJoysticks());
        (void)system("cat /tmp/bt-pair.log >&2 2>/dev/null || true");
        sync_log_to_usb();
    }
    bt_refresh_devices();
}

static void bt_remove_device(int idx) {
    if (idx < 0 || idx >= g_bt_count) return;
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "bluetoothctl remove %s >/dev/null 2>&1", g_bt_devs[idx].mac);
    int rc = system(cmd);
    snprintf(g_bt_status, sizeof(g_bt_status), rc == 0 ? "REMOVED" : "REMOVE FAILED");
    bt_refresh_devices();
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    signal(SIGSEGV, crash_signal_handler);
    signal(SIGABRT, crash_signal_handler);
    signal(SIGBUS,  crash_signal_handler);
    signal(SIGFPE,  crash_signal_handler);
    signal(SIGILL,  crash_signal_handler);
    atexit(sync_log_to_usb);
    fprintf(stderr, "ConsoleOS v0.2 starting...\n");
    {
        FILE *cf = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "r");
        FILE *cg = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "r");
        char freq_s[32] = "?", gov_s[32] = "?";
        if (cf) { if (fgets(freq_s, sizeof(freq_s), cf)) freq_s[strcspn(freq_s, "\n")] = 0; fclose(cf); }
        if (cg) { if (fgets(gov_s, sizeof(gov_s), cg)) gov_s[strcspn(gov_s, "\n")] = 0; fclose(cg); }
        fprintf(stderr, "CPU: %s kHz (governor=%s)\n", freq_s, gov_s);
    }
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK);
    SDL_GameControllerAddMappingsFromFile("/data/gamecontrollerdb.txt");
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

    load_settings();
    apply_cpu_governor();

    const char *gl_ren = (const char *)glGetString(GL_RENDERER);
    if (!gl_ren) gl_ren = "UNKNOWN GPU";

    enum { MODE_SYSTEMS = 0, MODE_ROMS = 1, MODE_SETTINGS = 2, MODE_DISCS = 3, MODE_BLUETOOTH = 4 };
    int mode = MODE_SYSTEMS;
    int sel_sys = 0, sel_rom = 0, sel_set = 0, sel_disc = 0, sel_bt = 0, rom_count = 0, disc_count = 0;
    uint32_t bt_refresh_tick = 0;
    uint32_t bt_scan_start = 0;
    int vis_sys[NUM_SYSTEMS];
    int vis_count = 0;
    int prev_usb_count = -1;
    static char disc_names[16][256];
    static char disc_paths[16][PATH_MAX_LEN];
    static char active_m3u_path[PATH_MAX_LEN];
    static char active_m3u_name[256];
    const int NUM_SETTINGS = 8;
    static rom_entry_t roms[MAX_ROMS];
    char usb_drives[MAX_USB_DRIVES][64];
    int usb_count = 0;
    uint32_t usb_poll_tick = 0;
    uint8_t prev_up = 0, prev_dn = 0, prev_lf = 0, prev_rt = 0, prev_ok = 0, prev_bk = 0;

    while (1) {
        if ((usb_poll_tick++ % 60) == 0) {
            usb_count = list_usb_drives(usb_drives);
            if (usb_count != prev_usb_count) {
                prev_usb_count = usb_count;
                vis_count = build_visible_systems(vis_sys);
                if (sel_sys >= vis_count) sel_sys = vis_count > 0 ? vis_count - 1 : 0;
            }
        }
        static int cached_temp = 0;
        if ((usb_poll_tick % 120) == 1)
            cached_temp = read_cpu_temp_c();

        poll_input();
        uint8_t up = g_pad_state[RETRO_DEVICE_ID_JOYPAD_UP];
        uint8_t dn = g_pad_state[RETRO_DEVICE_ID_JOYPAD_DOWN];
        uint8_t lf = g_pad_state[RETRO_DEVICE_ID_JOYPAD_LEFT];
        uint8_t rt = g_pad_state[RETRO_DEVICE_ID_JOYPAD_RIGHT];
        uint8_t ok = g_pad_state[RETRO_DEVICE_ID_JOYPAD_B] || g_pad_state[RETRO_DEVICE_ID_JOYPAD_START];
        uint8_t bk = g_pad_state[RETRO_DEVICE_ID_JOYPAD_A];
        uint8_t sl = g_pad_state[RETRO_DEVICE_ID_JOYPAD_SELECT];
        uint8_t xb = g_pad_state[RETRO_DEVICE_ID_JOYPAD_X];
        uint8_t yb = g_pad_state[RETRO_DEVICE_ID_JOYPAD_Y];
        static uint8_t prev_sl = 0, prev_xb = 0, prev_yb = 0;

        if (g_pause_req) {
            g_pause_req = false;
            show_power_menu();
            prev_up = 1; prev_dn = 1; prev_lf = 1; prev_rt = 1; prev_ok = 1; prev_bk = 1; prev_sl = 1;
            continue;
        }
        if (mode == MODE_SYSTEMS) {
            if (vis_count > 0) {
                if ((lf && !prev_lf) || (up && !prev_up))
                    sel_sys = (sel_sys + vis_count - 1) % vis_count;
                if ((rt && !prev_rt) || (dn && !prev_dn))
                    sel_sys = (sel_sys + 1) % vis_count;
                if (ok && !prev_ok) {
                    int real_idx = vis_sys[sel_sys];
                    rom_count = scan_roms(g_systems[real_idx].id, roms);
                    sel_rom = 0;
                    mode = MODE_ROMS;
                }
            }
            if (sl && !prev_sl) { sel_set = 0; mode = MODE_SETTINGS; }
        } else if (mode == MODE_ROMS) {
            if (bk && !prev_bk) mode = MODE_SYSTEMS;
            if (rom_count > 0) {
                if (up && !prev_up) sel_rom = (sel_rom + rom_count - 1) % rom_count;
                if (dn && !prev_dn) sel_rom = (sel_rom + 1) % rom_count;
                if (lf && !prev_lf) sel_rom = (sel_rom >= 10) ? sel_rom - 10 : 0;
                if (rt && !prev_rt) sel_rom = (sel_rom + 10 < rom_count) ? sel_rom + 10 : rom_count - 1;
                if (ok && !prev_ok) {
                    int real_idx = vis_sys[sel_sys];
                    const char *cname = core_for_rom(&g_systems[real_idx], roms[sel_rom].path);
                    if (has_ext_ci(roms[sel_rom].name, "m3u")) {
                        disc_count = parse_m3u_discs(roms[sel_rom].path, disc_names, disc_paths, 16);
                        snprintf(active_m3u_path, sizeof(active_m3u_path), "%s", roms[sel_rom].path);
                        snprintf(active_m3u_name, sizeof(active_m3u_name), "%s", roms[sel_rom].name);
                        if (disc_count > 1) {
                            sel_disc = 0;
                            mode = MODE_DISCS;
                        } else {
                            g_save_name_override[0] = '\0';
                            char core_p[PATH_MAX_LEN];
                            resolve_core_path(cname, core_p, sizeof(core_p));
                            run_libretro_game(core_p, roms[sel_rom].path);
                        }
                    } else {
                        g_save_name_override[0] = '\0';
                        char core_p[PATH_MAX_LEN];
                        resolve_core_path(cname, core_p, sizeof(core_p));
                        run_libretro_game(core_p, roms[sel_rom].path);
                    }
                }
            }
        } else if (mode == MODE_DISCS) {
            if (bk && !prev_bk) mode = MODE_ROMS;
            if (up && !prev_up) sel_disc = (sel_disc + disc_count - 1) % disc_count;
            if (dn && !prev_dn) sel_disc = (sel_disc + 1) % disc_count;
            if (ok && !prev_ok) {
                int real_idx = vis_sys[sel_sys];
                char core_p[PATH_MAX_LEN];
                resolve_core_path(g_systems[real_idx].core, core_p, sizeof(core_p));
                snprintf(g_save_name_override, sizeof(g_save_name_override), "%s", active_m3u_name);
                /* Always launch via .m3u so in-game SWAP DISC works from any starting disc */
                g_initial_disc_index = sel_disc;
                run_libretro_game(core_p, active_m3u_path);
                g_initial_disc_index = 0;
                g_save_name_override[0] = '\0';
                mode = MODE_ROMS;
            }
        } else if (mode == MODE_SETTINGS) {
            if (up && !prev_up) sel_set = (sel_set + NUM_SETTINGS - 1) % NUM_SETTINGS;
            if (dn && !prev_dn) sel_set = (sel_set + 1) % NUM_SETTINGS;
            if (bk && !prev_bk) { save_settings(); mode = MODE_SYSTEMS; }
            bool toggle = (lf && !prev_lf) || (rt && !prev_rt) || (ok && !prev_ok);
            if (toggle) {
                switch (sel_set) {
                    case 0: g_cfg.aspect_full   = !g_cfg.aspect_full;   save_settings(); break;
                    case 1:
                        if (lf && !prev_lf) g_cfg.video_smooth = (g_cfg.video_smooth + 3) % 4;
                        else                g_cfg.video_smooth = (g_cfg.video_smooth + 1) % 4;
                        save_settings();
                        break;
                    case 2: g_cfg.audio_filter  = !g_cfg.audio_filter;  save_settings(); break;
                    case 3: g_cfg.audio_enabled = !g_cfg.audio_enabled; save_settings(); break;
                    case 4: g_cfg.cpu_perf      = !g_cfg.cpu_perf;      apply_cpu_governor(); save_settings(); break;
                    case 5: g_cfg.usb_log       = !g_cfg.usb_log;       save_settings(); break;
                    case 6:
                        if (ok && !prev_ok) {
                            save_settings();
                            mode = MODE_BLUETOOTH;
                            sel_bt = 0;
                            bt_refresh_devices();
                            bt_start_scan();
                            bt_scan_start = SDL_GetTicks();
                            bt_refresh_tick = 0;
                            (void)system("(echo '=== BT DEBUG ==='; cat /tmp/bt-boot.log 2>/dev/null; "
                                         "echo '--- /var/lib/bluetooth ---'; ls -laR /var/lib/bluetooth 2>&1; "
                                         "echo '--- bluetoothctl ---'; bluetoothctl list 2>&1; "
                                         "bluetoothctl devices 2>&1; bluetoothctl devices Paired 2>&1) >&2");
                            sync_log_to_usb();
                        }
                        break;
                    case 7: if (ok && !prev_ok) { save_settings(); mode = MODE_SYSTEMS; } break;
                }
            }
        } else { /* MODE_BLUETOOTH */
            uint32_t now = SDL_GetTicks();
            if (g_bt_scanning && (now - bt_scan_start) >= 10500) {
                g_bt_scanning = false;
                if (strcmp(g_bt_status, "SCANNING...") == 0)
                    snprintf(g_bt_status, sizeof(g_bt_status), "READY");
                bt_refresh_devices();
            }
            if ((++bt_refresh_tick % 90) == 0) {
                bt_refresh_devices();
                if (sel_bt >= g_bt_count) sel_bt = g_bt_count > 0 ? g_bt_count - 1 : 0;
            }
            if (bk && !prev_bk) {
                g_bt_scanning = false;
                mode = MODE_SETTINGS;
            }
            if ((xb && !prev_xb)) {
                bt_start_scan();
                bt_scan_start = now;
                bt_refresh_devices();
            }
            if (g_bt_count > 0) {
                if (up && !prev_up) sel_bt = (sel_bt + g_bt_count - 1) % g_bt_count;
                if (dn && !prev_dn) sel_bt = (sel_bt + 1) % g_bt_count;
                if (ok && !prev_ok) {
                    snprintf(g_bt_status, sizeof(g_bt_status),
                             g_bt_devs[sel_bt].connected ? "DISCONNECTING..." : "CONNECTING...");
                    draw_rect(0, 327, 640, 33, COL_BAR);
                    draw_text(18, 340, g_bt_status, COL_ACCENT, 1);
                    present_rgba(g_ui_fb, 640, 360);
                    bt_connect_device(sel_bt);
                }
                if (yb && !prev_yb && g_bt_devs[sel_bt].paired) {
                    bt_remove_device(sel_bt);
                    if (sel_bt >= g_bt_count) sel_bt = g_bt_count > 0 ? g_bt_count - 1 : 0;
                }
            }
        }
        prev_up = up; prev_dn = dn; prev_lf = lf; prev_rt = rt; prev_ok = ok; prev_bk = bk; prev_sl = sl;
        prev_xb = xb; prev_yb = yb;

        /* === GarlicOS-inspired Minimal Dark UI === */
        draw_rect(0, 0, 640, 360, COL_BG);

        /* Top bar */
        draw_rect(0, 0, 640, 34, COL_BAR);
        draw_rect(0, 34, 640, 1, COL_BORDER);
        const char *title = (mode == MODE_SYSTEMS)   ? "CONSOLEOS"
                          : (mode == MODE_ROMS && vis_count > 0) ? g_systems[vis_sys[sel_sys]].name
                          : (mode == MODE_DISCS)     ? "SELECT DISC"
                          : (mode == MODE_BLUETOOTH) ? "BLUETOOTH"
                          :                            "SETTINGS";
        draw_text(18, 10, title, COL_TEXT, 2);

        /* Top-right status pills (USB, TEMP, GOV) */
        int px = 622;
        const char *gov_tag = g_cfg.cpu_perf ? "PERF" : "AUTO";
        px -= text_width(gov_tag, 1) + 10;
        draw_pill(px, 10, gov_tag, COL_ACCENT, COL_PANEL);
        if (cached_temp > 0) {
            char tbuf[16];
            snprintf(tbuf, sizeof(tbuf), "%dC", cached_temp);
            px -= text_width(tbuf, 1) + 14;
            draw_pill(px, 10, tbuf, cached_temp >= 75 ? COL_ACCENT : COL_MUTED, COL_PANEL);
        }
        if (usb_count > 0) {
            px -= text_width("USB", 1) + 14;
            draw_pill(px, 10, "USB", COL_GREEN, COL_PANEL);
        }

        if (mode == MODE_SYSTEMS) {
            if (vis_count == 0) {
                draw_rrect(130, 128, 380, 90, COL_PANEL);
                draw_border(130, 128, 380, 90, COL_BORDER);
                draw_text_center(320, 152, "NO GAMES FOUND", COL_TEXT, 2);
                draw_text_center(320, 184, "INSERT USB DRIVE OR COPY TO /DATA/ROMS/", COL_MUTED, 1);
            } else if (vis_count == 1) {
                int idx = vis_sys[0];
                draw_rrect(220, 94, 200, 156, COL_SEL);
                draw_border(220, 94, 200, 156, COL_ACCENT);
                draw_console_icon(320, 162, idx, COL_TEXT, COL_ACCENT);
                draw_text_center(320, 212, g_systems[idx].name, COL_TEXT, 2);
                draw_text_center(320, 290, "1 / 1", COL_MUTED, 1);
            } else {
                /* GarlicOS-style horizontal carousel (only systems with games) */
                int slots = (vis_count >= 3) ? 3 : 2;
                int prev_i = (sel_sys + vis_count - 1) % vis_count;
                int next_i = (sel_sys + 1) % vis_count;
                int idxs3[3] = { vis_sys[prev_i], vis_sys[sel_sys], vis_sys[next_i] };
                int cxs3[3]  = { 116, 320, 524 };
                int idxs2[2] = { vis_sys[sel_sys], vis_sys[next_i] };
                int cxs2[2]  = { 220, 440 };

                for (int s = 0; s < slots; s++) {
                    int idx = (slots == 3) ? idxs3[s] : idxs2[s];
                    bool active = (slots == 3) ? (s == 1) : (s == 0);
                    int cw = active ? 200 : 148;
                    int ch = active ? 156 : 114;
                    int cx = (slots == 3) ? cxs3[s] : cxs2[s];
                    int cy = 172;
                    int x = cx - cw / 2;
                    int y = cy - ch / 2;

                    draw_rrect(x, y, cw, ch, active ? COL_SEL : COL_PANEL);
                    draw_border(x, y, cw, ch, active ? COL_ACCENT : COL_BORDER);
                    draw_console_icon(cx, cy - (active ? 10 : 8), idx,
                                      active ? COL_TEXT : COL_MUTED,
                                      active ? COL_ACCENT : COL_BORDER);
                    draw_text_center(cx, cy + (active ? 38 : 26), g_systems[idx].name,
                                     active ? COL_TEXT : COL_MUTED, active ? 2 : 1);
                }

                int total_w = vis_count * 12;
                int dx0 = 320 - total_w / 2;
                for (int i = 0; i < vis_count; i++) {
                    draw_rrect(dx0 + i * 12, 276, (i == sel_sys) ? 8 : 4, 4,
                               (i == sel_sys) ? COL_ACCENT : COL_BORDER);
                }
                char cnt[24];
                snprintf(cnt, sizeof(cnt), "%d / %d", sel_sys + 1, vis_count);
                draw_text_center(320, 290, cnt, COL_MUTED, 1);
            }
        } else if (mode == MODE_ROMS) {
            if (rom_count == 0) {
                draw_rrect(160, 128, 320, 84, COL_PANEL);
                draw_border(160, 128, 320, 84, COL_BORDER);
                draw_text_center(320, 150, "NO ROMS FOUND", COL_TEXT, 2);
                draw_text_center(320, 180, "COPY TO /DATA/ROMS/ OR USB DRIVE", COL_MUTED, 1);
            } else {
                int visible = 11;
                int start = (sel_rom > visible - 3) ? sel_rom - (visible - 3) : 0;
                for (int i = 0; i < visible && start + i < rom_count; i++) {
                    int idx = start + i;
                    int y = 46 + i * 25;
                    bool sel = (idx == sel_rom);
                    if (sel) {
                        draw_rrect(18, y - 3, 604, 21, COL_SEL);
                        draw_rect(18, y, 3, 15, COL_ACCENT);
                    }
                    char line[60];
                    snprintf(line, sizeof(line), "%.52s", roms[idx].name);
                    draw_text(30, y + 3, line, sel ? COL_TEXT : COL_MUTED, 1);
                    int badge_x = 612;
                    if (roms[idx].is_usb) {
                        badge_x -= text_width("USB", 1) + 12;
                        draw_pill(badge_x, y + 1, "USB", sel ? COL_GREEN : COL_MUTED, COL_BG);
                        badge_x -= 4;
                    }
                    if (has_ext_ci(roms[idx].name, "m3u")) {
                        badge_x -= text_width("M3U", 1) + 12;
                        draw_pill(badge_x, y + 1, "M3U", sel ? COL_ACCENT : COL_CYAN, COL_BG);
                    }
                }
                char cnt[32];
                snprintf(cnt, sizeof(cnt), "%d / %d", sel_rom + 1, rom_count);
                draw_text(552, 14, cnt, COL_MUTED, 1);
            }
        } else if (mode == MODE_DISCS) {
            draw_text(24, 48, active_m3u_name, COL_ACCENT, 1);
            for (int i = 0; i < disc_count && i < 8; i++) {
                int y = 74 + i * 30;
                bool sel = (i == sel_disc);
                draw_rrect(24, y - 3, 592, 24, sel ? COL_SEL : COL_PANEL);
                if (sel) draw_border(24, y - 3, 592, 24, COL_ACCENT);
                char lbl[80];
                snprintf(lbl, sizeof(lbl), "DISC %d: %.50s", i + 1, disc_names[i]);
                draw_text(38, y + 5, lbl, sel ? COL_TEXT : COL_MUTED, 1);
                if (i == 0) {
                    draw_pill(550, y + 3, "M3U", sel ? COL_GREEN : COL_MUTED, COL_BG);
                }
            }
        } else if (mode == MODE_SETTINGS) {
            const char *names[8] = {
                "ASPECT RATIO",
                "VIDEO FILTER",
                "AUDIO FILTER",
                "AUDIO",
                "CPU GOVERNOR",
                "USB LOG SYNC",
                "BLUETOOTH",
                "BACK TO MENU"
            };
            const char *vf_lbl = (g_cfg.video_smooth == 0) ? "OFF"
                               : (g_cfg.video_smooth == 1) ? "SHARP"
                               : (g_cfg.video_smooth == 2) ? "SMOOTH"
                               :                             "CRT";
            const char *vals[8] = {
                g_cfg.aspect_full   ? "FULL"        : "AUTO",
                vf_lbl,
                g_cfg.audio_filter  ? "LOW PASS"    : "OFF",
                g_cfg.audio_enabled ? "ON"          : "OFF",
                g_cfg.cpu_perf      ? "PERFORMANCE" : "ONDEMAND",
                g_cfg.usb_log       ? "ON"          : "OFF",
                "PAIR",
                ""
            };
            for (int i = 0; i < NUM_SETTINGS; i++) {
                int y = 44 + i * 34;
                bool sel = (i == sel_set);
                draw_rrect(24, y - 2, 592, 26, sel ? COL_SEL : COL_PANEL);
                if (sel) draw_border(24, y - 2, 592, 26, COL_ACCENT);
                draw_text(40, y + 6, names[i], sel ? COL_TEXT : COL_MUTED, 1);
                if (vals[i][0]) {
                    char vbuf[32];
                    if (i == 6) snprintf(vbuf, sizeof(vbuf), "%s >", vals[i]);
                    else        snprintf(vbuf, sizeof(vbuf), "< %s >", vals[i]);
                    int vw = text_width(vbuf, 1);
                    draw_text(596 - vw, y + 6, vbuf, sel ? COL_ACCENT : COL_CYAN, 1);
                }
            }
        } else { /* MODE_BLUETOOTH */
            draw_text(24, 44, g_bt_status, g_bt_scanning ? COL_ACCENT : COL_CYAN, 1);
            if (g_bt_count == 0) {
                draw_rrect(130, 128, 380, 90, COL_PANEL);
                draw_border(130, 128, 380, 90, COL_BORDER);
                draw_text_center(320, 152, g_bt_scanning ? "SCANNING..." : "NO DEVICES FOUND", COL_TEXT, 2);
                draw_text_center(320, 184, "PUT CONTROLLER IN PAIRING MODE AND PRESS X", COL_MUTED, 1);
            } else {
                int visible = 9;
                int start = (sel_bt > visible - 3) ? sel_bt - (visible - 3) : 0;
                for (int i = 0; i < visible && start + i < g_bt_count; i++) {
                    int idx = start + i;
                    int y = 66 + i * 28;
                    bool sel = (idx == sel_bt);
                    draw_rrect(24, y - 2, 592, 24, sel ? COL_SEL : COL_PANEL);
                    if (sel) draw_border(24, y - 2, 592, 24, COL_ACCENT);
                    char lbl[72];
                    snprintf(lbl, sizeof(lbl), "%.38s  %s", g_bt_devs[idx].name, g_bt_devs[idx].mac);
                    draw_text(38, y + 6, lbl, sel ? COL_TEXT : COL_MUTED, 1);
                    int badge_x = 608;
                    if (g_bt_devs[idx].connected) {
                        badge_x -= text_width("CONN", 1) + 12;
                        draw_pill(badge_x, y + 3, "CONN", COL_BG, COL_GREEN);
                    } else if (g_bt_devs[idx].paired) {
                        badge_x -= text_width("PAIRED", 1) + 12;
                        draw_pill(badge_x, y + 3, "PAIRED", COL_BG, COL_CYAN);
                    }
                }
            }
        }

        /* Minimal GarlicOS bottom bar with hint pills */
        draw_rect(0, 326, 640, 1, COL_BORDER);
        draw_rect(0, 327, 640, 33, COL_BAR);
        int bx = 18;
        if (mode == MODE_SYSTEMS) {
            bx += draw_pill(bx, 337, "L/R", COL_BG, COL_ACCENT) + 4;
            draw_text(bx, 340, "SELECT", COL_MUTED, 1); bx += 54;
            bx += draw_pill(bx, 337, "A", COL_BG, COL_TEXT) + 4;
            draw_text(bx, 340, "OPEN", COL_MUTED, 1); bx += 42;
            bx += draw_pill(bx, 337, "SEL", COL_BG, COL_MUTED) + 4;
            draw_text(bx, 340, "SETTINGS", COL_MUTED, 1);
        } else if (mode == MODE_ROMS) {
            bx += draw_pill(bx, 337, "A", COL_BG, COL_ACCENT) + 4;
            draw_text(bx, 340, "PLAY", COL_MUTED, 1); bx += 42;
            bx += draw_pill(bx, 337, "B", COL_BG, COL_TEXT) + 4;
            draw_text(bx, 340, "BACK", COL_MUTED, 1); bx += 42;
            bx += draw_pill(bx, 337, "L/R", COL_BG, COL_MUTED) + 4;
            draw_text(bx, 340, "PAGE", COL_MUTED, 1);
        } else if (mode == MODE_BLUETOOTH) {
            bx += draw_pill(bx, 337, "A", COL_BG, COL_ACCENT) + 4;
            draw_text(bx, 340, "PAIR/CONN", COL_MUTED, 1); bx += 72;
            bx += draw_pill(bx, 337, "X", COL_BG, COL_GREEN) + 4;
            draw_text(bx, 340, "SCAN", COL_MUTED, 1); bx += 42;
            bx += draw_pill(bx, 337, "Y", COL_BG, COL_TEXT) + 4;
            draw_text(bx, 340, "REMOVE", COL_MUTED, 1); bx += 54;
            bx += draw_pill(bx, 337, "B", COL_BG, COL_MUTED) + 4;
            draw_text(bx, 340, "BACK", COL_MUTED, 1);
        } else {
            bx += draw_pill(bx, 337, "L/R", COL_BG, COL_ACCENT) + 4;
            draw_text(bx, 340, "CHANGE", COL_MUTED, 1); bx += 54;
            bx += draw_pill(bx, 337, "B", COL_BG, COL_TEXT) + 4;
            draw_text(bx, 340, "SAVE+BACK", COL_MUTED, 1);
        }
        draw_text(540, 340, "HOME: POWER", COL_MUTED, 1);

        present_rgba(g_ui_fb, 640, 360);
        SDL_Delay(16);
    }
    return 0;
}
