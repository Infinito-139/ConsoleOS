/*
 * N32 SoftRDP — Lightweight HLE Software + NEON RDP Rasterizer for ConsoleOS
 *
 * Replaces angrylion's cycle-accurate pipeline while reusing parallel-n64's
 * ARM32 R4300 dynarec and RSP HLE display-list emitters (rdp_emit_*.c).
 *
 * Design goals (PS1 / "Nintendo 32" style on Raspberry Pi 3B Cortex-A53):
 *   - Working buffers fit comfortably in L2 cache (512 KB)
 *   - Direct 16-bit RGBA5551 RDRAM framebuffer writes (no AA / coverage / dither)
 *   - Fast 16-bit linear Z-buffer (cached in internal 320x240 buffer when active)
 *   - Nearest-neighbor texture sampling (single fetch per pixel)
 *   - Span-level perspective correction (1 float divide per span chunk, affine inside)
 *   - NEON accelerated RGBA5551 -> XRGB8888 presentation in n64video_update_screen()
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <sys/time.h>

static inline uint32_t n32_now_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint32_t)(tv.tv_sec * 1000000u + tv.tv_usec);
}

static uint32_t s_prof_rdp_us = 0;
static uint32_t s_prof_vi_us  = 0;
static uint32_t s_prof_rdp_acc = 0;

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define N32_HAS_NEON 1
#else
#define N32_HAS_NEON 0
#endif

#include "../../parallel-n64/mupen64plus-video-angrylion/n64video.h"
#include "../../parallel-n64/mupen64plus-video-angrylion/n64video_state.h"
#include "../../parallel-n64/mupen64plus-video-angrylion/vdac.h"

#define DP_INTERRUPT        0x20u
#define DP_STATUS_XBUS_DMA  0x01u

/* N64 RDP command IDs */
#define CMD_FILL_TRI            0x08
#define CMD_FILL_Z_TRI          0x09
#define CMD_TEX_TRI             0x0a
#define CMD_TEX_Z_TRI           0x0b
#define CMD_SHADE_TRI           0x0c
#define CMD_SHADE_Z_TRI         0x0d
#define CMD_SHADE_TEX_TRI       0x0e
#define CMD_SHADE_TEX_Z_TRI     0x0f
#define CMD_TEX_RECT            0x24
#define CMD_TEX_RECT_FLIP       0x25
#define CMD_SYNC_LOAD           0x26
#define CMD_SYNC_PIPE           0x27
#define CMD_SYNC_TILE           0x28
#define CMD_SYNC_FULL           0x29
#define CMD_SET_KEY_GB          0x2a
#define CMD_SET_KEY_R           0x2b
#define CMD_SET_CONVERT         0x2c
#define CMD_SET_SCISSOR         0x2d
#define CMD_SET_PRIM_DEPTH      0x2e
#define CMD_SET_OTHER_MODES     0x2f
#define CMD_LOAD_TLUT           0x30
#define CMD_SET_TILE_SIZE       0x32
#define CMD_LOAD_BLOCK          0x33
#define CMD_LOAD_TILE           0x34
#define CMD_SET_TILE            0x35
#define CMD_FILL_RECT           0x36
#define CMD_SET_FILL_COLOR      0x37
#define CMD_SET_FOG_COLOR       0x38
#define CMD_SET_BLEND_COLOR     0x39
#define CMD_SET_PRIM_COLOR      0x3a
#define CMD_SET_ENV_COLOR       0x3b
#define CMD_SET_COMBINE         0x3c
#define CMD_SET_TEX_IMAGE       0x3d
#define CMD_SET_MASK_IMAGE      0x3e
#define CMD_SET_COLOR_IMAGE     0x3f

/* RDP cycle types */
#define CYCLE_TYPE_1            0
#define CYCLE_TYPE_2            1
#define CYCLE_TYPE_COPY         2
#define CYCLE_TYPE_FILL         3

/* Texture formats */
#define FMT_RGBA                0
#define FMT_YUV                 1
#define FMT_CI                  2
#define FMT_IA                  3
#define FMT_I                   4

/* Little-endian RDRAM byte-swapping matching parallel-n64 */
#define RDRAM_MASK              0x007fffffu
#define RDRAM_READ16(rdram, a)  (*(const uint16_t *)((rdram) + (((a) & RDRAM_MASK) ^ 2u)))
#define RDRAM_WRITE16(rdram, a, v) (*(uint16_t *)((rdram) + (((a) & RDRAM_MASK) ^ 2u)) = (uint16_t)(v))
#define RDRAM_READ32(rdram, a)  (*(const uint32_t *)((rdram) + ((a) & RDRAM_MASK & ~3u)))
#define RDRAM_WRITE32(rdram, a, v) (*(uint32_t *)((rdram) + ((a) & RDRAM_MASK & ~3u)) = (uint32_t)(v))
#define RDRAM_READ8(rdram, a)   ((rdram)[((a) & RDRAM_MASK) ^ 3u])

#define SIGN_EXT(x, bits) (((int32_t)((x) << (32 - (bits)))) >> (32 - (bits)))
#define CLAMP(x, lo, hi)  ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
#define CLAMP_U8(x)       ((uint32_t)((x) < 0 ? 0 : ((x) > 255 ? 255 : (x))))

/* Fast linear 16-bit Z buffer (fits in L2 cache for 320x240!) */
#define N32_MAX_W 640
#define N32_MAX_H 480

static struct n64video_config s_cfg;
static const uint32_t *s_hle_buf = NULL;
static uint32_t s_hle_base_idx = 0;
static uint32_t s_hle_len_words = 0;

/* Command assembly buffer */
static uint32_t s_cmd_buf[64];
static uint32_t s_cmd_pos = 0;
static uint32_t s_cmd_len = 0;
static uint32_t s_cmd_id = 0;

/* Output presentation buffer (BGRA8888 / struct rgba) — exported as prescale for libretro.c */
#define N32_PRESCALE_W 640
#define N32_PRESCALE_H 625
struct rgba prescale[N32_PRESCALE_W * N32_PRESCALE_H];
#define s_out_fb prescale

/* Local 4 KB TMEM (stored in big-endian N64 byte order for easy shifts/masks) */
static uint8_t s_tmem[4096];

/* Fast 16-bit color struct */
typedef struct {
    uint8_t r, g, b, a;
} n32_col;

typedef struct {
    int format;
    int size;       /* 0=4b, 1=8b, 2=16b, 3=32b */
    int line;       /* in 64-bit words */
    int tmem;       /* in 64-bit words (byte offset = tmem << 3) */
    int palette;    /* 0..15 (CI4) */
    int ct, mt, mask_t, shift_t;
    int cs, ms, mask_s, shift_s;
    int sl, tl, sh, th; /* 10.2 fixed */
} n32_tile;

/* RDP state */
static struct {
    /* Color / Z / Texture images */
    uint32_t fb_addr;
    int fb_format;
    int fb_size;    /* 2=16b, 3=32b */
    int fb_width;

    uint32_t zb_addr;

    uint32_t tex_addr;
    int tex_format;
    int tex_size;
    int tex_width;

    /* Scissor (integer pixels) */
    int sc_xh, sc_yh, sc_xl, sc_yl;

    /* Colors */
    uint32_t fill_color;
    n32_col prim_color;
    uint32_t prim_lod_frac;
    n32_col env_color;
    n32_col fog_color;
    n32_col blend_color;
    uint16_t prim_z;
    uint16_t prim_dz;

    /* Other modes */
    int cycle_type;
    int persp_tex_en;
    int en_tlut;
    int tlut_type;  /* 0=RGBA16, 1=IA16 */
    int force_blend;
    int alpha_cvg_select;
    int z_mode;
    int z_update_en;
    int z_compare_en;
    int z_source_sel;
    int alpha_compare_en;
    int blend_m1a_0, blend_m1b_0, blend_m2a_0, blend_m2b_0;

    /* Combine mux (cycle 0 + cycle 1) */
    uint32_t comb_hi, comb_lo;
    int c_sub_a[2], c_sub_b[2], c_mul[2], c_add[2];
    int a_sub_a[2], a_sub_b[2], a_mul[2], a_add[2];

    /* Tiles */
    n32_tile tile[8];
    uint32_t tlut_base;

    /* Last drawn fb info for VI fallback */
    uint32_t last_fb_addr;
    int last_fb_width;
} s_rdp;

/* 64-entry RDP command word length table (in 32-bit words) */
static const uint8_t s_cmd_words[64] = {
    2,2,2,2,2,2,2,2,  8,12,24,28,24,28,40,44,
    2,2,2,2,2,2,2,2,  2,2,2,2,2,2,2,2,
    2,2,2,2,4,4,2,2,  2,2,2,2,2,2,2,2,
    2,2,2,2,2,2,2,2,  2,2,2,2,2,2,2,2,
};

/* ---------- Texture / Color helpers ---------- */

static inline uint16_t rgba_to_5551(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    return (uint16_t)(((r & 0xf8u) << 8) | ((g & 0xf8u) << 3) | ((b & 0xf8u) >> 2) | (a ? 1u : 0u));
}

static inline n32_col col_from_rgba16(uint16_t c)
{
    n32_col o;
    /* Fast shift expansion (zero divide!) */
    o.r = (uint8_t)((c >> 8) & 0xf8u);
    o.g = (uint8_t)((c >> 3) & 0xf8u);
    o.b = (uint8_t)((c << 2) & 0xf8u);
    o.a = (c & 1) ? 255 : 0;
    return o;
}

static inline n32_col col_from_ia16(uint16_t c)
{
    uint8_t i = (uint8_t)(c >> 8);
    uint8_t a = (uint8_t)(c & 0xff);
    n32_col o = { i, i, i, a };
    return o;
}

static inline n32_col col_from_u32_be(uint32_t c)
{
    n32_col o;
    o.r = (uint8_t)((c >> 24) & 0xff);
    o.g = (uint8_t)((c >> 16) & 0xff);
    o.b = (uint8_t)((c >>  8) & 0xff);
    o.a = (uint8_t)( c        & 0xff);
    return o;
}

static inline n32_col lookup_tlut(int idx)
{
    uint32_t base = s_rdp.tlut_base ? s_rdp.tlut_base : 0x800u;
    uint32_t off = (base + ((uint32_t)(idx & 0xff) << 3)) & 0xffeu;
    uint16_t val = ((uint16_t)s_tmem[off] << 8) | s_tmem[off + 1];
    return s_rdp.tlut_type ? col_from_ia16(val) : col_from_rgba16(val);
}

static inline int apply_tile_shift(int coord, int shift)
{
    if (shift == 0) return coord;
    if (shift <= 10) return coord >> shift;
    return coord << (16 - shift);
}

extern void consoleos_parallel_run(void (*task)(unsigned worker_id));

static inline int clamp_mask_coord(int val, int low, int high, int mask, int mirror, int clamp_en)
{
    int rel = val - (low >> 2);
    if (mask > 0 && !clamp_en)
    {
        int mask_bits = (1 << mask) - 1;
        /* Prevent subpixel rounding at edges from wrapping row 0 <-> last row */
        if (rel == -1 && (high - low) > 0)
            return 0;
        if (mirror && (rel & (1 << mask)))
            rel = ~rel;
        return rel & mask_bits;
    }
    int span = (high - low) >> 2;
    if (span <= 0) return rel < 0 ? 0 : rel;
    if (rel < 0) return 0;
    if (rel > span) return span;
    return rel;
}

static inline n32_col sample_tile(const n32_tile *tile, int s_int, int t_int)
{
    int s_sh = apply_tile_shift(s_int, tile->shift_s);
    int t_sh = apply_tile_shift(t_int, tile->shift_t);
    int clamp_s = tile->cs || (tile->mask_s == 0);
    int clamp_t = tile->ct || (tile->mask_t == 0);
    int s = clamp_mask_coord(s_sh, tile->sl, tile->sh, tile->mask_s, tile->ms, clamp_s);
    int t = clamp_mask_coord(t_sh, tile->tl, tile->th, tile->mask_t, tile->mt, clamp_t);

    /* Linear TMEM addressing (matches cmd_load_block / cmd_load_tile) */
    uint32_t row_bytes = (uint32_t)(tile->line << 3);
    uint32_t base = (uint32_t)(tile->tmem << 3) + (uint32_t)t * row_bytes;
    n32_col c = { 255, 255, 255, 255 };

    if (s_rdp.en_tlut && tile->size <= 1)
    {
        if (tile->size == 0) /* CI4 */
        {
            uint32_t baddr = base + (uint32_t)(s >> 1);
            uint8_t byte = s_tmem[baddr & 0xfff];
            int idx = (s & 1) ? (byte & 0x0f) : (byte >> 4);
            return lookup_tlut((tile->palette << 4) | idx);
        }
        else /* CI8 */
        {
            uint32_t baddr = base + (uint32_t)s;
            return lookup_tlut(s_tmem[baddr & 0xfff]);
        }
    }

    switch (tile->size)
    {
    case 0: /* 4-bit (I4 / IA4 / CI4) */
    {
        uint32_t baddr = base + (uint32_t)(s >> 1);
        uint8_t byte = s_tmem[baddr & 0xfff];
        uint8_t nib = (s & 1) ? (byte & 0x0f) : (byte >> 4);
        if (tile->format == FMT_IA)
        {
            uint8_t i = (uint8_t)((nib >> 1) * 255 / 7);
            uint8_t a = (nib & 1) ? 255 : 0;
            c.r = c.g = c.b = i; c.a = a;
        }
        else /* I4 */
        {
            uint8_t i = (uint8_t)(nib | (nib << 4));
            c.r = c.g = c.b = c.a = i;
        }
        break;
    }
    case 1: /* 8-bit (I8 / IA8 / CI8) */
    {
        uint32_t baddr = base + (uint32_t)s;
        uint8_t byte = s_tmem[baddr & 0xfff];
        if (tile->format == FMT_IA)
        {
            uint8_t i = (uint8_t)((byte & 0xf0) | (byte >> 4));
            uint8_t a = (uint8_t)(((byte & 0x0f) << 4) | (byte & 0x0f));
            c.r = c.g = c.b = i; c.a = a;
        }
        else /* I8 */
        {
            c.r = c.g = c.b = c.a = byte;
        }
        break;
    }
    case 2: /* 16-bit (RGBA16 / IA16) */
    {
        uint32_t baddr = (base + ((uint32_t)s << 1)) & 0xffeu;
        uint16_t val = ((uint16_t)s_tmem[baddr] << 8) | s_tmem[baddr + 1];
        if (tile->format == FMT_IA)
            return col_from_ia16(val);
        return col_from_rgba16(val);
    }
    case 3: /* 32-bit RGBA32 (low half in base, high half in +0x800) */
    {
        uint32_t baddr = base + ((uint32_t)s << 1);
        uint32_t lo = baddr & 0x7feu;
        c.r = s_tmem[lo];
        c.g = s_tmem[lo + 1];
        c.b = s_tmem[lo + 0x800];
        c.a = s_tmem[lo + 0x801];
        break;
    }
    }
    return c;
}

/* ---------- Fast Combiner (1-cycle & 2-cycle) ---------- */

static inline uint32_t comb_src_c(int sel, n32_col comb, n32_col tex, n32_col shade, int ch)
{
    switch (sel)
    {
    case 0: return ch == 0 ? comb.r : (ch == 1 ? comb.g : comb.b);
    case 1: return ch == 0 ? tex.r : (ch == 1 ? tex.g : tex.b);
    case 2: return ch == 0 ? tex.r : (ch == 1 ? tex.g : tex.b);
    case 3: return ch == 0 ? s_rdp.prim_color.r : (ch == 1 ? s_rdp.prim_color.g : s_rdp.prim_color.b);
    case 4: return ch == 0 ? shade.r : (ch == 1 ? shade.g : shade.b);
    case 5: return ch == 0 ? s_rdp.env_color.r : (ch == 1 ? s_rdp.env_color.g : s_rdp.env_color.b);
    case 6: return 255; /* 1.0 */
    case 7: return comb.a;
    case 8: return tex.a;
    case 9: return tex.a;
    case 10: return s_rdp.prim_color.a;
    case 11: return shade.a;
    case 12: return s_rdp.env_color.a;
    case 14: return s_rdp.prim_lod_frac;
    default: return 0;
    }
}

static inline uint32_t comb_src_a(int sel, n32_col comb, n32_col tex, n32_col shade)
{
    switch (sel)
    {
    case 0: return comb.a;
    case 1: return tex.a;
    case 2: return tex.a;
    case 3: return s_rdp.prim_color.a;
    case 4: return shade.a;
    case 5: return s_rdp.env_color.a;
    case 6: return 255;
    default: return 0;
    }
}

static inline n32_col eval_comb_cycle(int cyc, n32_col comb, n32_col tex, n32_col shade)
{
    n32_col out;
    int sa = s_rdp.c_sub_a[cyc], sb = s_rdp.c_sub_b[cyc], cm = s_rdp.c_mul[cyc], ca = s_rdp.c_add[cyc];

    if (sa >= 8 && sb >= 8 && cm >= 16)
    {
        if (ca == 1 || ca == 2) out = tex;
        else if (ca == 4) out = shade;
        else if (ca == 3) out = s_rdp.prim_color;
        else if (ca == 5) out = s_rdp.env_color;
        else if (ca == 0) out = comb;
        else { out.r = out.g = out.b = (ca == 6) ? 255 : 0; out.a = 255; }
    }
    else if (sb >= 8 && ca == 7 && sa == 1 && cm == 4)
    {
        out.r = (uint8_t)((tex.r * shade.r) >> 8);
        out.g = (uint8_t)((tex.g * shade.g) >> 8);
        out.b = (uint8_t)((tex.b * shade.b) >> 8);
        out.a = 255;
    }
    else if (sb >= 8 && ca == 7 && sa == 1 && cm == 3)
    {
        out.r = (uint8_t)((tex.r * s_rdp.prim_color.r) >> 8);
        out.g = (uint8_t)((tex.g * s_rdp.prim_color.g) >> 8);
        out.b = (uint8_t)((tex.b * s_rdp.prim_color.b) >> 8);
        out.a = 255;
    }
    else
    {
        int ar = (int)comb_src_c(sa, comb, tex, shade, 0) - (int)comb_src_c(sb, comb, tex, shade, 0);
        int ag = (int)comb_src_c(sa, comb, tex, shade, 1) - (int)comb_src_c(sb, comb, tex, shade, 1);
        int ab = (int)comb_src_c(sa, comb, tex, shade, 2) - (int)comb_src_c(sb, comb, tex, shade, 2);
        int mr = (int)comb_src_c(cm, comb, tex, shade, 0);
        int mg = (int)comb_src_c(cm, comb, tex, shade, 1);
        int mb = (int)comb_src_c(cm, comb, tex, shade, 2);
        int r = ((ar * mr) >> 8) + (int)comb_src_c(ca, comb, tex, shade, 0);
        int g = ((ag * mg) >> 8) + (int)comb_src_c(ca, comb, tex, shade, 1);
        int b = ((ab * mb) >> 8) + (int)comb_src_c(ca, comb, tex, shade, 2);
        out.r = (uint8_t)CLAMP_U8(r);
        out.g = (uint8_t)CLAMP_U8(g);
        out.b = (uint8_t)CLAMP_U8(b);
    }

    int aa = s_rdp.a_sub_a[cyc], ab_a = s_rdp.a_sub_b[cyc], am = s_rdp.a_mul[cyc], ad = s_rdp.a_add[cyc];
    if (aa == 7 && ab_a == 7 && am == 7)
        out.a = (uint8_t)comb_src_a(ad, comb, tex, shade);
    else if (ab_a == 7 && ad == 7 && aa == 1 && am == 4)
        out.a = (uint8_t)((tex.a * shade.a) >> 8);
    else
    {
        int da = (int)comb_src_a(aa, comb, tex, shade) - (int)comb_src_a(ab_a, comb, tex, shade);
        int ma = (int)comb_src_a(am, comb, tex, shade);
        int a = ((da * ma) >> 8) + (int)comb_src_a(ad, comb, tex, shade);
        out.a = (uint8_t)CLAMP_U8(a);
    }
    return out;
}

static inline n32_col eval_combiner(n32_col tex, n32_col shade)
{
    n32_col zero = { 0, 0, 0, 0 };
    if (s_rdp.cycle_type == CYCLE_TYPE_2)
    {
        n32_col c0 = eval_comb_cycle(0, zero, tex, shade);
        return eval_comb_cycle(1, c0, tex, shade);
    }
    /* N64 hardware uses cycle 1 mux in 1-cycle mode! */
    return eval_comb_cycle(1, zero, tex, shade);
}

static inline void write_fb_pixel(uint8_t *rdram, int x, int y, n32_col c)
{
    if (s_rdp.fb_size == 2) /* RGBA5551 */
    {
        uint32_t addr = s_rdp.fb_addr + (uint32_t)((y * s_rdp.fb_width + x) << 1);
        if (s_rdp.force_blend && c.a < 248)
        {
            if (c.a < 8) return;
            uint16_t dst = RDRAM_READ16(rdram, addr);
            uint32_t dr = ((dst >> 11) & 0x1f) << 3;
            uint32_t dg = ((dst >> 6)  & 0x1f) << 3;
            uint32_t db = ((dst >> 1)  & 0x1f) << 3;
            uint32_t a = c.a;
            uint32_t ia = 255u - a;
            uint32_t r = (c.r * a + dr * ia) >> 8;
            uint32_t g = (c.g * a + dg * ia) >> 8;
            uint32_t b = (c.b * a + db * ia) >> 8;
            RDRAM_WRITE16(rdram, addr, rgba_to_5551(r, g, b, 255));
        }
        else
        {
            RDRAM_WRITE16(rdram, addr, rgba_to_5551(c.r, c.g, c.b, 255));
        }
    }
    else if (s_rdp.fb_size == 3) /* RGBA8888 */
    {
        uint32_t addr = s_rdp.fb_addr + (uint32_t)((y * s_rdp.fb_width + x) << 2);
        uint32_t v = ((uint32_t)c.r << 24) | ((uint32_t)c.g << 16) | ((uint32_t)c.b << 8) | 0xffu;
        RDRAM_WRITE32(rdram, addr, v);
    }
}

/* ---------- Command Handlers ---------- */

static void cmd_load_block(const uint32_t *w)
{
    uint8_t *rdram = s_cfg.gfx.rdram;
    if (!rdram) return;

    int sl = (w[0] >> 12) & 0xfff;
    int tl =  w[0]        & 0xfff;
    int tilenum = (w[1] >> 24) & 7;
    int sh = (w[1] >> 12) & 0xfff;
    int dxt = w[1] & 0xfff;

    n32_tile *tile = &s_rdp.tile[tilenum];
    uint32_t byte_src = s_rdp.tex_addr + (((uint32_t)tl * (uint32_t)s_rdp.tex_width + (uint32_t)sl) << s_rdp.tex_size >> 1);
    int num_texels = sh - sl + 1;
    int bytes = (num_texels << s_rdp.tex_size) >> 1;
    if (bytes > 4096) bytes = 4096;
    if (bytes < 0) bytes = 0;

    uint32_t tmem_off = (uint32_t)(tile->tmem << 3) & 0xfffu;
    int i = 0;
    (void)dxt;
    if ((byte_src & 3u) == 0u && tmem_off + (uint32_t)bytes <= 4096u)
    {
        /* Fast 32-bit big-endian -> little-endian copy (4x faster!) */
        for (; i + 4 <= bytes; i += 4)
        {
            uint32_t w32 = __builtin_bswap32(RDRAM_READ32(rdram, byte_src + (uint32_t)i));
            memcpy(s_tmem + tmem_off + (uint32_t)i, &w32, 4);
        }
    }
    for (; i < bytes; i++)
    {
        s_tmem[(tmem_off + (uint32_t)i) & 0xfffu] = RDRAM_READ8(rdram, byte_src + (uint32_t)i);
    }
}

static void cmd_load_tile(const uint32_t *w)
{
    uint8_t *rdram = s_cfg.gfx.rdram;
    if (!rdram) return;

    int sl = (w[0] >> 14) & 0x3ff;
    int tl = (w[0] >> 2)  & 0x3ff;
    int tilenum = (w[1] >> 24) & 7;
    int sh = (w[1] >> 14) & 0x3ff;
    int th = (w[1] >> 2)  & 0x3ff;

    n32_tile *tile = &s_rdp.tile[tilenum];
    int width = sh - sl + 1;
    int height = th - tl + 1;
    if (width <= 0 || height <= 0) return;

    uint32_t src_pitch = (uint32_t)(s_rdp.tex_width << s_rdp.tex_size) >> 1;
    uint32_t dst_pitch = (uint32_t)(tile->line << 3);
    uint32_t copy_bytes = (uint32_t)(width << s_rdp.tex_size) >> 1;
    if (copy_bytes > dst_pitch && dst_pitch > 0) copy_bytes = dst_pitch;

    int y;
    for (y = 0; y < height; y++)
    {
        uint32_t src_row = s_rdp.tex_addr + (uint32_t)(tl + y) * src_pitch + ((uint32_t)(sl << s_rdp.tex_size) >> 1);
        uint32_t dst_row = (uint32_t)(tile->tmem << 3) + (uint32_t)y * dst_pitch;
        uint32_t x;
        for (x = 0; x < copy_bytes; x++)
        {
            s_tmem[(dst_row + x) & 0xfffu] = RDRAM_READ8(rdram, src_row + x);
        }
    }
}

static void cmd_load_tlut(const uint32_t *w)
{
    uint8_t *rdram = s_cfg.gfx.rdram;
    if (!rdram) return;

    int sl = (w[0] >> 14) & 0x3ff;
    int tl = (w[0] >> 2)  & 0x3ff;
    int tilenum = (w[1] >> 24) & 7;
    int sh = (w[1] >> 14) & 0x3ff;
    int count = sh - sl + 1;
    if (count <= 0) return;

    n32_tile *tile = &s_rdp.tile[tilenum];
    uint32_t src = s_rdp.tex_addr + (((uint32_t)tl * (uint32_t)s_rdp.tex_width + (uint32_t)sl) << 1);
    uint32_t dst = (uint32_t)(tile->tmem << 3);
    s_rdp.tlut_base = dst;
    int i;
    for (i = 0; i < count; i++)
    {
        uint16_t val = RDRAM_READ16(rdram, src + ((uint32_t)i << 1));
        uint32_t off = (dst + ((uint32_t)i << 3)) & 0xffeu;
        s_tmem[off]     = (uint8_t)(val >> 8);
        s_tmem[off + 1] = (uint8_t)(val & 0xff);
    }
}

static void cmd_fill_rect(const uint32_t *w)
{
    uint8_t *rdram = s_cfg.gfx.rdram;
    if (!rdram) return;

    int xh = (w[0] >> 12) & 0xfff;
    int yh =  w[0]        & 0xfff;
    int xl = (w[1] >> 12) & 0xfff;
    int yl =  w[1]        & 0xfff;

    int x0 = xl >> 2;
    int y0 = yl >> 2;
    int x1 = xh >> 2;
    int y1 = yh >> 2;
    if (s_rdp.cycle_type == CYCLE_TYPE_1 || s_rdp.cycle_type == CYCLE_TYPE_2)
    {
        x1 = (xh + 3) >> 2;
        y1 = (yh + 3) >> 2;
    }

    if (x0 < s_rdp.sc_xh) x0 = s_rdp.sc_xh;
    if (y0 < s_rdp.sc_yh) y0 = s_rdp.sc_yh;
    if (x1 > s_rdp.sc_xl) x1 = s_rdp.sc_xl;
    if (y1 > s_rdp.sc_yl) y1 = s_rdp.sc_yl;
    if (x1 < x0 || y1 < y0) return;

    if (s_rdp.cycle_type == CYCLE_TYPE_FILL)
    {
        if (s_rdp.fb_size == 2)
        {
            uint16_t c0 = (uint16_t)(s_rdp.fill_color >> 16);
            uint16_t c1 = (uint16_t)(s_rdp.fill_color & 0xffff);
            if (c0 == c1)
            {
                uint32_t c32 = s_rdp.fill_color;
                int y;
                for (y = y0; y <= y1; y++)
                {
                    uint32_t row = s_rdp.fb_addr + (uint32_t)(y * s_rdp.fb_width << 1);
                    int x = x0;
                    if ((x & 1) && x <= x1) { RDRAM_WRITE16(rdram, row + ((uint32_t)x << 1), c0); x++; }
                    for (; x + 1 <= x1; x += 2)
                        RDRAM_WRITE32(rdram, row + ((uint32_t)x << 1), c32);
                    if (x <= x1)
                        RDRAM_WRITE16(rdram, row + ((uint32_t)x << 1), c0);
                }
            }
            else
            {
                int y;
                for (y = y0; y <= y1; y++)
                {
                    uint32_t row = s_rdp.fb_addr + (uint32_t)(y * s_rdp.fb_width << 1);
                    int x;
                    for (x = x0; x <= x1; x++)
                        RDRAM_WRITE16(rdram, row + ((uint32_t)x << 1), (x & 1) ? c1 : c0);
                }
            }
        }
        else if (s_rdp.fb_size == 3)
        {
            int y;
            for (y = y0; y <= y1; y++)
            {
                uint32_t row = s_rdp.fb_addr + (uint32_t)(y * s_rdp.fb_width << 2);
                int x;
                for (x = x0; x <= x1; x++)
                    RDRAM_WRITE32(rdram, row + ((uint32_t)x << 2), s_rdp.fill_color);
            }
        }
    }
    else
    {
        n32_col c = s_rdp.prim_color;
        if (s_rdp.c_add[1] == 5) c = s_rdp.env_color;
        int y;
        for (y = y0; y <= y1; y++)
        {
            int x;
            for (x = x0; x <= x1; x++)
                write_fb_pixel(rdram, x, y, c);
        }
    }
}

static void cmd_tex_rect(const uint32_t *w, int flip)
{
    uint8_t *rdram = s_cfg.gfx.rdram;
    if (!rdram) return;

    int xh = (w[0] >> 12) & 0xfff;
    int yh =  w[0]        & 0xfff;
    int tilenum = (w[1] >> 24) & 7;
    int xl = (w[1] >> 12) & 0xfff;
    int yl =  w[1]        & 0xfff;

    int32_t s = SIGN_EXT((int32_t)(w[2] >> 16), 16) << 5;   /* 10.5 -> 10.10 */
    int32_t t = SIGN_EXT((int32_t)(w[2] & 0xffff), 16) << 5;
    int32_t dsdx = SIGN_EXT((int32_t)(w[3] >> 16), 16);     /* 5.10 */
    int32_t dtdy = SIGN_EXT((int32_t)(w[3] & 0xffff), 16);

    int x0 = xl >> 2;
    int y0 = yl >> 2;
    int x1 = xh >> 2;
    int y1 = yh >> 2;
    if (s_rdp.cycle_type == CYCLE_TYPE_COPY)
    {
        x1 = (xh >> 2);
        y1 = (yh >> 2);
        dsdx >>= 2;
    }

    if (x0 < s_rdp.sc_xh) { int skip = s_rdp.sc_xh - x0; s += skip * dsdx; x0 = s_rdp.sc_xh; }
    if (y0 < s_rdp.sc_yh) { int skip = s_rdp.sc_yh - y0; t += skip * dtdy; y0 = s_rdp.sc_yh; }
    if (x1 > s_rdp.sc_xl) x1 = s_rdp.sc_xl;
    if (y1 > s_rdp.sc_yl) y1 = s_rdp.sc_yl;
    if (x1 < x0 || y1 < y0) return;

    const n32_tile *tile = &s_rdp.tile[tilenum];
    n32_col white = { 255, 255, 255, 255 };

    int y;
    int32_t cur_t = t;
    for (y = y0; y <= y1; y++, cur_t += dtdy)
    {
        int x;
        int32_t cur_s = s;
        for (x = x0; x <= x1; x++, cur_s += dsdx)
        {
            n32_col tex = flip ? sample_tile(tile, cur_t >> 10, cur_s >> 10)
                               : sample_tile(tile, cur_s >> 10, cur_t >> 10);
            n32_col col = (s_rdp.cycle_type == CYCLE_TYPE_COPY) ? tex : eval_combiner(tex, white);
            if (col.a < 16 && (s_rdp.alpha_compare_en || s_rdp.alpha_cvg_select || s_rdp.force_blend || s_rdp.cycle_type == CYCLE_TYPE_COPY))
                continue;
            write_fb_pixel(rdram, x, y, col);
        }
    }
}

/* ---------- Batched Multicore Triangle Rasterizer (1 sync per batch!) ---------- */

#define N32_TRI_QUEUE_MAX 64

typedef struct {
    int16_t ystart, ymid, yend;
    int16_t yh4, ym4, yl4;
    int16_t sc_xh, sc_yh, sc_xl, sc_yl;
    int16_t fb_w;
    uint8_t lft, has_tex, persp_tex_en, cycle_type;
    uint8_t z_compare_en, z_update_en, z_source_sel, alpha_compare_en;
    uint8_t alpha_cvg_select, force_blend, en_tlut, tlut_type;
    uint8_t fb_size;
    uint16_t prim_z;
    uint32_t fb_addr, zb_addr, fill_color, tlut_base;
    n32_col prim_color, env_color;
    uint8_t prim_lod_frac;
    int8_t c_sub_a[2], c_sub_b[2], c_mul[2], c_add[2];
    int8_t a_sub_a[2], a_sub_b[2], a_mul[2], a_add[2];
    n32_tile tile;
    int32_t xl, dxldy, xh, dxhdy, xm, dxmdy;
    int32_t r, g, b, a, drdx, dgdx, dbdx, dadx, drde, dgde, dbde, dade;
    int32_t s, t, ww, dsdx, dtdx, dwdx, dsde, dtde, dwde;
    int32_t z, dzdx, dzde;
} n32_tri_cmd;

static n32_tri_cmd s_tri_q[N32_TRI_QUEUE_MAX];
static int s_tri_q_count = 0;

static inline n32_col tri_lookup_tlut(const n32_tri_cmd *cmd, int idx)
{
    uint32_t base = cmd->tlut_base ? cmd->tlut_base : 0x800u;
    uint32_t off = (base + ((uint32_t)(idx & 0xff) << 3)) & 0xffeu;
    uint16_t val = ((uint16_t)s_tmem[off] << 8) | s_tmem[off + 1];
    return cmd->tlut_type ? col_from_ia16(val) : col_from_rgba16(val);
}

static inline n32_col tri_sample_tile(const n32_tri_cmd *cmd, int s_int, int t_int)
{
    const n32_tile *tile = &cmd->tile;
    int s_sh = apply_tile_shift(s_int, tile->shift_s);
    int t_sh = apply_tile_shift(t_int, tile->shift_t);
    int clamp_s = tile->cs || (tile->mask_s == 0);
    int clamp_t = tile->ct || (tile->mask_t == 0);
    int s = clamp_mask_coord(s_sh, tile->sl, tile->sh, tile->mask_s, tile->ms, clamp_s);
    int t = clamp_mask_coord(t_sh, tile->tl, tile->th, tile->mask_t, tile->mt, clamp_t);

    uint32_t row_bytes = (uint32_t)(tile->line << 3);
    uint32_t base = (uint32_t)(tile->tmem << 3) + (uint32_t)t * row_bytes;
    n32_col c = { 255, 255, 255, 255 };

    if (cmd->en_tlut && tile->size <= 1)
    {
        if (tile->size == 0)
        {
            uint32_t baddr = base + (uint32_t)(s >> 1);
            uint8_t byte = s_tmem[baddr & 0xfff];
            int idx = (s & 1) ? (byte & 0x0f) : (byte >> 4);
            return tri_lookup_tlut(cmd, (tile->palette << 4) | idx);
        }
        return tri_lookup_tlut(cmd, s_tmem[(base + (uint32_t)s) & 0xfff]);
    }

    switch (tile->size)
    {
    case 0:
    {
        uint8_t byte = s_tmem[(base + (uint32_t)(s >> 1)) & 0xfff];
        uint8_t nib = (s & 1) ? (byte & 0x0f) : (byte >> 4);
        if (tile->format == FMT_IA)
        {
            uint8_t i = (uint8_t)((nib >> 1) * 255 / 7);
            c.r = c.g = c.b = i; c.a = (nib & 1) ? 255 : 0;
        }
        else
        {
            uint8_t i = (uint8_t)(nib | (nib << 4));
            c.r = c.g = c.b = c.a = i;
        }
        break;
    }
    case 1:
    {
        uint8_t byte = s_tmem[(base + (uint32_t)s) & 0xfff];
        if (tile->format == FMT_IA)
        {
            c.r = c.g = c.b = (uint8_t)((byte & 0xf0) | (byte >> 4));
            c.a = (uint8_t)(((byte & 0x0f) << 4) | (byte & 0x0f));
        }
        else
        {
            c.r = c.g = c.b = c.a = byte;
        }
        break;
    }
    case 2:
    {
        uint32_t baddr = (base + ((uint32_t)s << 1)) & 0xffeu;
        uint16_t val = ((uint16_t)s_tmem[baddr] << 8) | s_tmem[baddr + 1];
        return (tile->format == FMT_IA) ? col_from_ia16(val) : col_from_rgba16(val);
    }
    case 3:
    {
        uint32_t lo = (base + ((uint32_t)s << 1)) & 0x7feu;
        c.r = s_tmem[lo]; c.g = s_tmem[lo + 1];
        c.b = s_tmem[lo + 0x800]; c.a = s_tmem[lo + 0x801];
        break;
    }
    }
    return c;
}

static inline n32_col tri_eval_comb_cyc(const n32_tri_cmd *cmd, int cyc, n32_col comb, n32_col tex, n32_col shade)
{
    n32_col out;
    int sa = cmd->c_sub_a[cyc], sb = cmd->c_sub_b[cyc], cm = cmd->c_mul[cyc], ca = cmd->c_add[cyc];
    if (sa >= 8 && sb >= 8 && cm >= 16)
    {
        if (ca == 1 || ca == 2) out = tex;
        else if (ca == 4) out = shade;
        else if (ca == 3) out = cmd->prim_color;
        else if (ca == 5) out = cmd->env_color;
        else if (ca == 0) out = comb;
        else { out.r = out.g = out.b = (ca == 6) ? 255 : 0; out.a = 255; }
    }
    else if (sb >= 8 && ca == 7 && sa == 1 && cm == 4)
    {
        out.r = (uint8_t)((tex.r * shade.r) >> 8);
        out.g = (uint8_t)((tex.g * shade.g) >> 8);
        out.b = (uint8_t)((tex.b * shade.b) >> 8);
        out.a = 255;
    }
    else if (sb >= 8 && ca == 7 && sa == 1 && cm == 3)
    {
        out.r = (uint8_t)((tex.r * cmd->prim_color.r) >> 8);
        out.g = (uint8_t)((tex.g * cmd->prim_color.g) >> 8);
        out.b = (uint8_t)((tex.b * cmd->prim_color.b) >> 8);
        out.a = 255;
    }
    else
    {
        int sr0, sg0, sb0, sr1, sg1, sb1, mr, mg, mb, rr, rg, rb;
        switch (sa) {
            case 0: sr0=comb.r; sg0=comb.g; sb0=comb.b; break;
            case 1: case 2: sr0=tex.r; sg0=tex.g; sb0=tex.b; break;
            case 3: sr0=cmd->prim_color.r; sg0=cmd->prim_color.g; sb0=cmd->prim_color.b; break;
            case 4: sr0=shade.r; sg0=shade.g; sb0=shade.b; break;
            case 5: sr0=cmd->env_color.r; sg0=cmd->env_color.g; sb0=cmd->env_color.b; break;
            case 6: sr0=sg0=sb0=255; break;
            case 7: sr0=sg0=sb0=comb.a; break;
            default: sr0=sg0=sb0=0; break;
        }
        switch (sb) {
            case 0: sr1=comb.r; sg1=comb.g; sb1=comb.b; break;
            case 1: case 2: sr1=tex.r; sg1=tex.g; sb1=tex.b; break;
            case 3: sr1=cmd->prim_color.r; sg1=cmd->prim_color.g; sb1=cmd->prim_color.b; break;
            case 4: sr1=shade.r; sg1=shade.g; sb1=shade.b; break;
            case 5: sr1=cmd->env_color.r; sg1=cmd->env_color.g; sb1=cmd->env_color.b; break;
            case 6: sr1=sg1=sb1=255; break;
            default: sr1=sg1=sb1=0; break;
        }
        switch (cm) {
            case 0: mr=comb.r; mg=comb.g; mb=comb.b; break;
            case 1: case 2: mr=tex.r; mg=tex.g; mb=tex.b; break;
            case 3: mr=cmd->prim_color.r; mg=cmd->prim_color.g; mb=cmd->prim_color.b; break;
            case 4: mr=shade.r; mg=shade.g; mb=shade.b; break;
            case 5: mr=cmd->env_color.r; mg=cmd->env_color.g; mb=cmd->env_color.b; break;
            case 6: mr=mg=mb=255; break;
            case 7: mr=mg=mb=comb.a; break;
            case 8: case 9: mr=mg=mb=tex.a; break;
            case 10: mr=mg=mb=cmd->prim_color.a; break;
            case 11: mr=mg=mb=shade.a; break;
            case 12: mr=mg=mb=cmd->env_color.a; break;
            case 14: mr=mg=mb=cmd->prim_lod_frac; break;
            default: mr=mg=mb=0; break;
        }
        switch (ca) {
            case 0: rr=comb.r; rg=comb.g; rb=comb.b; break;
            case 1: case 2: rr=tex.r; rg=tex.g; rb=tex.b; break;
            case 3: rr=cmd->prim_color.r; rg=cmd->prim_color.g; rb=cmd->prim_color.b; break;
            case 4: rr=shade.r; rg=shade.g; rb=shade.b; break;
            case 5: rr=cmd->env_color.r; rg=cmd->env_color.g; rb=cmd->env_color.b; break;
            case 6: rr=rg=rb=255; break;
            default: rr=rg=rb=0; break;
        }
        out.r = (uint8_t)CLAMP_U8((((sr0 - sr1) * mr) >> 8) + rr);
        out.g = (uint8_t)CLAMP_U8((((sg0 - sg1) * mg) >> 8) + rg);
        out.b = (uint8_t)CLAMP_U8((((sb0 - sb1) * mb) >> 8) + rb);
    }

    int aa = cmd->a_sub_a[cyc], ab = cmd->a_sub_b[cyc], am = cmd->a_mul[cyc], ad = cmd->a_add[cyc];
    if (aa == 7 && ab == 7 && am == 7)
    {
        switch (ad) {
            case 0: out.a = comb.a; break;
            case 1: case 2: out.a = tex.a; break;
            case 3: out.a = cmd->prim_color.a; break;
            case 4: out.a = shade.a; break;
            case 5: out.a = cmd->env_color.a; break;
            case 6: out.a = 255; break;
            default: out.a = 0; break;
        }
    }
    else if (ab == 7 && ad == 7 && aa == 1 && am == 4)
    {
        out.a = (uint8_t)((tex.a * shade.a) >> 8);
    }
    else
    {
        int a0=0, a1=0, amv=0, adv=0;
        switch (aa) { case 0: a0=comb.a; break; case 1: case 2: a0=tex.a; break; case 3: a0=cmd->prim_color.a; break; case 4: a0=shade.a; break; case 5: a0=cmd->env_color.a; break; case 6: a0=255; break; }
        switch (ab) { case 0: a1=comb.a; break; case 1: case 2: a1=tex.a; break; case 3: a1=cmd->prim_color.a; break; case 4: a1=shade.a; break; case 5: a1=cmd->env_color.a; break; case 6: a1=255; break; }
        switch (am) { case 0: amv=comb.a; break; case 1: case 2: amv=tex.a; break; case 3: amv=cmd->prim_color.a; break; case 4: amv=shade.a; break; case 5: amv=cmd->env_color.a; break; case 6: amv=255; break; }
        switch (ad) { case 0: adv=comb.a; break; case 1: case 2: adv=tex.a; break; case 3: adv=cmd->prim_color.a; break; case 4: adv=shade.a; break; case 5: adv=cmd->env_color.a; break; case 6: adv=255; break; }
        out.a = (uint8_t)CLAMP_U8((((a0 - a1) * amv) >> 8) + adv);
    }
    return out;
}

static inline void tri_write_fb(uint8_t *rdram, const n32_tri_cmd *cmd, int x, int y, n32_col c)
{
    if (cmd->fb_size == 2)
    {
        uint32_t addr = cmd->fb_addr + (uint32_t)((y * cmd->fb_w + x) << 1);
        if (cmd->force_blend && c.a < 248)
        {
            if (c.a < 8) return;
            uint16_t dst = RDRAM_READ16(rdram, addr);
            uint32_t dr = ((dst >> 11) & 0x1f) << 3;
            uint32_t dg = ((dst >> 6)  & 0x1f) << 3;
            uint32_t db = ((dst >> 1)  & 0x1f) << 3;
            uint32_t a = c.a, ia = 255u - a;
            RDRAM_WRITE16(rdram, addr, rgba_to_5551((c.r * a + dr * ia) >> 8, (c.g * a + dg * ia) >> 8, (c.b * a + db * ia) >> 8, 255));
        }
        else
        {
            RDRAM_WRITE16(rdram, addr, rgba_to_5551(c.r, c.g, c.b, 255));
        }
    }
    else if (cmd->fb_size == 3)
    {
        uint32_t addr = cmd->fb_addr + (uint32_t)((y * cmd->fb_w + x) << 2);
        RDRAM_WRITE32(rdram, addr, ((uint32_t)c.r << 24) | ((uint32_t)c.g << 16) | ((uint32_t)c.b << 8) | 0xffu);
    }
}

static void tri_rasterize_one(uint8_t *rdram, const n32_tri_cmd *cmd, unsigned wid, unsigned nworkers)
{
    const int ystart = cmd->ystart;
    const int ymid   = cmd->ymid;
    const int yend   = cmd->yend;
    const int step   = (int)nworkers;

    /* Interleaved scanlines (y % 3 == wid): perfect load balance across Cores 0, 2, 3! */
    int y0 = (ystart < cmd->sc_yh) ? cmd->sc_yh : ystart;
    int y1 = (yend   > cmd->sc_yl) ? cmd->sc_yl : yend;
    if (y0 > y1) return;

    int rem = y0 % step;
    int y = y0 + (((int)wid - rem + step) % step);
    if (y > y1) return;

    int dy4_raw = (y << 2) - cmd->yh4;
    int32_t r  = cmd->r  + (int32_t)(((int64_t)cmd->drde * dy4_raw) >> 2);
    int32_t g  = cmd->g  + (int32_t)(((int64_t)cmd->dgde * dy4_raw) >> 2);
    int32_t b  = cmd->b  + (int32_t)(((int64_t)cmd->dbde * dy4_raw) >> 2);
    int32_t a  = cmd->a  + (int32_t)(((int64_t)cmd->dade * dy4_raw) >> 2);
    int32_t s  = cmd->s  + (int32_t)(((int64_t)cmd->dsde * dy4_raw) >> 2);
    int32_t t  = cmd->t  + (int32_t)(((int64_t)cmd->dtde * dy4_raw) >> 2);
    int32_t ww = cmd->ww + (int32_t)(((int64_t)cmd->dwde * dy4_raw) >> 2);
    int32_t z  = cmd->z  + (int32_t)(((int64_t)cmd->dzde * dy4_raw) >> 2);

    const int use_z = cmd->z_compare_en || cmd->z_update_en;
    const int do_alpha_cut = cmd->alpha_compare_en || cmd->alpha_cvg_select || cmd->force_blend;
    const int is_rgba16 = cmd->has_tex && cmd->tile.format == FMT_RGBA && cmd->tile.size == 2;
    const n32_col zero = { 0, 0, 0, 0 };

    for (; y <= y1; y += step)
    {
        int dy4 = (y << 2) - cmd->yh4;
        if (dy4 < 0) dy4 = 0;
        int dy4_max = cmd->yl4 - cmd->yh4;
        int dy4_hi = ((y + 1) << 2) - cmd->yh4;
        if (dy4_hi > dy4_max) dy4_hi = dy4_max;
        if (dy4_hi < 0) dy4_hi = 0;

        int32_t xh    = cmd->xh + (int32_t)(((int64_t)cmd->dxhdy * dy4) >> 2);
        int32_t xh_hi = cmd->xh + (int32_t)(((int64_t)cmd->dxhdy * dy4_hi) >> 2);
        int32_t xh_min = (xh_hi < xh) ? xh_hi : xh;
        int32_t xh_max = (xh_hi > xh) ? xh_hi : xh;
        int32_t xm_min = 0x7fffffff, xm_max = -0x7fffffff;
        int y4 = y << 2;
        int y4_hi = (y + 1) << 2;
        if (y4 < cmd->ym4 && cmd->ym4 > cmd->yh4)
        {
            int dm_lo = (y4    < cmd->yh4) ? 0 : (y4    - cmd->yh4);
            int dm_hi = (y4_hi > cmd->ym4) ? (cmd->ym4 - cmd->yh4) : (y4_hi - cmd->yh4);
            if (dm_hi < dm_lo) dm_hi = dm_lo;
            int32_t a0 = cmd->xm + (int32_t)(((int64_t)cmd->dxmdy * dm_lo) >> 2);
            int32_t a1 = cmd->xm + (int32_t)(((int64_t)cmd->dxmdy * dm_hi) >> 2);
            if (a0 < xm_min) xm_min = a0;
            if (a0 > xm_max) xm_max = a0;
            if (a1 < xm_min) xm_min = a1;
            if (a1 > xm_max) xm_max = a1;
        }
        if (y4_hi > cmd->ym4 && cmd->yl4 > cmd->ym4)
        {
            int dl_lo = (y4    < cmd->ym4) ? 0 : (y4    - cmd->ym4);
            int dl_hi = (y4_hi > cmd->yl4) ? (cmd->yl4 - cmd->ym4) : (y4_hi - cmd->ym4);
            if (dl_hi < dl_lo) dl_hi = dl_lo;
            int32_t b0 = cmd->xl + (int32_t)(((int64_t)cmd->dxldy * dl_lo) >> 2);
            int32_t b1 = cmd->xl + (int32_t)(((int64_t)cmd->dxldy * dl_hi) >> 2);
            if (b0 < xm_min) xm_min = b0;
            if (b0 > xm_max) xm_max = b0;
            if (b1 < xm_min) xm_min = b1;
            if (b1 > xm_max) xm_max = b1;
        }
        if (xm_min > xm_max)
            xm_min = xm_max = (y < ymid) ? cmd->xm : cmd->xl;
        int x0, x1;
        int major_x = xh >> 16;
        if (cmd->lft)
        {
            x0 = xh_min >> 16;
            x1 = (xm_max + 0xffff) >> 16;
        }
        else
        {
            x0 = xm_min >> 16;
            x1 = (xh_max + 0xffff) >> 16;
        }
        if (x0 < cmd->sc_xh) x0 = cmd->sc_xh;
        if (x1 > cmd->sc_xl) x1 = cmd->sc_xl;

        if (x0 <= x1)
        {
            int dx_start = x0 - major_x;
            int32_t pr = r + dx_start * cmd->drdx;
            int32_t pg = g + dx_start * cmd->dgdx;
            int32_t pb = b + dx_start * cmd->dbdx;
            int32_t pa = a + dx_start * cmd->dadx;
            int32_t ps = s + dx_start * cmd->dsdx;
            int32_t pt = t + dx_start * cmd->dtdx;
            int32_t pw = ww + dx_start * cmd->dwdx;
            int32_t pz = z + dx_start * cmd->dzdx;

            int len = x1 - x0 + 1;
            int32_t u = ps >> 16;
            int32_t v = pt >> 16;
            int32_t du = cmd->dsdx >> 16;
            int32_t dv = cmd->dtdx >> 16;
            if (cmd->has_tex && cmd->persp_tex_en && len >= 8)
            {
                float w0 = (float)(pw >> 16);
                float w1 = (float)((pw + cmd->dwdx * len) >> 16);
                float invw0 = (w0 > 1.0f) ? (32768.0f / w0) : 1.0f;
                float invw1 = (w1 > 1.0f) ? (32768.0f / w1) : 1.0f;
                float u0 = (float)(ps >> 16) * invw0;
                float v0 = (float)(pt >> 16) * invw0;
                float u1 = (float)((ps + cmd->dsdx * len) >> 16) * invw1;
                float v1 = (float)((pt + cmd->dtdx * len) >> 16) * invw1;
                float invlen = 1.0f / (float)len;
                u = (int32_t)u0;
                v = (int32_t)v0;
                du = (int32_t)((u1 - u0) * invlen);
                dv = (int32_t)((v1 - v0) * invlen);
            }

            const int is_tex_shade = cmd->has_tex && cmd->cycle_type == CYCLE_TYPE_1
                                  && cmd->c_sub_b[1] >= 8 && cmd->c_add[1] == 7
                                  && cmd->c_sub_a[1] == 1 && cmd->c_mul[1] == 4
                                  && !cmd->force_blend && !do_alpha_cut
                                  && cmd->fb_size == 2;
            const int is_pure_shade = !cmd->has_tex && cmd->cycle_type == CYCLE_TYPE_1
                                   && cmd->c_sub_a[1] >= 8 && cmd->c_sub_b[1] >= 8
                                   && cmd->c_mul[1] >= 16 && cmd->c_add[1] == 4
                                   && !cmd->force_blend && !do_alpha_cut
                                   && cmd->fb_size == 2;
            const uint32_t fb_row_addr = cmd->fb_addr + (uint32_t)(y * cmd->fb_w << 1);
            uint32_t z_row = cmd->zb_addr + (uint32_t)(y * cmd->fb_w << 1);
            int x;

            if (is_pure_shade)
            {
                /* Hot fast-path: Gouraud shaded opaque triangle (Mario's face, characters!) */
                for (x = x0; x <= x1; x++)
                {
                    uint16_t sz = 0;
                    uint32_t zaddr = 0;
                    if (use_z)
                    {
                        sz = cmd->z_source_sel ? cmd->prim_z : (uint16_t)((pz >> 16) & 0xffffu);
                        zaddr = z_row + ((uint32_t)x << 1);
                        if (cmd->z_compare_en)
                        {
                            uint16_t oz = RDRAM_READ16(rdram, zaddr);
                            if (oz < 0xfffcu && sz > oz + 2u)
                            {
                                pr += cmd->drdx; pg += cmd->dgdx; pb += cmd->dbdx; pz += cmd->dzdx;
                                continue;
                            }
                        }
                    }
                    uint32_t r8 = CLAMP_U8(pr >> 16);
                    uint32_t g8 = CLAMP_U8(pg >> 16);
                    uint32_t b8 = CLAMP_U8(pb >> 16);
                    RDRAM_WRITE16(rdram, fb_row_addr + ((uint32_t)x << 1), rgba_to_5551(r8, g8, b8, 255));
                    if (cmd->z_update_en)
                        RDRAM_WRITE16(rdram, zaddr, sz);
                    pr += cmd->drdx; pg += cmd->dgdx; pb += cmd->dbdx; pz += cmd->dzdx;
                }
            }
            else if (is_tex_shade && is_rgba16 && !cmd->tile.cs && !cmd->tile.ct && cmd->tile.mask_s > 0 && cmd->tile.mask_t > 0 && cmd->tile.shift_s == 0 && cmd->tile.shift_t == 0)
            {
                /* Ultra-hot fast-path: tiled RGBA16 opaque TEX * SHADE (walls, floors, grass, castle!) */
                const uint32_t row_bytes = (uint32_t)(cmd->tile.line << 3);
                const uint32_t tmem_base = (uint32_t)(cmd->tile.tmem << 3);
                const int ms_bits = (1 << cmd->tile.mask_s) - 1;
                const int mt_bits = (1 << cmd->tile.mask_t) - 1;
                const int sl_i = cmd->tile.sl >> 2;
                const int tl_i = cmd->tile.tl >> 2;
                for (x = x0; x <= x1; x++)
                {
                    uint16_t sz = 0;
                    uint32_t zaddr = 0;
                    if (use_z)
                    {
                        sz = cmd->z_source_sel ? cmd->prim_z : (uint16_t)((pz >> 16) & 0xffffu);
                        zaddr = z_row + ((uint32_t)x << 1);
                        if (cmd->z_compare_en)
                        {
                            uint16_t oz = RDRAM_READ16(rdram, zaddr);
                            if (oz < 0xfffcu && sz > oz + 2u)
                            {
                                pr += cmd->drdx; pg += cmd->dgdx; pb += cmd->dbdx;
                                u += du; v += dv; pz += cmd->dzdx;
                                continue;
                            }
                        }
                    }
                    int ts = ((u >> 5) - sl_i) & ms_bits;
                    int tt = ((v >> 5) - tl_i) & mt_bits;
                    uint32_t baddr = (tmem_base + (uint32_t)tt * row_bytes + ((uint32_t)ts << 1)) & 0xffeu;
                    uint16_t tc = ((uint16_t)s_tmem[baddr] << 8) | s_tmem[baddr + 1];
                    if (tc & 1u)
                    {
                        uint32_t r8 = (((tc >> 8) & 0xf8u) * CLAMP_U8(pr >> 16)) >> 8;
                        uint32_t g8 = (((tc >> 3) & 0xf8u) * CLAMP_U8(pg >> 16)) >> 8;
                        uint32_t b8 = (((tc << 2) & 0xf8u) * CLAMP_U8(pb >> 16)) >> 8;
                        RDRAM_WRITE16(rdram, fb_row_addr + ((uint32_t)x << 1), rgba_to_5551(r8, g8, b8, 255));
                        if (cmd->z_update_en)
                            RDRAM_WRITE16(rdram, zaddr, sz);
                    }
                    pr += cmd->drdx; pg += cmd->dgdx; pb += cmd->dbdx;
                    u += du; v += dv; pz += cmd->dzdx;
                }
            }
            else if (is_tex_shade && !is_rgba16)
            {
                /* Hot fast-path: opaque TEX * SHADE triangle */
                for (x = x0; x <= x1; x++)
                {
                    uint16_t sz = 0;
                    uint32_t zaddr = 0;
                    if (use_z)
                    {
                        sz = cmd->z_source_sel ? cmd->prim_z : (uint16_t)((pz >> 16) & 0xffffu);
                        zaddr = z_row + ((uint32_t)x << 1);
                        if (cmd->z_compare_en)
                        {
                            uint16_t oz = RDRAM_READ16(rdram, zaddr);
                            if (oz < 0xfffcu && sz > oz + 2u)
                            {
                                pr += cmd->drdx; pg += cmd->dgdx; pb += cmd->dbdx;
                                u += du; v += dv; pz += cmd->dzdx;
                                continue;
                            }
                        }
                    }
                    n32_col tex = tri_sample_tile(cmd, u >> 5, v >> 5);
                    uint32_t r8 = (tex.r * CLAMP_U8(pr >> 16)) >> 8;
                    uint32_t g8 = (tex.g * CLAMP_U8(pg >> 16)) >> 8;
                    uint32_t b8 = (tex.b * CLAMP_U8(pb >> 16)) >> 8;
                    RDRAM_WRITE16(rdram, fb_row_addr + ((uint32_t)x << 1), rgba_to_5551(r8, g8, b8, 255));
                    if (cmd->z_update_en)
                        RDRAM_WRITE16(rdram, zaddr, sz);
                    pr += cmd->drdx; pg += cmd->dgdx; pb += cmd->dbdx;
                    u += du; v += dv; pz += cmd->dzdx;
                }
            }
            else
            for (x = x0; x <= x1; x++)
            {
                uint16_t sz = 0;
                uint32_t zaddr = 0;
                if (use_z)
                {
                    sz = cmd->z_source_sel ? cmd->prim_z : (uint16_t)((pz >> 16) & 0xffffu);
                    zaddr = z_row + ((uint32_t)x << 1);
                    if (cmd->z_compare_en)
                    {
                        uint16_t oz = RDRAM_READ16(rdram, zaddr);
                        if (oz < 0xfffcu && sz > oz + 2u)
                        {
                            pr += cmd->drdx; pg += cmd->dgdx; pb += cmd->dbdx; pa += cmd->dadx;
                            u += du; v += dv; pz += cmd->dzdx;
                            continue;
                        }
                    }
                }

                n32_col shade = {
                    (uint8_t)CLAMP_U8(pr >> 16),
                    (uint8_t)CLAMP_U8(pg >> 16),
                    (uint8_t)CLAMP_U8(pb >> 16),
                    (uint8_t)CLAMP_U8(pa >> 16)
                };
                n32_col tex = cmd->has_tex ? tri_sample_tile(cmd, u >> 5, v >> 5) : shade;
                if (is_rgba16 && tex.a == 0)
                {
                    pr += cmd->drdx; pg += cmd->dgdx; pb += cmd->dbdx; pa += cmd->dadx;
                    u += du; v += dv; pz += cmd->dzdx;
                    continue;
                }

                n32_col out;
                if (cmd->cycle_type == CYCLE_TYPE_FILL)
                    out = col_from_rgba16((uint16_t)(cmd->fill_color & 0xffff));
                else if (cmd->cycle_type == CYCLE_TYPE_2)
                    out = tri_eval_comb_cyc(cmd, 1, tri_eval_comb_cyc(cmd, 0, zero, tex, shade), tex, shade);
                else
                    out = tri_eval_comb_cyc(cmd, 1, zero, tex, shade);

                if (do_alpha_cut && out.a < 16)
                {
                    pr += cmd->drdx; pg += cmd->dgdx; pb += cmd->dbdx; pa += cmd->dadx;
                    u += du; v += dv; pz += cmd->dzdx;
                    continue;
                }

                tri_write_fb(rdram, cmd, x, y, out);
                if (cmd->z_update_en)
                    RDRAM_WRITE16(rdram, zaddr, sz);

                pr += cmd->drdx; pg += cmd->dgdx; pb += cmd->dbdx; pa += cmd->dadx;
                u += du; v += dv; pz += cmd->dzdx;
            }
        }

        r += cmd->drde * step; g += cmd->dgde * step;
        b += cmd->dbde * step; a += cmd->dade * step;
        s += cmd->dsde * step; t += cmd->dtde * step;
        ww += cmd->dwde * step; z += cmd->dzde * step;
    }
}

static void tri_queue_worker(unsigned wid)
{
    uint8_t *rdram = s_cfg.gfx.rdram;
    const int n = s_tri_q_count;
    int i;
    for (i = 0; i < n; i++)
        tri_rasterize_one(rdram, &s_tri_q[i], wid, 3u);
}

static void n32_flush_tris(void)
{
    if (s_tri_q_count == 0) return;
    if (s_tri_q_count <= 2)
    {
        uint8_t *rdram = s_cfg.gfx.rdram;
        int i;
        for (i = 0; i < s_tri_q_count; i++)
            tri_rasterize_one(rdram, &s_tri_q[i], 0u, 1u);
    }
    else
    {
        consoleos_parallel_run(tri_queue_worker);
    }
    s_tri_q_count = 0;
}

static void cmd_triangle(const uint32_t *w, int has_shade, int has_tex, int has_z)
{
    if (!s_cfg.gfx.rdram) return;

    int lft     = (w[0] >> 23) & 1;
    int tilenum = (w[0] >> 16) & 7;
    int yl = SIGN_EXT(w[0] & 0x3fff, 14);
    int ym = SIGN_EXT((w[1] >> 16) & 0x3fff, 14);
    int yh = SIGN_EXT(w[1] & 0x3fff, 14);

    if (yl <= yh) return;
    int ystart = yh >> 2;
    int ymid   = ym >> 2;
    int yend   = yl >> 2;
    if (yend < ystart) return;
    if (ystart > s_rdp.sc_yl || yend < s_rdp.sc_yh) return;

    if (s_tri_q_count >= N32_TRI_QUEUE_MAX)
        n32_flush_tris();

    n32_tri_cmd *cmd = &s_tri_q[s_tri_q_count++];
    cmd->ystart = (int16_t)ystart;
    cmd->ymid   = (int16_t)ymid;
    cmd->yend   = (int16_t)yend;
    cmd->yh4    = (int16_t)yh;
    cmd->ym4    = (int16_t)ym;
    cmd->yl4    = (int16_t)yl;
    cmd->sc_xh  = (int16_t)s_rdp.sc_xh;
    cmd->sc_yh  = (int16_t)s_rdp.sc_yh;
    cmd->sc_xl  = (int16_t)s_rdp.sc_xl;
    cmd->sc_yl  = (int16_t)s_rdp.sc_yl;
    cmd->fb_w   = (int16_t)s_rdp.fb_width;
    cmd->lft    = (uint8_t)lft;
    cmd->has_tex = (uint8_t)has_tex;
    cmd->persp_tex_en = (uint8_t)s_rdp.persp_tex_en;
    cmd->cycle_type   = (uint8_t)s_rdp.cycle_type;
    cmd->z_compare_en = (uint8_t)s_rdp.z_compare_en;
    cmd->z_update_en  = (uint8_t)s_rdp.z_update_en;
    cmd->z_source_sel = (uint8_t)s_rdp.z_source_sel;
    cmd->alpha_compare_en = (uint8_t)s_rdp.alpha_compare_en;
    cmd->alpha_cvg_select = (uint8_t)s_rdp.alpha_cvg_select;
    cmd->force_blend  = (uint8_t)s_rdp.force_blend;
    cmd->en_tlut      = (uint8_t)s_rdp.en_tlut;
    cmd->tlut_type    = (uint8_t)s_rdp.tlut_type;
    cmd->fb_size      = (uint8_t)s_rdp.fb_size;
    cmd->prim_z       = s_rdp.prim_z;
    cmd->fb_addr      = s_rdp.fb_addr;
    cmd->zb_addr      = s_rdp.zb_addr;
    cmd->fill_color   = s_rdp.fill_color;
    cmd->tlut_base    = s_rdp.tlut_base;
    cmd->prim_color   = s_rdp.prim_color;
    cmd->env_color    = s_rdp.env_color;
    cmd->prim_lod_frac = (uint8_t)s_rdp.prim_lod_frac;
    cmd->c_sub_a[0] = (int8_t)s_rdp.c_sub_a[0]; cmd->c_sub_a[1] = (int8_t)s_rdp.c_sub_a[1];
    cmd->c_sub_b[0] = (int8_t)s_rdp.c_sub_b[0]; cmd->c_sub_b[1] = (int8_t)s_rdp.c_sub_b[1];
    cmd->c_mul[0]   = (int8_t)s_rdp.c_mul[0];   cmd->c_mul[1]   = (int8_t)s_rdp.c_mul[1];
    cmd->c_add[0]   = (int8_t)s_rdp.c_add[0];   cmd->c_add[1]   = (int8_t)s_rdp.c_add[1];
    cmd->a_sub_a[0] = (int8_t)s_rdp.a_sub_a[0]; cmd->a_sub_a[1] = (int8_t)s_rdp.a_sub_a[1];
    cmd->a_sub_b[0] = (int8_t)s_rdp.a_sub_b[0]; cmd->a_sub_b[1] = (int8_t)s_rdp.a_sub_b[1];
    cmd->a_mul[0]   = (int8_t)s_rdp.a_mul[0];   cmd->a_mul[1]   = (int8_t)s_rdp.a_mul[1];
    cmd->a_add[0]   = (int8_t)s_rdp.a_add[0];   cmd->a_add[1]   = (int8_t)s_rdp.a_add[1];
    cmd->tile       = s_rdp.tile[tilenum];

    cmd->xl    = (int32_t)w[2];
    cmd->dxldy = SIGN_EXT((int32_t)w[3], 30);
    cmd->xh    = (int32_t)w[4];
    cmd->dxhdy = SIGN_EXT((int32_t)w[5], 30);
    cmd->xm    = (int32_t)w[6];
    cmd->dxmdy = SIGN_EXT((int32_t)w[7], 30);

    int off = 8;
    if (has_shade)
    {
        cmd->r    = (int32_t)((w[off + 0] & 0xffff0000u) | ((w[off + 4] >> 16) & 0x0000ffffu));
        cmd->g    = (int32_t)(((w[off + 0] << 16) & 0xffff0000u) | (w[off + 4] & 0x0000ffffu));
        cmd->b    = (int32_t)((w[off + 1] & 0xffff0000u) | ((w[off + 5] >> 16) & 0x0000ffffu));
        cmd->a    = (int32_t)(((w[off + 1] << 16) & 0xffff0000u) | (w[off + 5] & 0x0000ffffu));
        cmd->drdx = (int32_t)((w[off + 2] & 0xffff0000u) | ((w[off + 6] >> 16) & 0x0000ffffu));
        cmd->dgdx = (int32_t)(((w[off + 2] << 16) & 0xffff0000u) | (w[off + 6] & 0x0000ffffu));
        cmd->dbdx = (int32_t)((w[off + 3] & 0xffff0000u) | ((w[off + 7] >> 16) & 0x0000ffffu));
        cmd->dadx = (int32_t)(((w[off + 3] << 16) & 0xffff0000u) | (w[off + 7] & 0x0000ffffu));
        cmd->drde = (int32_t)((w[off + 8] & 0xffff0000u) | ((w[off + 12] >> 16) & 0x0000ffffu));
        cmd->dgde = (int32_t)(((w[off + 8] << 16) & 0xffff0000u) | (w[off + 12] & 0x0000ffffu));
        cmd->dbde = (int32_t)((w[off + 9] & 0xffff0000u) | ((w[off + 13] >> 16) & 0x0000ffffu));
        cmd->dade = (int32_t)(((w[off + 9] << 16) & 0xffff0000u) | (w[off + 13] & 0x0000ffffu));
        off += 16;
    }
    else
    {
        cmd->r = cmd->g = cmd->b = cmd->a = 0;
        cmd->drdx = cmd->dgdx = cmd->dbdx = cmd->dadx = 0;
        cmd->drde = cmd->dgde = cmd->dbde = cmd->dade = 0;
    }

    if (has_tex)
    {
        cmd->s    = (int32_t)((w[off + 0] & 0xffff0000u) | ((w[off + 4] >> 16) & 0x0000ffffu));
        cmd->t    = (int32_t)(((w[off + 0] << 16) & 0xffff0000u) | (w[off + 4] & 0x0000ffffu));
        cmd->ww   = (int32_t)((w[off + 1] & 0xffff0000u) | ((w[off + 5] >> 16) & 0x0000ffffu));
        cmd->dsdx = (int32_t)((w[off + 2] & 0xffff0000u) | ((w[off + 6] >> 16) & 0x0000ffffu));
        cmd->dtdx = (int32_t)(((w[off + 2] << 16) & 0xffff0000u) | (w[off + 6] & 0x0000ffffu));
        cmd->dwdx = (int32_t)((w[off + 3] & 0xffff0000u) | ((w[off + 7] >> 16) & 0x0000ffffu));
        cmd->dsde = (int32_t)((w[off + 8] & 0xffff0000u) | ((w[off + 12] >> 16) & 0x0000ffffu));
        cmd->dtde = (int32_t)(((w[off + 8] << 16) & 0xffff0000u) | (w[off + 12] & 0x0000ffffu));
        cmd->dwde = (int32_t)((w[off + 9] & 0xffff0000u) | ((w[off + 13] >> 16) & 0x0000ffffu));
        off += 16;
    }
    else
    {
        cmd->s = cmd->t = 0; cmd->ww = 0x7fff0000;
        cmd->dsdx = cmd->dtdx = cmd->dwdx = 0;
        cmd->dsde = cmd->dtde = cmd->dwde = 0;
    }

    if (has_z)
    {
        cmd->z    = (int32_t)w[off];
        cmd->dzdx = (int32_t)w[off + 1];
        cmd->dzde = (int32_t)w[off + 2];
    }
    else
    {
        cmd->z = cmd->dzdx = cmd->dzde = 0;
    }

    /* Direct dispatch: skips batch copy overhead and keeps all 3 cores balanced! */
    if ((yend - ystart) >= 16)
    {
        n32_flush_tris();
    }
}

/* ---------- Dispatcher ---------- */

static void exec_cmd(uint32_t id, const uint32_t *w)
{
    switch (id)
    {
    case CMD_FILL_TRI:          cmd_triangle(w, 0, 0, 0); break;
    case CMD_FILL_Z_TRI:        cmd_triangle(w, 0, 0, 1); break;
    case CMD_TEX_TRI:           cmd_triangle(w, 0, 1, 0); break;
    case CMD_TEX_Z_TRI:         cmd_triangle(w, 0, 1, 1); break;
    case CMD_SHADE_TRI:         cmd_triangle(w, 1, 0, 0); break;
    case CMD_SHADE_Z_TRI:       cmd_triangle(w, 1, 0, 1); break;
    case CMD_SHADE_TEX_TRI:     cmd_triangle(w, 1, 1, 0); break;
    case CMD_SHADE_TEX_Z_TRI:   cmd_triangle(w, 1, 1, 1); break;

    case CMD_TEX_RECT:          n32_flush_tris(); cmd_tex_rect(w, 0); break;
    case CMD_TEX_RECT_FLIP:     n32_flush_tris(); cmd_tex_rect(w, 1); break;
    case CMD_FILL_RECT:         n32_flush_tris(); cmd_fill_rect(w); break;

    case CMD_SET_COLOR_IMAGE:
        n32_flush_tris();
        s_rdp.fb_format = (w[0] >> 21) & 7;
        s_rdp.fb_size   = (w[0] >> 19) & 3;
        s_rdp.fb_width  = (w[0] & 0x3ff) + 1;
        s_rdp.fb_addr   =  w[1] & 0x00ffffffu;
        s_rdp.last_fb_addr  = s_rdp.fb_addr;
        s_rdp.last_fb_width = s_rdp.fb_width;
        break;

    case CMD_SET_MASK_IMAGE:
        n32_flush_tris();
        s_rdp.zb_addr = w[1] & 0x00ffffffu;
        break;

    case CMD_SET_TEX_IMAGE:
        s_rdp.tex_format = (w[0] >> 21) & 7;
        s_rdp.tex_size   = (w[0] >> 19) & 3;
        s_rdp.tex_width  = (w[0] & 0x3ff) + 1;
        s_rdp.tex_addr   =  w[1] & 0x00ffffffu;
        break;

    case CMD_SET_SCISSOR:
        s_rdp.sc_xh = ((w[0] >> 12) & 0xfff) >> 2;
        s_rdp.sc_yh = ( w[0]        & 0xfff) >> 2;
        s_rdp.sc_xl = ((w[1] >> 12) & 0xfff) >> 2;
        s_rdp.sc_yl = ( w[1]        & 0xfff) >> 2;
        if (s_rdp.sc_xl >= N32_MAX_W) s_rdp.sc_xl = N32_MAX_W - 1;
        if (s_rdp.sc_yl >= N32_MAX_H) s_rdp.sc_yl = N32_MAX_H - 1;
        break;

    case CMD_SET_OTHER_MODES:
        s_rdp.cycle_type       = (w[0] >> 20) & 3;
        s_rdp.persp_tex_en     = (w[0] >> 19) & 1;
        s_rdp.en_tlut          = (w[0] >> 15) & 1;
        s_rdp.tlut_type        = (w[0] >> 14) & 1;
        s_rdp.force_blend      = (w[1] >> 14) & 1;
        s_rdp.alpha_cvg_select = (w[1] >> 13) & 1;
        s_rdp.z_mode           = (w[1] >> 10) & 3;
        s_rdp.z_update_en      = (w[1] >>  5) & 1;
        s_rdp.z_compare_en     = (w[1] >>  4) & 1;
        s_rdp.z_source_sel     = (w[1] >>  2) & 1;
        s_rdp.alpha_compare_en = (w[1] >>  0) & 1;
        break;

    case CMD_SET_COMBINE:
        s_rdp.comb_hi = w[0];
        s_rdp.comb_lo = w[1];
        /* Cycle 0 */
        s_rdp.c_sub_a[0] = (w[0] >> 20) & 0x0f;
        s_rdp.c_mul[0]   = (w[0] >> 15) & 0x1f;
        s_rdp.a_sub_a[0] = (w[0] >> 12) & 0x07;
        s_rdp.a_mul[0]   = (w[0] >>  9) & 0x07;
        s_rdp.c_sub_b[0] = (w[1] >> 28) & 0x0f;
        s_rdp.c_add[0]   = (w[1] >> 15) & 0x07;
        s_rdp.a_sub_b[0] = (w[1] >> 12) & 0x07;
        s_rdp.a_add[0]   = (w[1] >>  9) & 0x07;
        /* Cycle 1 (also used directly in 1-cycle mode!) */
        s_rdp.c_sub_a[1] = (w[0] >>  5) & 0x0f;
        s_rdp.c_mul[1]   =  w[0]        & 0x1f;
        s_rdp.c_sub_b[1] = (w[1] >> 24) & 0x0f;
        s_rdp.a_sub_a[1] = (w[1] >> 21) & 0x07;
        s_rdp.a_mul[1]   = (w[1] >> 18) & 0x07;
        s_rdp.c_add[1]   = (w[1] >>  6) & 0x07;
        s_rdp.a_sub_b[1] = (w[1] >>  3) & 0x07;
        s_rdp.a_add[1]   =  w[1]        & 0x07;
        break;

    case CMD_SET_FILL_COLOR:    s_rdp.fill_color = w[1]; break;
    case CMD_SET_PRIM_COLOR:
        s_rdp.prim_lod_frac = w[0] & 0xff;
        s_rdp.prim_color = col_from_u32_be(w[1]);
        break;
    case CMD_SET_ENV_COLOR:     s_rdp.env_color = col_from_u32_be(w[1]); break;
    case CMD_SET_FOG_COLOR:     s_rdp.fog_color = col_from_u32_be(w[1]); break;
    case CMD_SET_BLEND_COLOR:   s_rdp.blend_color = col_from_u32_be(w[1]); break;
    case CMD_SET_PRIM_DEPTH:
        s_rdp.prim_z  = (uint16_t)(w[1] >> 16);
        s_rdp.prim_dz = (uint16_t)(w[1] & 0xffff);
        break;

    case CMD_SET_TILE:
    {
        int ti = (w[1] >> 24) & 7;
        n32_tile *tile = &s_rdp.tile[ti];
        tile->format  = (w[0] >> 21) & 7;
        tile->size    = (w[0] >> 19) & 3;
        tile->line    = (w[0] >>  9) & 0x1ff;
        tile->tmem    =  w[0]        & 0x1ff;
        tile->palette = (w[1] >> 20) & 0x0f;
        tile->ct      = (w[1] >> 19) & 1;
        tile->mt      = (w[1] >> 18) & 1;
        tile->mask_t  = (w[1] >> 14) & 0x0f;
        tile->shift_t = (w[1] >> 10) & 0x0f;
        tile->cs      = (w[1] >>  9) & 1;
        tile->ms      = (w[1] >>  8) & 1;
        tile->mask_s  = (w[1] >>  4) & 0x0f;
        tile->shift_s =  w[1]        & 0x0f;
        break;
    }

    case CMD_SET_TILE_SIZE:
    {
        int ti = (w[1] >> 24) & 7;
        n32_tile *tile = &s_rdp.tile[ti];
        tile->sl = (w[0] >> 12) & 0xfff;
        tile->tl =  w[0]        & 0xfff;
        tile->sh = (w[1] >> 12) & 0xfff;
        tile->th =  w[1]        & 0xfff;
        break;
    }

    case CMD_LOAD_BLOCK:        n32_flush_tris(); cmd_load_block(w); break;
    case CMD_LOAD_TILE:         n32_flush_tris(); cmd_load_tile(w); break;
    case CMD_LOAD_TLUT:         n32_flush_tris(); cmd_load_tlut(w); break;

    case CMD_SYNC_FULL:
        n32_flush_tris();
        if (s_cfg.gfx.mi_intr_reg && s_cfg.gfx.mi_intr_cb)
        {
            *s_cfg.gfx.mi_intr_reg |= DP_INTERRUPT;
            s_cfg.gfx.mi_intr_cb();
        }
        break;

    default:
        break;
    }
}

/* ---------- Public API (Drop-in replacement for n64video.c / vi.c) ---------- */

void n64video_config_init(struct n64video_config *config)
{
    if (!config) return;
    memset(config, 0, sizeof(*config));
    config->upscale = 1;
    config->num_workers = 1;
}

void n64video_init(struct n64video_config *config)
{
    if (config) s_cfg = *config;
    memset(&s_rdp, 0, sizeof(s_rdp));
    memset(s_tmem, 0, sizeof(s_tmem));
    memset(s_out_fb, 0, sizeof(s_out_fb));
    s_rdp.fb_width = 320;
    s_rdp.fb_size = 2;
    s_rdp.sc_xl = 319;
    s_rdp.sc_yl = 239;
    s_cmd_pos = 0;
    s_cmd_len = 0;
    s_tri_q_count = 0;
}

void n64video_close(void) {}
void n64video_finish(void) {}
uint32_t n64video_flush_count(void) { return 0; }
void n64video_set_native_lod(bool enable) { (void)enable; }

uint8_t *n64video_hidden_store(size_t *size)
{
    if (size) *size = 0;
    return NULL;
}

void n64video_hidden_written(uint32_t byte_addr) { (void)byte_addr; }
void n64video_dps_arm(void) {}
int n64video_dps_take(uint32_t words[32]) { (void)words; return 0; }

void n64video_state_reset(void) {}
void n64video_state_unused(void) {}
void *n64video_pixel_domain(void) { return NULL; }
void n64video_resolve(uint32_t addr, uint32_t width, uint32_t rows, uint32_t size)
{
    (void)addr; (void)width; (void)rows; (void)size;
}
void n64video_resolve_for_display(uint32_t origin) { (void)origin; }
int n64video_drawn_image_for(uint32_t addr, uint32_t *base, uint32_t *width)
{
    (void)addr; (void)base; (void)width; return 0;
}

void n64video_set_hle_cmd_buffer(const uint32_t *buf, uint32_t base_byte_addr, uint32_t len_bytes)
{
    s_hle_buf = buf;
    s_hle_base_idx = base_byte_addr >> 2;
    s_hle_len_words = len_bytes >> 2;
}

void n64video_process_list(void)
{
    uint32_t _t0 = n32_now_us();
    uint32_t **dp_reg = s_cfg.gfx.dp_reg;
    uint8_t *rdram = s_cfg.gfx.rdram;
    uint32_t *dmem = (uint32_t *)s_cfg.gfx.dmem;
    if (!dp_reg || !rdram) return;

    uint32_t dp_cur = (*dp_reg[DP_CURRENT] & 0x00fffff8u) >> 2;
    uint32_t dp_end = (*dp_reg[DP_END]     & 0x00fffff8u) >> 2;
    if (dp_end <= dp_cur) return;

    bool xbus = ((*dp_reg[DP_STATUS] & DP_STATUS_XBUS_DMA) != 0) && (s_hle_buf == NULL);

    while (dp_cur < dp_end)
    {
        uint32_t word;
        if (xbus && dmem)
            word = dmem[dp_cur & 0x3ffu];
        else if (s_hle_buf && (dp_cur - s_hle_base_idx) < s_hle_len_words)
            word = s_hle_buf[dp_cur - s_hle_base_idx];
        else
            word = RDRAM_READ32(rdram, dp_cur << 2);
        dp_cur++;

        if (s_cmd_pos == 0)
        {
            s_cmd_id = (word >> 24) & 0x3fu;
            s_cmd_len = s_cmd_words[s_cmd_id];
        }
        if (s_cmd_pos < 64)
            s_cmd_buf[s_cmd_pos] = word;
        s_cmd_pos++;

        if (s_cmd_pos >= s_cmd_len)
        {
            exec_cmd(s_cmd_id, s_cmd_buf);
            s_cmd_pos = 0;
        }
    }

    *dp_reg[DP_CURRENT] = dp_cur << 2;
    n32_flush_tris();
    s_prof_rdp_acc += (n32_now_us() - _t0);
}

static struct {
    uint32_t origin;
    int width;
    int height;
    int type;
} s_vi_job;

static void vi_worker_fn(unsigned wid)
{
    uint8_t *rdram = s_cfg.gfx.rdram;
    const uint32_t origin = s_vi_job.origin;
    const int width  = s_vi_job.width;
    const int height = s_vi_job.height;
    const int type   = s_vi_job.type;

    if (type == 2) /* RGBA5551 -> struct rgba (BGRA8888) */
    {
        int y;
        for (y = (int)wid; y < height; y += 3)
        {
            const uint32_t row_addr = (origin + (uint32_t)(y * width << 1)) & RDRAM_MASK;
            struct rgba *dst = &s_out_fb[y * width];
            int x = 0;
#if N32_HAS_NEON
            if ((row_addr & 3u) == 0u && row_addr + ((uint32_t)width << 1) <= (RDRAM_MASK + 1u))
            {
                const uint16_t *src = (const uint16_t *)(rdram + row_addr);
                const uint8x8_t v_ff = vdup_n_u8(0xff);
                const uint16x8_t v_mask = vdupq_n_u16(0xf8);
                for (; x + 8 <= width; x += 8)
                {
                    uint16x8_t p = vrev32q_u16(vld1q_u16(src + x));
                    uint8x8x4_t out;
                    out.val[0] = vmovn_u16(vandq_u16(vshlq_n_u16(p, 2), v_mask)); /* B */
                    out.val[1] = vmovn_u16(vandq_u16(vshrq_n_u16(p, 3), v_mask)); /* G */
                    out.val[2] = vmovn_u16(vandq_u16(vshrq_n_u16(p, 8), v_mask)); /* R */
                    out.val[3] = v_ff;                                             /* A */
                    vst4_u8((uint8_t *)(dst + x), out);
                }
            }
#endif
            for (; x < width; x++)
            {
                uint16_t p = RDRAM_READ16(rdram, row_addr + ((uint32_t)x << 1));
                dst[x].r = (uint8_t)((p >> 8) & 0xf8u);
                dst[x].g = (uint8_t)((p >> 3) & 0xf8u);
                dst[x].b = (uint8_t)((p << 2) & 0xf8u);
                dst[x].a = 0xff;
            }
        }
    }
    else /* RGBA8888 -> struct rgba */
    {
        int y;
        for (y = (int)wid; y < height; y += 3)
        {
            const uint32_t row_addr = origin + (uint32_t)(y * width << 2);
            struct rgba *dst = &s_out_fb[y * width];
            int x;
            for (x = 0; x < width; x++)
            {
                uint32_t p = RDRAM_READ32(rdram, row_addr + ((uint32_t)x << 2));
                dst[x].r = (uint8_t)(p >> 24);
                dst[x].g = (uint8_t)(p >> 16);
                dst[x].b = (uint8_t)(p >>  8);
                dst[x].a = 0xff;
            }
        }
    }
}

void n64video_update_screen(void)
{
    uint32_t **vi_reg = s_cfg.gfx.vi_reg;
    uint8_t *rdram = s_cfg.gfx.rdram;
    if (!vi_reg || !rdram) return;

    uint32_t status = *vi_reg[VI_STATUS];
    int type = status & 3; /* 2=16b, 3=32b */
    uint32_t origin = *vi_reg[VI_ORIGIN] & 0x00ffffffu;
    int width = (int)(*vi_reg[VI_WIDTH] & 0xfffu);
    if (width <= 0 || width > N32_MAX_W) width = 320;

    int height = (width <= 320) ? 240 : 480;
    if (type < 2) { origin = s_rdp.last_fb_addr; type = 2; }

    uint32_t _vi0 = n32_now_us();
    s_vi_job.origin = origin;
    s_vi_job.width = width;
    s_vi_job.height = height;
    s_vi_job.type = type;
    consoleos_parallel_run(vi_worker_fn);
    s_prof_vi_us  = n32_now_us() - _vi0;
    s_prof_rdp_us = s_prof_rdp_acc;
    s_prof_rdp_acc = 0;

    struct frame_buffer fb;
    fb.pixels = s_out_fb;
    fb.width = (uint32_t)width;
    fb.height = (uint32_t)height;
    fb.height_out = (uint32_t)height;
    fb.pitch = (uint32_t)width;
    vdac_write(&fb);
    vdac_sync(false);
}
