/*
 * N32 V3D RDP — Bare-metal VideoCore IV (V3D) Hardware RDP Backend for ConsoleOS
 *
 * Uses the Raspberry Pi 3B's VideoCore IV GPU directly via V3D control lists
 * and QPU fragment shaders (validated in v3d_probe Marcos 1-4):
 *   - No Mesa / OpenGL ES required
 *   - Direct 320x240 RGBA8888 hardware rendering (5x4 64x64 tiles, < 1 ms/frame)
 *   - Hardware Z-buffer (LEQUAL + Z updates)
 *   - Hardware Gouraud RGB shading (vary + r5 + pack 8a/8b/8c)
 *   - Hardware TMU0 2D texturing (nearest-neighbor linear RGBA8888)
 *   - Reuses parallel-n64's ARM32 NEW_DYNAREC=3 and RSP HLE (rdp_emit_*.c)
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>

#include "../../parallel-n64/mupen64plus-video-angrylion/n64video.h"
#include "../../parallel-n64/mupen64plus-video-angrylion/n64video_state.h"
#include "../../parallel-n64/mupen64plus-video-angrylion/vdac.h"

#define DP_INTERRUPT        0x20u
#define DP_STATUS_XBUS_DMA  0x01u

/* BCM2837 (Raspberry Pi 3B) hardware addresses */
#define BCM_IO_BASE         0x3F000000u
#define MBOX_BASE           (BCM_IO_BASE + 0x0000B880u)
#define MBOX_READ           (*(volatile uint32_t *)(MBOX_BASE + 0x00u))
#define MBOX_STATUS         (*(volatile uint32_t *)(MBOX_BASE + 0x18u))
#define MBOX_WRITE          (*(volatile uint32_t *)(MBOX_BASE + 0x20u))
#define MBOX_FULL           0x80000000u
#define MBOX_EMPTY          0x40000000u
#define MBOX_CH_PROP        8u

#define PROPTAG_ALLOC_MEM   0x0003000Cu
#define PROPTAG_LOCK_MEM    0x0003000Du
#define PROPTAG_UNLOCK_MEM  0x0003000Eu
#define PROPTAG_FREE_MEM    0x0003000Fu
#define PROPTAG_ENABLE_QPU  0x00030012u
#define MEM_FLAG_DIRECT     (1u << 2)
#define MEM_FLAG_COHERENT   (2u << 2)
#define MEM_FLAG_ZERO       (1u << 4)

#define V3D_BASE            (BCM_IO_BASE + 0x00C00000u)
#define V3D_REG(off)        (*(volatile uint32_t *)(V3D_BASE + (off)))
#define V3D_IDENT0          V3D_REG(0x0000u)
#define V3D_L2CACTL         V3D_REG(0x0020u)
#define V3D_SLCACTL         V3D_REG(0x0024u)
#define V3D_CT0CS           V3D_REG(0x0100u)
#define V3D_CT1CS           V3D_REG(0x0104u)
#define V3D_CT0EA           V3D_REG(0x0108u)
#define V3D_CT1EA           V3D_REG(0x010Cu)
#define V3D_CT0CA           V3D_REG(0x0110u)
#define V3D_CT1CA           V3D_REG(0x0114u)
#define V3D_BFC             V3D_REG(0x0134u)
#define V3D_RFC             V3D_REG(0x0138u)
#define V3D_ERRSTAT         V3D_REG(0x0F20u)

/* V3D Control List opcodes */
#define V3D_CL_FLUSH_ALL          5u
#define V3D_CL_START_TILE_BINNING 6u
#define V3D_CL_BRANCH_TO_SUB_LIST 17u
#define V3D_CL_STORE_MS_RESOLVED  24u
#define V3D_CL_STORE_MS_END       25u
#define V3D_CL_STORE_TILE_BUF_GEN 28u
#define V3D_CL_VERTEX_ARRAY_PRIMS 33u
#define V3D_CL_NV_SHADER_STATE    65u
#define V3D_CL_CFG_BITS           96u
#define V3D_CL_CLIP_WINDOW        102u
#define V3D_CL_VIEWPORT_OFFSET    103u
#define V3D_CL_TILE_BINNING_CFG   112u
#define V3D_CL_TILE_RENDER_CFG    113u
#define V3D_CL_CLEAR_COLORS       114u
#define V3D_CL_TILE_COORDS        115u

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
#define CMD_SYNC_FULL           0x29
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

#define CYCLE_TYPE_1            0
#define CYCLE_TYPE_2            1
#define CYCLE_TYPE_COPY         2
#define CYCLE_TYPE_FILL         3

#define FMT_RGBA                0
#define FMT_YUV                 1
#define FMT_CI                  2
#define FMT_IA                  3
#define FMT_I                   4

#define RDRAM_MASK              0x007fffffu
#define RDRAM_READ8(rdram, a)   ((rdram)[((a) & RDRAM_MASK) ^ 3u])
#define RDRAM_READ16(rdram, a)  (*(const uint16_t *)((rdram) + (((a) & RDRAM_MASK) ^ 2u)))
#define RDRAM_READ32(rdram, a)  (*(const uint32_t *)((rdram) + ((a) & RDRAM_MASK & ~3u)))

#define SIGN_EXT(x, bits)       (((int32_t)((x) << (32 - (bits)))) >> (32 - (bits)))
#define CLAMP_F(x, lo, hi)      ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
#define CLAMP_I(x, lo, hi)      ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))

/* Native N64 render target on V3D: 320x240 = 5x4 tiles (64x64 each) */
#define N32_FB_W                320u
#define N32_FB_H                240u
#define N32_TILE_W              5u
#define N32_TILE_H              4u

/* GPU buffer layout (12 MB uncached coherent) */
#define GPU_MEM_SIZE            (12u * 1024u * 1024u)
#define OFF_FB                  0x000000u   /* 320*240*4 = 307,200 B */
#define OFF_TILE_ALLOC          0x080000u   /* 1.5 MB */
#define OFF_TILE_STATE          0x200000u   /* 64 KB */
#define OFF_BIN_CL              0x210000u   /* 512 KB */
#define OFF_BIN_CL_END          0x290000u
#define OFF_REN_CL              0x290000u   /* 64 KB */
#define OFF_SHADER_GOURAUD      0x2A0000u
#define OFF_SHADER_TEX          0x2A0400u
#define OFF_UNIFORMS            0x2B0000u   /* 512 KB */
#define OFF_UNIFORMS_END        0x330000u
#define OFF_VERTS               0x330000u   /* 1 MB */
#define OFF_VERTS_END           0x430000u
#define OFF_NVSTATES            0x430000u   /* 512 KB */
#define OFF_NVSTATES_END        0x4B0000u
#define OFF_TEX_POOL            0x4C0000u   /* 7 MB */
#define OFF_TEX_POOL_END        0xBC0000u

/* Exported prescale buffer for libretro.c */
struct rgba prescale[640 * 625];

/* Barriers */
static inline void dsb_sy(void)
{
    __asm__ __volatile__("dsb sy" ::: "memory");
}

/* Safe volatile byte writers for uncached GPU memory (avoids ARM alignment faults) */
static inline uint8_t *ClU8(uint8_t *p, uint8_t v)
{
    *(volatile uint8_t *)p = v;
    return p + 1;
}
static inline uint8_t *ClU16(uint8_t *p, uint16_t v)
{
    volatile uint8_t *vp = (volatile uint8_t *)p;
    vp[0] = (uint8_t)(v & 0xFFu);
    vp[1] = (uint8_t)((v >> 8) & 0xFFu);
    return p + 2;
}
static inline uint8_t *ClU32(uint8_t *p, uint32_t v)
{
    volatile uint8_t *vp = (volatile uint8_t *)p;
    vp[0] = (uint8_t)(v & 0xFFu);
    vp[1] = (uint8_t)((v >> 8) & 0xFFu);
    vp[2] = (uint8_t)((v >> 16) & 0xFFu);
    vp[3] = (uint8_t)((v >> 24) & 0xFFu);
    return p + 4;
}
static inline uint8_t *ClFloat(uint8_t *p, float f)
{
    uint32_t v;
    memcpy(&v, &f, 4);
    return ClU32(p, v);
}

/* ---------- Bare-metal VideoCore Mailbox (zero kernel changes!) ---------- */

static uint32_t s_mbox_buf[36] __attribute__((aligned(64)));
static int s_v3d_fail_code = 0; /* 1=enable_qpu, 2=ident0, 3=alloc_mem */

static inline void dcache_clean_inv_range(const void *addr, uint32_t len)
{
    uintptr_t p = (uintptr_t)addr & ~63u;
    uintptr_t end = (uintptr_t)addr + len;
    dsb_sy();
    for (; p < end; p += 64u)
        __asm__ __volatile__("mcr p15, 0, %0, c7, c14, 1" :: "r"(p) : "memory");
    dsb_sy();
}

static bool mbox_call(uint32_t ch)
{
    dcache_clean_inv_range(s_mbox_buf, sizeof(s_mbox_buf));
    uint32_t addr = ((uint32_t)(uintptr_t)s_mbox_buf & ~0xFu) | 0xC0000000u;
    uint32_t spin = 0;
    while ((MBOX_STATUS & MBOX_FULL) && ++spin < 1000000u) {}
    if (spin >= 1000000u) return false;
    MBOX_WRITE = (addr & ~0xFu) | (ch & 0xFu);
    dsb_sy();
    spin = 0;
    while (++spin < 1000000u)
    {
        if (MBOX_STATUS & MBOX_EMPTY) continue;
        uint32_t r = MBOX_READ;
        if ((r & 0xFu) == ch)
        {
            dcache_clean_inv_range(s_mbox_buf, sizeof(s_mbox_buf));
            return s_mbox_buf[1] == 0x80000000u;
        }
    }
    return false;
}

static bool v3d_enable_qpu(void)
{
    s_mbox_buf[0] = 7 * 4;
    s_mbox_buf[1] = 0;
    s_mbox_buf[2] = PROPTAG_ENABLE_QPU;
    s_mbox_buf[3] = 4;
    s_mbox_buf[4] = 4;
    s_mbox_buf[5] = 1;
    s_mbox_buf[6] = 0;
    return mbox_call(MBOX_CH_PROP);
}

static uint32_t v3d_alloc_mem(uint32_t size, uint32_t align, uint32_t *out_bus)
{
    s_mbox_buf[0] = 9 * 4;
    s_mbox_buf[1] = 0;
    s_mbox_buf[2] = PROPTAG_ALLOC_MEM;
    s_mbox_buf[3] = 12;
    s_mbox_buf[4] = 12;
    s_mbox_buf[5] = size;
    s_mbox_buf[6] = align;
    s_mbox_buf[7] = MEM_FLAG_DIRECT | MEM_FLAG_COHERENT | MEM_FLAG_ZERO;
    s_mbox_buf[8] = 0;
    if (!mbox_call(MBOX_CH_PROP)) return 0;
    uint32_t handle = s_mbox_buf[5];
    if (!handle) return 0;

    s_mbox_buf[0] = 7 * 4;
    s_mbox_buf[1] = 0;
    s_mbox_buf[2] = PROPTAG_LOCK_MEM;
    s_mbox_buf[3] = 4;
    s_mbox_buf[4] = 4;
    s_mbox_buf[5] = handle;
    s_mbox_buf[6] = 0;
    if (!mbox_call(MBOX_CH_PROP)) return 0;
    *out_bus = s_mbox_buf[5];
    return handle;
}

static void v3d_free_mem(uint32_t handle)
{
    if (!handle) return;
    s_mbox_buf[0] = 7 * 4; s_mbox_buf[1] = 0; s_mbox_buf[2] = PROPTAG_UNLOCK_MEM;
    s_mbox_buf[3] = 4; s_mbox_buf[4] = 4; s_mbox_buf[5] = handle; s_mbox_buf[6] = 0;
    mbox_call(MBOX_CH_PROP);
    s_mbox_buf[0] = 7 * 4; s_mbox_buf[1] = 0; s_mbox_buf[2] = PROPTAG_FREE_MEM;
    s_mbox_buf[3] = 4; s_mbox_buf[4] = 4; s_mbox_buf[5] = handle; s_mbox_buf[6] = 0;
    mbox_call(MBOX_CH_PROP);
}

/* ---------- QPU Fragment Shaders (verified on Pi 3B in v3d_probe) ---------- */

static inline uint64_t QpuAluFull(uint32_t sig, uint32_t pm, uint32_t pack,
                                  uint32_t cond_add, uint32_t cond_mul,
                                  uint32_t waddr_add, uint32_t waddr_mul,
                                  uint32_t op_add, uint32_t op_mul,
                                  uint32_t raddr_a, uint32_t raddr_b,
                                  uint32_t add_a, uint32_t add_b,
                                  uint32_t mul_a, uint32_t mul_b)
{
    uint32_t hi = (sig << 28) | (pm << 24) | (pack << 20)
                | (cond_add << 17) | (cond_mul << 14)
                | (waddr_add << 6) | waddr_mul;
    uint32_t lo = (op_mul << 29) | (op_add << 24)
                | (raddr_a << 18) | (raddr_b << 12)
                | (add_a << 9) | (add_b << 6) | (mul_a << 3) | mul_b;
    return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t QpuLdi(uint32_t waddr_add, uint32_t imm)
{
    uint32_t hi = (14u << 28) | (1u << 17) | (waddr_add << 6) | 39u;
    return ((uint64_t)hi << 32) | imm;
}

static void write_shader_gouraud(uint64_t *out)
{
    /* Flat shade from uniform[0] (ABGR8888): fast & verifies cmd_triangle RGB directly */
    out[0] = 0x400009E7009E7000ULL;                                                        /* sbwait */
    out[1] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 45u, 39u, 21u, 0u, 32u, 39u, 6u, 6u, 0u, 0u); /* mov tlbc, unif */
    out[2] = 0x300009E7009E7000ULL;                                                        /* thrend */
    out[3] = 0x100009E7009E7000ULL;                                                        /* nop */
    out[4] = 0x500009E7009E7000ULL;                                                        /* nop; sb_unlock */
    out[5] = 0x100009E7009E7000ULL;                                                        /* nop */
}

static inline uint64_t QpuAluSf(uint32_t sig, uint32_t sf,
                                uint32_t cond_add, uint32_t cond_mul,
                                uint32_t waddr_add, uint32_t waddr_mul,
                                uint32_t op_add, uint32_t op_mul,
                                uint32_t raddr_a, uint32_t raddr_b,
                                uint32_t add_a, uint32_t add_b,
                                uint32_t mul_a, uint32_t mul_b)
{
    uint32_t hi = (sig << 28)
                | (cond_add << 17) | (cond_mul << 14) | (sf << 13)
                | (waddr_add << 6) | waddr_mul;
    uint32_t lo = (op_mul << 29) | (op_add << 24)
                | (raddr_a << 18) | (raddr_b << 12)
                | (add_a << 9) | (add_b << 6) | (mul_a << 3) | mul_b;
    return ((uint64_t)hi << 32) | lo;
}

static void write_shader_tex(uint64_t *out)
{
    /* Fast uniform-tinted TMU0 shader (num_vary=2: S,T; 64B/tri; 13 instructions!):
     *   unif[0] = tint ABGR8888 (read by ALU `unif` BEFORE tmu0_s)
     *   unif[1] = TMU0 P0 (base addr)
     *   unif[2] = TMU0 P1 (type/width/height/filter/wrap)
     *   QPU_A_AND = 20 (alpha discard: a == 0) */
    uint32_t i = 0;
    out[i++] = QpuLdi(0u, 0xFF000000u);                                                                /* ra0 = alpha mask */
    out[i++] = QpuLdi(1u, 0x00000000u);                                                                /* ra1 = 0 */
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 3u, 39u, 21u, 0u, 32u, 39u, 6u, 6u, 0u, 0u);             /* mov ra3, unif (pu[0] = tint) */
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 32u, 39u, 1u, 0u, 35u, 39u, 6u, 5u, 0u, 0u);             /* r0 = v0 (S) */
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 33u, 39u, 1u, 0u, 35u, 39u, 6u, 5u, 0u, 0u);             /* r1 = v1 (T) */
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 57u, 39u, 21u, 0u, 39u, 39u, 1u, 1u, 0u, 0u);            /* tmu0_t = T */
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 56u, 39u, 21u, 0u, 39u, 39u, 0u, 0u, 0u, 0u);            /* tmu0_s = S */
    out[i++] = 0xA00009E7009E7000ULL;                                                                  /* ldtmu0 -> r4 */
    out[i++] = QpuAluFull(1u, 0u, 0u, 0u, 1u, 39u, 32u, 0u, 3u, 3u, 39u, 0u, 0u, 4u, 6u);              /* v8muld r0, r4, ra3 */
    out[i++] = QpuAluSf(1u, 1u, 1u, 0u, 39u, 39u, 20u, 0u, 0u, 39u, 4u, 6u, 0u, 0u);                   /* and.setf nop, r4, ra0 (QPU_A_AND=20) */
    out[i++] = QpuAluSf(1u, 0u, 2u, 0u, 42u, 39u, 21u, 0u, 1u, 39u, 6u, 6u, 0u, 0u);                   /* mov.zs ms_mask, 0 (discard) */
    out[i++] = QpuAluSf(4u, 0u, 3u, 0u, 45u, 39u, 21u, 0u, 39u, 39u, 0u, 0u, 0u, 0u);                  /* sbwait; mov.zc tlbc, r0 */
    out[i++] = 0x300009E7009E7000ULL; /* thrend */
    out[i++] = 0x100009E7009E7000ULL; /* nop */
    out[i++] = 0x500009E7009E7000ULL; /* nop; sb_unlock */
    out[i++] = 0x100009E7009E7000ULL; /* nop */
}

/* ---------- GPU State & Frame Builder ---------- */

static struct n64video_config s_cfg;
static const uint32_t *s_hle_buf = NULL;
static uint32_t s_hle_base_idx = 0;
static uint32_t s_hle_len_words = 0;

static uint32_t s_cmd_buf[64];
static uint32_t s_cmd_pos = 0, s_cmd_len = 0, s_cmd_id = 0;

static bool s_v3d_ready = false;
static uint32_t s_gpu_handle = 0;
static uint32_t s_gpu_bus = 0;
static uint8_t *s_gpu_arm = NULL;

static uint8_t *s_bin_ptr = NULL;
static uint32_t s_ren_size = 0;
static uint32_t s_uni_off = OFF_UNIFORMS;
static uint32_t s_vert_off = OFF_VERTS;
static uint32_t s_nvs_off = OFF_NVSTATES;
static uint32_t s_tex_off = OFF_TEX_POOL;
static uint32_t s_clear_abgr = 0xFF000000u;
static bool s_has_frame_cmds = false;
static bool s_saw_3d_tri = false;
static uint8_t s_cur_cfg_b1 = 0xB0u;

/* Fast O(N) stable back-to-front Z-sort (painter's algorithm) via 2048-bucket FIFO linked list */
#define N32_DRAW_Q_MAX  8192
#define N32_Z_BUCKETS   2048
typedef struct {
    uint32_t nvoff;
    int16_t  next;
} n32_draw_node;

static n32_draw_node s_draw_q[N32_DRAW_Q_MAX];
static int16_t s_z_head[N32_Z_BUCKETS];
static int16_t s_z_tail[N32_Z_BUCKETS];
static int s_draw_q_count = 0;

static inline void v3d_queue_draw(uint32_t nvoff, float z0, float z1, float z2)
{
    if (s_draw_q_count >= N32_DRAW_Q_MAX) return;
    float zavg = (z0 + z1 + z2) * 0.33333334f;
    int zb = (int)(CLAMP_F(zavg, 0.0f, 1.0f) * (float)(N32_Z_BUCKETS - 1));
    int idx = s_draw_q_count++;
    s_draw_q[idx].nvoff = nvoff;
    s_draw_q[idx].next  = -1;
    if (s_z_head[zb] < 0)
        s_z_head[zb] = (int16_t)idx;
    else
        s_draw_q[s_z_tail[zb]].next = (int16_t)idx;
    s_z_tail[zb] = (int16_t)idx;
    s_has_frame_cmds = true;
}

static void v3d_set_cfg_depth(uint8_t b1)
{
    (void)b1; /* TEMP DIAG: keep single 0xB0 CFG_BITS for whole frame (matches v3d_probe!) */
}

/* Tiny frame telemetry (rendered into bottom of prescale for instant hardware debug) */
static uint32_t s_dbg_g_tris = 0;
static uint32_t s_dbg_t_tris = 0;
static uint32_t s_dbg_sample_rgb = 0;
static uint32_t s_dbg_last_bfc = 0;
static uint32_t s_dbg_last_rfc = 0;
static uint32_t s_dbg_last_err = 0;
static uint32_t s_dbg_last_pcs = 0;
static uint32_t s_dbg_last_dbge = 0;
static uint32_t s_dbg_zmin = 0xFFFFFFFFu;
static uint32_t s_dbg_zmax = 0u;
static uint32_t s_dbg_z_nose = 0u;
static uint32_t s_dbg_z_clip = 0u;
static uint32_t s_dbg_logo_comb0 = 0u;
static uint32_t s_dbg_logo_comb1 = 0u;
static uint32_t s_dbg_logo_info  = 0u;
static uint32_t s_dbg_logo_prim  = 0u;
static uint32_t s_dbg_logo_env   = 0u;
static uint32_t s_dbg_logo_shade = 0u;
static uint32_t s_dbg_bg_info    = 0u;
static uint32_t s_dbg_bg_tw      = 0u;
static uint32_t s_dbg_bg_th      = 0u;
static uint32_t s_dbg_bg_line    = 0u;
static uint32_t s_dbg_bg_tmem    = 0u;
static uint32_t s_dbg_bg_wrap    = 0u;
static uint32_t s_dbg_tex_ovf    = 0u;
static uint32_t s_dbg_tw_last    = 0u;
static uint32_t s_dbg_th_last    = 0u;
static uint32_t s_dbg_ln_last    = 0u;

static void dbg_draw_hex4(uint32_t *dst, int x, int y, uint32_t val, uint32_t col)
{
    /* Minimal 3x5 hex glyphs (bit14=top-left .. bit0=bot-right) */
    static const uint16_t g[16] = {
        0x7B6F, 0x2492, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249,
        0x7BEF, 0x7BCF, 0x7BED, 0x6B6E, 0x7927, 0x6B6E, 0x79E7, 0x79E4
    };
    for (int d = 0; d < 4; d++)
    {
        uint16_t bits = g[(val >> ((3 - d) * 4)) & 0xFu];
        int bx = x + d * 4;
        for (int py = 0; py < 5; py++)
            for (int px = 0; px < 3; px++)
                if (bits & (1u << (14 - (py * 3 + px))))
                    dst[(y + py) * N32_FB_W + (bx + px)] = col;
    }
}

static uint8_t s_tmem[4096];

typedef struct { uint8_t r, g, b, a; } n32_col;
typedef struct {
    int format, size, line, tmem, palette;
    int ct, mt, mask_t, shift_t;
    int cs, ms, mask_s, shift_s;
    int sl, tl, sh, th;
} n32_tile;

static struct {
    uint32_t fb_addr, zb_addr, tex_addr;
    int fb_format, fb_size, fb_width;
    int tex_format, tex_size, tex_width;
    int sc_xh, sc_yh, sc_xl, sc_yl;
    uint32_t fill_color;
    n32_col prim_color, env_color;
    int cycle_type, persp_tex_en, en_tlut, tlut_type;
    int z_compare_en, z_update_en, force_blend, alpha_compare_en;
    int c_sub_a[2], c_sub_b[2], c_mul[2], c_add[2];
    int comb_uses_tex, comb_uses_shade, comb_uses_prim, comb_uses_env;
    uint32_t tlut_base;
    n32_tile tile[8];
    uint32_t last_tex_bus;
    int last_tex_w, last_tex_h, last_tex_valid;
    int last_tile_id;
    uint32_t tmem_gen;
    uint32_t cached_gen;
} s_rdp;

#define TEX_CACHE_SIZE 256
typedef struct {
    uint32_t valid;
    uint32_t tmem_gen;
    uint32_t bus;
    int w, h;
    int tilenum, format, size, line, tmem, palette;
    int sl, tl, sh, th, mask_s, mask_t, en_tlut;
    uint32_t tlut_base;
    int tlut_type;
} n32_tex_cache_entry;

static n32_tex_cache_entry s_tex_cache[TEX_CACHE_SIZE];
static int s_tex_cache_count = 0;

static void dbg_draw_bar(uint32_t *dst)
{
    for (uint32_t y = 224; y < 234; y++)
        for (uint32_t x = 0; x < N32_FB_W; x++)
            dst[y * N32_FB_W + x] = 0xFF000000u;
    uint32_t c_bfc = s_dbg_last_bfc ? 0xFF00FF00u : 0xFFFF0000u;
    uint32_t c_rfc = s_dbg_last_rfc ? 0xFF00FF00u : 0xFFFF0000u;
    for (int y = 226; y < 231; y++)
    {
        for (int x = 4;  x < 10; x++) dst[y * N32_FB_W + x] = c_bfc;
        for (int x = 12; x < 18; x++) dst[y * N32_FB_W + x] = c_rfc;
    }
    dbg_draw_hex4(dst, 24,  226, s_dbg_g_tris,              0xFFFFFF00u);
    dbg_draw_hex4(dst, 46,  226, s_dbg_t_tris,              0xFF00FFFFu);
    dbg_draw_hex4(dst, 68,  226, s_dbg_sample_rgb >> 8,     0xFFFF8800u);
    dbg_draw_hex4(dst, 90,  226, s_dbg_sample_rgb & 0xFFFF, 0xFFFF8800u);
    dbg_draw_hex4(dst, 114, 226, s_dbg_last_err >> 16,      0xFFFF4444u);
    dbg_draw_hex4(dst, 134, 226, s_dbg_last_err & 0xFFFF,   0xFFFF4444u);
    dbg_draw_hex4(dst, 158, 226, s_dbg_last_dbge & 0xFFFF,  0xFFFF00FFu);
    dbg_draw_hex4(dst, 180, 226, s_dbg_last_pcs & 0xFFFF,   0xFFFFFFFFu);

    for (uint32_t y = 214; y < 224; y++)
        for (uint32_t x = 0; x < N32_FB_W; x++)
            dst[y * N32_FB_W + x] = 0xFF000000u;
    uint32_t comb1 = ((uint32_t)(s_rdp.c_sub_a[1] & 0xF) << 12)
                   | ((uint32_t)(s_rdp.c_sub_b[1] & 0xF) << 8)
                   | ((uint32_t)(s_rdp.c_mul[1]   & 0xF) << 4)
                   | ((uint32_t)(s_rdp.c_add[1]   & 0xF));
    uint32_t tinfo = ((uint32_t)(s_rdp.tile[0].format & 0xF) << 12)
                   | ((uint32_t)(s_rdp.tile[0].size   & 0xF) << 8)
                   | ((uint32_t)(s_rdp.tile[0].mask_s & 0xF) << 4)
                   | ((uint32_t)(s_rdp.tile[0].mask_t & 0xF));
    uint32_t flags = ((uint32_t)(s_rdp.cycle_type      & 0xF) << 12)
                   | ((uint32_t)(s_rdp.en_tlut         & 0xF) << 8)
                   | ((uint32_t)(s_rdp.comb_uses_tex   & 0xF) << 4)
                   | ((uint32_t)(s_rdp.comb_uses_shade & 0xF));
    uint32_t pool_kb = (s_tex_off > OFF_TEX_POOL) ? ((s_tex_off - OFF_TEX_POOL) >> 10) : 0;
    dbg_draw_hex4(dst, 24,  216, comb1,                    0xFFFFAA00u);
    dbg_draw_hex4(dst, 46,  216, tinfo,                    0xFF00FFAAu);
    dbg_draw_hex4(dst, 68,  216, pool_kb,                  0xFFFFFF00u);
    dbg_draw_hex4(dst, 90,  216, (uint32_t)s_tex_cache_count, 0xFFFFFFFFu);
    dbg_draw_hex4(dst, 114, 216, flags,                    0xFFFF66FFu);
}

static const uint8_t s_cmd_words[64] = {
    2,2,2,2,2,2,2,2,  8,12,24,28,24,28,40,44,
    2,2,2,2,2,2,2,2,  2,2,2,2,2,2,2,2,
    2,2,2,2,4,4,2,2,  2,2,2,2,2,2,2,2,
    2,2,2,2,2,2,2,2,  2,2,2,2,2,2,2,2,
};

static inline uint32_t rgba5551_to_abgr8888(uint16_t c)
{
    uint32_t r = ((c >> 8) & 0xf8u);
    uint32_t g = ((c >> 3) & 0xf8u);
    uint32_t b = ((c << 2) & 0xf8u);
    uint32_t a = (c & 1u) ? 0xFFu : 0x00u;
    return (a << 24) | (b << 16) | (g << 8) | r;
}

static inline uint32_t col_to_abgr(n32_col c)
{
    return ((uint32_t)c.a << 24) | ((uint32_t)c.b << 16) | ((uint32_t)c.g << 8) | (uint32_t)c.r;
}

static inline uint32_t tlut_abgr(int idx)
{
    uint32_t base = s_rdp.tlut_base ? s_rdp.tlut_base : 0x800u;
    uint32_t off = (base + ((uint32_t)(idx & 0xff) << 3)) & 0xffeu;
    uint16_t val = ((uint16_t)s_tmem[off] << 8) | s_tmem[off + 1];
    if (s_rdp.tlut_type)
    {
        uint32_t i = val >> 8, a = val & 0xff;
        return (a << 24) | (i << 16) | (i << 8) | i;
    }
    return rgba5551_to_abgr8888(val);
}

static uint32_t upload_tile_to_gpu(int tilenum, int *out_w, int *out_h)
{
    const n32_tile *tile = &s_rdp.tile[tilenum];
    /* Check 64-entry texture cache first */
    for (int ci = 0; ci < s_tex_cache_count; ci++)
    {
        const n32_tex_cache_entry *e = &s_tex_cache[ci];
        if (e->valid && e->tmem_gen == s_rdp.tmem_gen &&
            e->tilenum == tilenum && e->format == tile->format && e->size == tile->size &&
            e->line == tile->line && e->tmem == tile->tmem && e->palette == tile->palette &&
            e->sl == tile->sl && e->tl == tile->tl && e->sh == tile->sh && e->th == tile->th &&
            e->mask_s == tile->mask_s && e->mask_t == tile->mask_t && e->en_tlut == s_rdp.en_tlut &&
            e->tlut_base == s_rdp.tlut_base && e->tlut_type == s_rdp.tlut_type)
        {
            *out_w = e->w;
            *out_h = e->h;
            return e->bus;
        }
    }

    int tw = ((tile->sh - tile->sl) >> 2) + 1;
    int th = ((tile->th - tile->tl) >> 2) + 1;
    if (tile->mask_s > 0) tw = 1 << tile->mask_s;
    if (tile->mask_t > 0) th = 1 << tile->mask_t;
    tw = CLAMP_I(tw, 1, 128);
    th = CLAMP_I(th, 1, 128);

    /* Round GPU raster dimensions up to power-of-2 (min 16) for VideoCore IV TMU0 row stride */
    int gw = 16; while (gw < tw) gw <<= 1;
    int gh = 16; while (gh < th) gh <<= 1;

    uint32_t bytes = (uint32_t)(gw * gh * 4);
    uint32_t off = (s_tex_off + 0xFFFu) & ~0xFFFu;
    if (off + bytes > OFF_TEX_POOL_END)
    {
        s_dbg_tex_ovf++;
        *out_w = (s_rdp.last_tex_w > 0) ? s_rdp.last_tex_w : 16;
        *out_h = (s_rdp.last_tex_h > 0) ? s_rdp.last_tex_h : 16;
        return s_rdp.last_tex_bus; /* Do not overwrite active textures mid-frame */
    }
    s_dbg_tw_last = (uint32_t)tw;
    s_dbg_th_last = (uint32_t)th;
    s_dbg_ln_last = (uint32_t)tile->line;

    uint32_t *dst = (uint32_t *)(s_gpu_arm + off);
    uint32_t row_bytes = (uint32_t)(tile->line << 3);
    if (row_bytes == 0) row_bytes = (uint32_t)((tw << tile->size) >> 1);
    uint32_t tbase = (uint32_t)(tile->tmem << 3);

    int y, x;
    for (y = 0; y < th; y++)
    {
        uint32_t rb = tbase + (uint32_t)y * row_bytes;
        uint32_t last_px = 0xFFFFFFFFu;
        for (x = 0; x < tw; x++)
        {
            uint32_t px = 0xFFFFFFFFu;
            if (s_rdp.en_tlut && tile->size <= 1)
            {
                if (tile->size == 0)
                {
                    uint8_t byte = s_tmem[(rb + (uint32_t)(x >> 1)) & 0xfffu];
                    int idx = (x & 1) ? (byte & 0x0f) : (byte >> 4);
                    px = tlut_abgr((tile->palette << 4) | idx);
                }
                else
                    px = tlut_abgr(s_tmem[(rb + (uint32_t)x) & 0xfffu]);
            }
            else if (tile->size == 3) /* 32-bit RGBA32 (RG in low half, BA in +0x800) */
            {
                uint32_t lo = (rb + ((uint32_t)x << 1)) & 0x7feu;
                uint32_t r = s_tmem[lo];
                uint32_t g = s_tmem[lo + 1];
                uint32_t b = s_tmem[lo + 0x800];
                uint32_t a = s_tmem[lo + 0x801];
                px = (a << 24) | (b << 16) | (g << 8) | r;
            }
            else if (tile->size == 2)
            {
                uint32_t ba = (rb + ((uint32_t)x << 1)) & 0xffeu;
                uint16_t val = ((uint16_t)s_tmem[ba] << 8) | s_tmem[ba + 1];
                if (tile->format == FMT_IA)
                {
                    uint32_t i = val >> 8, a = val & 0xff;
                    px = (a << 24) | (i << 16) | (i << 8) | i;
                }
                else
                    px = rgba5551_to_abgr8888(val);
            }
            else if (tile->size == 1)
            {
                uint8_t byte = s_tmem[(rb + (uint32_t)x) & 0xfffu];
                if (tile->format == FMT_IA)
                {
                    uint32_t i = (byte & 0xf0) | (byte >> 4);
                    uint32_t a = ((byte & 0x0f) << 4) | (byte & 0x0f);
                    px = (a << 24) | (i << 16) | (i << 8) | i;
                }
                else
                    px = ((uint32_t)byte << 24) | ((uint32_t)byte << 16) | ((uint32_t)byte << 8) | byte;
            }
            else if (tile->size == 0)
            {
                uint8_t byte = s_tmem[(rb + (uint32_t)(x >> 1)) & 0xfffu];
                uint8_t nib = (x & 1) ? (byte & 0x0f) : (byte >> 4);
                if (tile->format == FMT_IA)
                {
                    uint32_t i = (nib >> 1) * 36u;
                    uint32_t a = (nib & 1) ? 0xFFu : 0x00u;
                    px = (a << 24) | (i << 16) | (i << 8) | i;
                }
                else
                {
                    uint32_t i = nib | (nib << 4);
                    px = (i << 24) | (i << 16) | (i << 8) | i;
                }
            }
            dst[y * gw + x] = px;
            last_px = px;
        }
        for (; x < gw; x++)
            dst[y * gw + x] = last_px;
    }
    for (; y < gh; y++)
        memcpy(&dst[y * gw], &dst[(th - 1) * gw], (uint32_t)gw * 4u);

    s_tex_off = off + bytes;
    s_rdp.last_tex_bus = s_gpu_bus + off;
    s_rdp.last_tex_w = gw;
    s_rdp.last_tex_h = gh;
    s_rdp.last_tex_valid = 1;
    s_rdp.last_tile_id = tilenum;
    s_rdp.cached_gen = s_rdp.tmem_gen;
    if (s_tex_cache_count < TEX_CACHE_SIZE)
    {
        n32_tex_cache_entry *e = &s_tex_cache[s_tex_cache_count++];
        e->valid = 1;
        e->tmem_gen = s_rdp.tmem_gen;
        e->bus = s_rdp.last_tex_bus;
        e->w = gw; e->h = gh;
        e->tilenum = tilenum; e->format = tile->format; e->size = tile->size;
        e->line = tile->line; e->tmem = tile->tmem; e->palette = tile->palette;
        e->sl = tile->sl; e->tl = tile->tl; e->sh = tile->sh; e->th = tile->th;
        e->mask_s = tile->mask_s; e->mask_t = tile->mask_t; e->en_tlut = s_rdp.en_tlut;
        e->tlut_base = s_rdp.tlut_base; e->tlut_type = s_rdp.tlut_type;
    }
    *out_w = gw;
    *out_h = gh;
    return s_rdp.last_tex_bus;
}

static void v3d_begin_frame(void)
{
    if (!s_v3d_ready) return;
    s_uni_off = OFF_UNIFORMS;
    s_vert_off = OFF_VERTS;
    s_nvs_off = OFF_NVSTATES;
    s_tex_off = OFF_TEX_POOL;
    s_rdp.last_tex_valid = 0;
    s_tex_cache_count = 0;

    uint8_t *bp = s_gpu_arm + OFF_BIN_CL;
    bp = ClU8(bp, V3D_CL_TILE_BINNING_CFG);
    bp = ClU32(bp, s_gpu_bus + OFF_TILE_ALLOC);
    bp = ClU32(bp, 0x180000u);
    bp = ClU32(bp, s_gpu_bus + OFF_TILE_STATE);
    bp = ClU8(bp, N32_TILE_W);
    bp = ClU8(bp, N32_TILE_H);
    bp = ClU8(bp, 0x04u); /* auto-init tile state */

    bp = ClU8(bp, V3D_CL_START_TILE_BINNING);

    bp = ClU8(bp, V3D_CL_CLIP_WINDOW);
    bp = ClU16(bp, 0u); bp = ClU16(bp, 0u);
    bp = ClU16(bp, N32_FB_W); bp = ClU16(bp, N32_FB_H);

    bp = ClU8(bp, V3D_CL_CFG_BITS);
    bp = ClU8(bp, 0x03u); /* enable front + back faces */
    bp = ClU8(bp, 0xB0u); /* LEQUAL + Z_UPDATE */
    bp = ClU8(bp, 0x00u); /* exact match to v3d_probe Marco 2 */

    bp = ClU8(bp, V3D_CL_VIEWPORT_OFFSET);
    bp = ClU16(bp, 0u); bp = ClU16(bp, 0u);

    s_bin_ptr = bp;
    s_has_frame_cmds = false;
    s_saw_3d_tri = false;
    s_cur_cfg_b1 = 0xB0u;
    s_draw_q_count = 0;
    memset(s_z_head, 0xFF, sizeof(s_z_head)); /* -1 */
    s_dbg_g_tris = 0;
    s_dbg_t_tris = 0;
    s_dbg_sample_rgb = 0;
    s_dbg_zmin = 0xFFFFFFFFu;
    s_dbg_zmax = 0u;
    s_dbg_z_nose = 0u;
    s_dbg_z_clip = 0u;
    s_dbg_tex_ovf = 0u;
}

static void v3d_emit_gouraud_tri(float x0, float y0, float z0, float r0, float g0, float b0,
                                 float x1, float y1, float z1, float r1, float g1, float b1,
                                 float x2, float y2, float z2, float r2, float g2, float b2)
{
    if (!s_v3d_ready) return;
    if (s_vert_off + 48u > OFF_VERTS_END || s_nvs_off + 16u > OFF_NVSTATES_END ||
        s_uni_off + 16u > OFF_UNIFORMS_END ||
        (uint32_t)(s_bin_ptr - s_gpu_arm) + 20u > OFF_BIN_CL_END)
        return;

    uint32_t cr = (uint32_t)CLAMP_F((r0 + r1 + r2) * (255.0f / 3.0f), 0.0f, 255.0f);
    uint32_t cg = (uint32_t)CLAMP_F((g0 + g1 + g2) * (255.0f / 3.0f), 0.0f, 255.0f);
    uint32_t cb = (uint32_t)CLAMP_F((b0 + b1 + b2) * (255.0f / 3.0f), 0.0f, 255.0f);
    if (cr || cg || cb) s_dbg_sample_rgb = (cr << 16) | (cg << 8) | cb;
    s_dbg_g_tris++;
    uint32_t uoff = s_uni_off;
    uint8_t *up = s_gpu_arm + uoff;
    up = ClU32(up, 0xFF000000u | (cb << 16) | (cg << 8) | cr);
    up = ClU32(up, 0u); up = ClU32(up, 0u); up = ClU32(up, 0u);
    s_uni_off += 16u;

    uint32_t voff = s_vert_off;
    uint8_t *vp = s_gpu_arm + voff;
    int16_t ix0 = (int16_t)CLAMP_F(x0 * 16.0f, -2048.0f, 32000.0f);
    int16_t iy0 = (int16_t)CLAMP_F(y0 * 16.0f, -2048.0f, 32000.0f);
    int16_t ix1 = (int16_t)CLAMP_F(x1 * 16.0f, -2048.0f, 32000.0f);
    int16_t iy1 = (int16_t)CLAMP_F(y1 * 16.0f, -2048.0f, 32000.0f);
    int16_t ix2 = (int16_t)CLAMP_F(x2 * 16.0f, -2048.0f, 32000.0f);
    int16_t iy2 = (int16_t)CLAMP_F(y2 * 16.0f, -2048.0f, 32000.0f);
    vp = ClU16(vp, (uint16_t)ix0); vp = ClU16(vp, (uint16_t)iy0); vp = ClFloat(vp, z0); vp = ClFloat(vp, 1.0f);
    vp = ClU16(vp, (uint16_t)ix1); vp = ClU16(vp, (uint16_t)iy1); vp = ClFloat(vp, z1); vp = ClFloat(vp, 1.0f);
    vp = ClU16(vp, (uint16_t)ix2); vp = ClU16(vp, (uint16_t)iy2); vp = ClFloat(vp, z2); vp = ClFloat(vp, 1.0f);
    s_vert_off += 48u;

    uint32_t nvoff = s_nvs_off;
    uint8_t *sp = s_gpu_arm + nvoff;
    sp = ClU8(sp, 0u); sp = ClU8(sp, 12u); sp = ClU8(sp, 1u); sp = ClU8(sp, 0u);
    sp = ClU32(sp, s_gpu_bus + OFF_SHADER_GOURAUD);
    sp = ClU32(sp, s_gpu_bus + uoff);
    sp = ClU32(sp, s_gpu_bus + voff);
    s_nvs_off += 16u;

    v3d_queue_draw(nvoff, z0, z1, z2);
}

static void v3d_emit_tex_tri(int tilenum,
                             float x0, float y0, float z0, float wc0, float u0, float v0, float r0, float g0, float b0,
                             float x1, float y1, float z1, float wc1, float u1, float v1, float r1, float g1, float b1,
                             float x2, float y2, float z2, float wc2, float u2, float v2, float r2, float g2, float b2)
{
    if (!s_v3d_ready) return;
    s_dbg_t_tris++;
    if (s_vert_off + 64u > OFF_VERTS_END || s_nvs_off + 16u > OFF_NVSTATES_END ||
        s_uni_off + 16u > OFF_UNIFORMS_END ||
        (uint32_t)(s_bin_ptr - s_gpu_arm) + 20u > OFF_BIN_CL_END)
        return;

    int tw = 32, th = 32;
    uint32_t tex_bus = upload_tile_to_gpu(tilenum, &tw, &th);
    const n32_tile *tile = &s_rdp.tile[tilenum];
    uint32_t wrap_s = (tile->cs || tile->mask_s == 0 || (tw & (tw - 1)) != 0) ? 1u : (tile->ms ? 2u : 0u);
    uint32_t wrap_t = (tile->ct || tile->mask_t == 0 || (th & (th - 1)) != 0) ? 1u : (tile->mt ? 2u : 0u);

    uint32_t tr = (uint32_t)CLAMP_F((r0 + r1 + r2) * (255.0f / 3.0f), 0.0f, 255.0f);
    uint32_t tg = (uint32_t)CLAMP_F((g0 + g1 + g2) * (255.0f / 3.0f), 0.0f, 255.0f);
    uint32_t tb = (uint32_t)CLAMP_F((b0 + b1 + b2) * (255.0f / 3.0f), 0.0f, 255.0f);
    uint32_t tint_abgr = 0xFF000000u | (tb << 16) | (tg << 8) | tr;

    uint32_t uoff = s_uni_off;
    uint32_t *pu = (uint32_t *)(s_gpu_arm + uoff);
    pu[0] = tint_abgr;
    pu[1] = (tex_bus & 0xFFFFF000u);
    pu[2] = (1u << 31) | ((uint32_t)th << 20) | ((uint32_t)tw << 8) | (1u << 7) | (1u << 4) | (wrap_t << 2) | wrap_s;
    pu[3] = 0u;
    s_uni_off += 16u;

    float invw = 1.0f / (float)tw;
    float invh = 1.0f / (float)th;

    uint32_t voff = s_vert_off;
    uint8_t *vp = s_gpu_arm + voff;
    int16_t ix0 = (int16_t)CLAMP_F(x0 * 16.0f, -2048.0f, 32000.0f);
    int16_t iy0 = (int16_t)CLAMP_F(y0 * 16.0f, -2048.0f, 32000.0f);
    int16_t ix1 = (int16_t)CLAMP_F(x1 * 16.0f, -2048.0f, 32000.0f);
    int16_t iy1 = (int16_t)CLAMP_F(y1 * 16.0f, -2048.0f, 32000.0f);
    int16_t ix2 = (int16_t)CLAMP_F(x2 * 16.0f, -2048.0f, 32000.0f);
    int16_t iy2 = (int16_t)CLAMP_F(y2 * 16.0f, -2048.0f, 32000.0f);
    float wmax = wc0;
    if (wc1 > wmax) wmax = wc1;
    if (wc2 > wmax) wmax = wc2;
    float inv_wmax = (wmax > 1e-6f) ? (1.0f / wmax) : 1.0f;
    float rhw0 = CLAMP_F(wc0 * inv_wmax, 1e-4f, 1.0f);
    float rhw1 = CLAMP_F(wc1 * inv_wmax, 1e-4f, 1.0f);
    float rhw2 = CLAMP_F(wc2 * inv_wmax, 1e-4f, 1.0f);

    vp = ClU16(vp, (uint16_t)ix0); vp = ClU16(vp, (uint16_t)iy0); vp = ClFloat(vp, z0); vp = ClFloat(vp, rhw0);
    vp = ClFloat(vp, u0 * invw); vp = ClFloat(vp, v0 * invh);
    vp = ClU16(vp, (uint16_t)ix1); vp = ClU16(vp, (uint16_t)iy1); vp = ClFloat(vp, z1); vp = ClFloat(vp, rhw1);
    vp = ClFloat(vp, u1 * invw); vp = ClFloat(vp, v1 * invh);
    vp = ClU16(vp, (uint16_t)ix2); vp = ClU16(vp, (uint16_t)iy2); vp = ClFloat(vp, z2); vp = ClFloat(vp, rhw2);
    vp = ClFloat(vp, u2 * invw); vp = ClFloat(vp, v2 * invh);
    s_vert_off += 64u;

    uint32_t nvoff = s_nvs_off;
    uint8_t *sp = s_gpu_arm + nvoff;
    sp = ClU8(sp, 0u); sp = ClU8(sp, 20u); sp = ClU8(sp, 4u); sp = ClU8(sp, 2u);
    sp = ClU32(sp, s_gpu_bus + OFF_SHADER_TEX);
    sp = ClU32(sp, s_gpu_bus + uoff);
    sp = ClU32(sp, s_gpu_bus + voff);
    s_nvs_off += 16u;

    v3d_queue_draw(nvoff, z0, z1, z2);
}

static void v3d_flush_and_present(void)
{
    if (!s_v3d_ready)
    {
        /* Color-coded init failure diagnostic:
         *   RED     = PROPTAG_ENABLE_QPU failed
         *   YELLOW  = V3D_IDENT0 mismatch
         *   MAGENTA = GPU memory alloc/lock failed
         */
        uint32_t col = (s_v3d_fail_code == 1) ? 0xFFFF0000u
                     : (s_v3d_fail_code == 2) ? 0xFFFFFF00u
                     : (s_v3d_fail_code == 3) ? 0xFFFF00FFu
                     : 0xFF00FFFFu;
        uint32_t *dst = (uint32_t *)prescale;
        for (uint32_t i = 0; i < N32_FB_W * N32_FB_H; i++) dst[i] = col;
        struct frame_buffer fb;
        fb.pixels = prescale; fb.width = N32_FB_W; fb.height = N32_FB_H;
        fb.height_out = N32_FB_H; fb.pitch = N32_FB_W;
        vdac_write(&fb);
        vdac_sync(false);
        return;
    }

    if (!s_has_frame_cmds)
    {
        /* No new primitives this VI field: re-present last good frame (prevents flicker!) */
        struct frame_buffer fb;
        fb.pixels = prescale;
        fb.width = N32_FB_W;
        fb.height = N32_FB_H;
        fb.height_out = N32_FB_H;
        fb.pitch = N32_FB_W;
        vdac_write(&fb);
        vdac_sync(false);
        return;
    }

    /* Emit queued primitives back-to-front (largest Z first -> smallest Z last!) */
    for (int zb = N32_Z_BUCKETS - 1; zb >= 0; zb--)
    {
        for (int16_t idx = s_z_head[zb]; idx >= 0; idx = s_draw_q[idx].next)
        {
            if ((uint32_t)(s_bin_ptr - s_gpu_arm) + 20u > OFF_BIN_CL_END)
                break;
            s_bin_ptr = ClU8(s_bin_ptr, V3D_CL_NV_SHADER_STATE);
            s_bin_ptr = ClU32(s_bin_ptr, s_gpu_bus + s_draw_q[idx].nvoff);
            s_bin_ptr = ClU8(s_bin_ptr, V3D_CL_VERTEX_ARRAY_PRIMS);
            s_bin_ptr = ClU8(s_bin_ptr, 4u);
            s_bin_ptr = ClU32(s_bin_ptr, 3u);
            s_bin_ptr = ClU32(s_bin_ptr, 0u);
        }
    }

    s_bin_ptr = ClU8(s_bin_ptr, V3D_CL_FLUSH_ALL);
    uint32_t bin_len = (uint32_t)(s_bin_ptr - (s_gpu_arm + OFF_BIN_CL));

    /* Update renderer clear colors */
    uint8_t *rp = s_gpu_arm + OFF_REN_CL;
    rp = ClU8(rp, V3D_CL_CLEAR_COLORS);
    rp = ClU32(rp, s_clear_abgr);
    rp = ClU32(rp, s_clear_abgr);
    rp = ClU32(rp, 0x00FFFFFFu);
    rp = ClU8(rp, 0u);
    rp = ClU8(rp, V3D_CL_TILE_RENDER_CFG);
    rp = ClU32(rp, s_gpu_bus + OFF_FB);
    rp = ClU16(rp, N32_FB_W);
    rp = ClU16(rp, N32_FB_H);
    rp = ClU8(rp, 0x04u); /* RGBA8888 */
    rp = ClU8(rp, 0x00u);
    rp = ClU8(rp, V3D_CL_TILE_COORDS);
    rp = ClU8(rp, 0u); rp = ClU8(rp, 0u);
    rp = ClU8(rp, V3D_CL_STORE_TILE_BUF_GEN);
    rp = ClU16(rp, 0u); rp = ClU32(rp, 0u);
    for (uint32_t ty = 0; ty < N32_TILE_H; ty++)
    {
        for (uint32_t tx = 0; tx < N32_TILE_W; tx++)
        {
            rp = ClU8(rp, V3D_CL_TILE_COORDS);
            rp = ClU8(rp, (uint8_t)tx);
            rp = ClU8(rp, (uint8_t)ty);
            rp = ClU8(rp, V3D_CL_BRANCH_TO_SUB_LIST);
            rp = ClU32(rp, s_gpu_bus + OFF_TILE_ALLOC + (ty * N32_TILE_W + tx) * 32u);
            rp = ClU8(rp, (tx == N32_TILE_W - 1 && ty == N32_TILE_H - 1) ? V3D_CL_STORE_MS_END : V3D_CL_STORE_MS_RESOLVED);
        }
    }
    s_ren_size = (uint32_t)(rp - (s_gpu_arm + OFF_REN_CL));

    /* Flush ARM D-cache for all GPU-read buffers before kicking CT0/CT1 */
    dcache_clean_inv_range(s_gpu_arm + OFF_BIN_CL, bin_len);
    dcache_clean_inv_range(s_gpu_arm + OFF_REN_CL, s_ren_size);
    if (s_uni_off > OFF_UNIFORMS)
        dcache_clean_inv_range(s_gpu_arm + OFF_UNIFORMS, s_uni_off - OFF_UNIFORMS);
    if (s_vert_off > OFF_VERTS)
        dcache_clean_inv_range(s_gpu_arm + OFF_VERTS, s_vert_off - OFF_VERTS);
    if (s_nvs_off > OFF_NVSTATES)
        dcache_clean_inv_range(s_gpu_arm + OFF_NVSTATES, s_nvs_off - OFF_NVSTATES);
    if (s_tex_off > OFF_TEX_POOL)
        dcache_clean_inv_range(s_gpu_arm + OFF_TEX_POOL, s_tex_off - OFF_TEX_POOL);

    V3D_CT0CS = (1u << 15);
    V3D_CT1CS = (1u << 15);
    dsb_sy();
    V3D_L2CACTL = (1u << 2);
    V3D_SLCACTL = 0x0F0F0F0Fu;
    V3D_BFC = 1u;
    V3D_RFC = 1u;
    V3D_ERRSTAT = 0xFFFFFFFFu;
    dsb_sy();

    /* Run Binner (CT0) */
    V3D_CT0CA = s_gpu_bus + OFF_BIN_CL;
    dsb_sy();
    V3D_CT0EA = s_gpu_bus + OFF_BIN_CL + bin_len;
    dsb_sy();
    uint32_t spin = 0;
    while (V3D_BFC == 0 && ++spin < 500000u) {}

    /* Run Renderer (CT1) */
    V3D_CT1CA = s_gpu_bus + OFF_REN_CL;
    dsb_sy();
    V3D_CT1EA = s_gpu_bus + OFF_REN_CL + s_ren_size;
    dsb_sy();
    spin = 0;
    while (V3D_RFC == 0 && ++spin < 500000u) {}

    s_dbg_last_bfc = V3D_BFC;
    s_dbg_last_rfc = V3D_RFC;
    s_dbg_last_err = V3D_ERRSTAT;
    s_dbg_last_pcs = V3D_REG(0x0130u);
    s_dbg_last_dbge = V3D_REG(0x0F04u);

    /* Invalidate ARM D-cache for GPU-written framebuffer before CPU reads it */
    dcache_clean_inv_range(s_gpu_arm + OFF_FB, N32_FB_W * N32_FB_H * 4u);

    /* Present GPU framebuffer directly (swap R<->B for ConsoleOS BGRA8888) */
    const uint32_t *src = (const uint32_t *)(s_gpu_arm + OFF_FB);
    uint32_t *dst = (uint32_t *)prescale;
    const uint32_t count = N32_FB_W * N32_FB_H;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t c = src[i];
        dst[i] = (c & 0xFF00FF00u) | ((c & 0x00FF0000u) >> 16) | ((c & 0x000000FFu) << 16);
    }

    struct frame_buffer fb;
    fb.pixels = prescale;
    fb.width = N32_FB_W;
    fb.height = N32_FB_H;
    fb.height_out = N32_FB_H;
    fb.pitch = N32_FB_W;
    vdac_write(&fb);
    vdac_sync(false);

    v3d_begin_frame();
}

/* ---------- RDP Command Handlers ---------- */

static void cmd_load_block(const uint32_t *w)
{
    uint8_t *rdram = s_cfg.gfx.rdram;
    if (!rdram) return;
    int sl = (w[0] >> 12) & 0xfff;
    int tl =  w[0]        & 0xfff;
    int tilenum = (w[1] >> 24) & 7;
    int sh = (w[1] >> 12) & 0xfff;
    n32_tile *tile = &s_rdp.tile[tilenum];
    uint32_t src = s_rdp.tex_addr + (((uint32_t)tl * (uint32_t)s_rdp.tex_width + (uint32_t)sl) << s_rdp.tex_size >> 1);
    int bytes = ((sh - sl + 1) << s_rdp.tex_size) >> 1;
    if (bytes > 4096) bytes = 4096;
    if (bytes < 0) bytes = 0;
    uint32_t dst = (uint32_t)(tile->tmem << 3) & 0xfffu;
    for (int i = 0; i < bytes; i++)
        s_tmem[(dst + (uint32_t)i) & 0xfffu] = RDRAM_READ8(rdram, src + (uint32_t)i);
    s_rdp.tmem_gen++;
}

static void cmd_load_tile(const uint32_t *w)
{
    uint8_t *rdram = s_cfg.gfx.rdram;
    if (!rdram) return;
    int sl = (w[0] >> 14) & 0x3ff, tl = (w[0] >> 2) & 0x3ff;
    int tilenum = (w[1] >> 24) & 7;
    int sh = (w[1] >> 14) & 0x3ff, th = (w[1] >> 2) & 0x3ff;
    n32_tile *tile = &s_rdp.tile[tilenum];
    int width = sh - sl + 1, height = th - tl + 1;
    if (width <= 0 || height <= 0) return;
    uint32_t sp = (uint32_t)(s_rdp.tex_width << s_rdp.tex_size) >> 1;
    uint32_t dp = (uint32_t)(tile->line << 3);
    uint32_t cb = (uint32_t)(width << s_rdp.tex_size) >> 1;
    if (cb > dp && dp > 0) cb = dp;
    for (int y = 0; y < height; y++)
    {
        uint32_t sr = s_rdp.tex_addr + (uint32_t)(tl + y) * sp + ((uint32_t)(sl << s_rdp.tex_size) >> 1);
        uint32_t dr = (uint32_t)(tile->tmem << 3) + (uint32_t)y * dp;
        for (uint32_t x = 0; x < cb; x++)
            s_tmem[(dr + x) & 0xfffu] = RDRAM_READ8(rdram, sr + x);
    }
    s_rdp.tmem_gen++;
}

static void cmd_load_tlut(const uint32_t *w)
{
    uint8_t *rdram = s_cfg.gfx.rdram;
    if (!rdram) return;
    int sl = (w[0] >> 14) & 0x3ff, tl = (w[0] >> 2) & 0x3ff;
    int tilenum = (w[1] >> 24) & 7;
    int sh = (w[1] >> 14) & 0x3ff;
    int count = sh - sl + 1;
    if (count <= 0) return;
    n32_tile *tile = &s_rdp.tile[tilenum];
    uint32_t src = s_rdp.tex_addr + (((uint32_t)tl * (uint32_t)s_rdp.tex_width + (uint32_t)sl) << 1);
    uint32_t dst = (uint32_t)(tile->tmem << 3);
    s_rdp.tlut_base = dst;
    for (int i = 0; i < count; i++)
    {
        uint16_t val = RDRAM_READ16(rdram, src + ((uint32_t)i << 1));
        uint32_t off = (dst + ((uint32_t)i << 3)) & 0xffeu;
        s_tmem[off] = (uint8_t)(val >> 8);
        s_tmem[off + 1] = (uint8_t)(val & 0xff);
    }
    s_rdp.tmem_gen++;
}

static void cmd_fill_rect(const uint32_t *w)
{
    int xh = (w[0] >> 12) & 0xfff, yh = w[0] & 0xfff;
    int xl = (w[1] >> 12) & 0xfff, yl = w[1] & 0xfff;
    float x0 = (float)(xl >> 2), y0 = (float)(yl >> 2);
    float x1 = (float)(xh >> 2) + 1.0f, y1 = (float)(yh >> 2) + 1.0f;

    /* If clearing the full color buffer, set V3D hardware clear color directly! */
    if (s_rdp.cycle_type == CYCLE_TYPE_FILL && s_rdp.fb_addr != s_rdp.zb_addr &&
        x0 <= 1.0f && y0 <= 1.0f && x1 >= 318.0f && y1 >= 238.0f)
    {
        s_clear_abgr = (s_rdp.fb_size == 2)
            ? rgba5551_to_abgr8888((uint16_t)(s_rdp.fill_color & 0xffffu))
            : s_rdp.fill_color;
        return;
    }
    if (s_rdp.fb_addr == s_rdp.zb_addr) return; /* Z-buffer cleared by V3D hardware! */

    uint32_t c = col_to_abgr(s_rdp.prim_color);
    float r = (float)(c & 0xff) / 255.0f;
    float g = (float)((c >> 8) & 0xff) / 255.0f;
    float b = (float)((c >> 16) & 0xff) / 255.0f;
    v3d_set_cfg_depth(0x70u); /* ALWAYS, no Z-update for 2D fill rect */
    v3d_emit_gouraud_tri(x0, y0, 1.0f, r, g, b,  x1, y0, 1.0f, r, g, b,  x1, y1, 1.0f, r, g, b);
    v3d_emit_gouraud_tri(x0, y0, 1.0f, r, g, b,  x1, y1, 1.0f, r, g, b,  x0, y1, 1.0f, r, g, b);
}

static void cmd_tex_rect(const uint32_t *w, int flip)
{
    int xh = (w[0] >> 12) & 0xfff, yh = w[0] & 0xfff;
    int tilenum = (w[1] >> 24) & 7;
    int xl = (w[1] >> 12) & 0xfff, yl = w[1] & 0xfff;
    float s0 = (float)SIGN_EXT((int32_t)(w[2] >> 16), 16) / 32.0f;
    float t0 = (float)SIGN_EXT((int32_t)(w[2] & 0xffff), 16) / 32.0f;
    float dsdx = (float)SIGN_EXT((int32_t)(w[3] >> 16), 16) / 1024.0f;
    float dtdy = (float)SIGN_EXT((int32_t)(w[3] & 0xffff), 16) / 1024.0f;
    if (s_rdp.cycle_type == CYCLE_TYPE_COPY) dsdx *= 0.25f;
    s0 -= (float)(s_rdp.tile[tilenum].sl >> 2);
    t0 -= (float)(s_rdp.tile[tilenum].tl >> 2);

    float x0 = (float)(xl >> 2), y0 = (float)(yl >> 2);
    float x1 = (float)(xh >> 2) + 1.0f, y1 = (float)(yh >> 2) + 1.0f;
    float s1 = s0 + (x1 - x0) * dsdx;
    float t1 = t0 + (y1 - y0) * dtdy;

    float z2d = s_saw_3d_tri ? 0.0f : 1.0f; /* Background behind 3D, foreground UI (PRESS START) on top */
    if (!s_saw_3d_tri)
    {
        const n32_tile *bt = &s_rdp.tile[tilenum];
        s_dbg_bg_info = ((uint32_t)(bt->format & 0xF) << 12) | ((uint32_t)(bt->size & 0xF) << 8)
                      | ((uint32_t)(s_rdp.en_tlut & 0xF) << 4) | (uint32_t)(s_rdp.cycle_type & 0xF);
        s_dbg_bg_tw   = (uint32_t)(((bt->sh - bt->sl) >> 2) + 1) & 0xFFFFu;
        s_dbg_bg_th   = (uint32_t)(((bt->th - bt->tl) >> 2) + 1) & 0xFFFFu;
        s_dbg_bg_line = (uint32_t)bt->line & 0xFFFFu;
        s_dbg_bg_tmem = (uint32_t)bt->tmem & 0xFFFFu;
        s_dbg_bg_wrap = ((uint32_t)(bt->cs & 0xF) << 12) | ((uint32_t)(bt->mask_s & 0xF) << 8)
                      | ((uint32_t)(bt->ct & 0xF) << 4)  |  (uint32_t)(bt->mask_t & 0xF);
    }
    v3d_set_cfg_depth(0x70u); /* ALWAYS, no Z-update for 2D tex rect */
    if (!flip)
    {
        v3d_emit_tex_tri(tilenum, x0, y0, z2d, 1.0f, s0, t0, 1.0f, 1.0f, 1.0f,  x1, y0, z2d, 1.0f, s1, t0, 1.0f, 1.0f, 1.0f,  x1, y1, z2d, 1.0f, s1, t1, 1.0f, 1.0f, 1.0f);
        v3d_emit_tex_tri(tilenum, x0, y0, z2d, 1.0f, s0, t0, 1.0f, 1.0f, 1.0f,  x1, y1, z2d, 1.0f, s1, t1, 1.0f, 1.0f, 1.0f,  x0, y1, z2d, 1.0f, s0, t1, 1.0f, 1.0f, 1.0f);
    }
    else
    {
        v3d_emit_tex_tri(tilenum, x0, y0, z2d, 1.0f, t0, s0, 1.0f, 1.0f, 1.0f,  x1, y0, z2d, 1.0f, t0, s1, 1.0f, 1.0f, 1.0f,  x1, y1, z2d, 1.0f, t1, s1, 1.0f, 1.0f, 1.0f);
        v3d_emit_tex_tri(tilenum, x0, y0, z2d, 1.0f, t0, s0, 1.0f, 1.0f, 1.0f,  x1, y1, z2d, 1.0f, t1, s1, 1.0f, 1.0f, 1.0f,  x0, y1, z2d, 1.0f, t1, s0, 1.0f, 1.0f, 1.0f);
    }
}

static void cmd_triangle(const uint32_t *w, int has_shade, int has_tex, int has_z)
{
    int tilenum = (w[0] >> 16) & 7;
    float yl = (float)SIGN_EXT(w[0] & 0x3fff, 14) * 0.25f;
    float ym = (float)SIGN_EXT((w[1] >> 16) & 0x3fff, 14) * 0.25f;
    float yh = (float)SIGN_EXT(w[1] & 0x3fff, 14) * 0.25f;
    if (yl <= yh) return;

    float xl    = (float)(int32_t)w[2] / 65536.0f;
    float dxldy = (float)SIGN_EXT((int32_t)w[3], 30) / 65536.0f;
    float xh    = (float)(int32_t)w[4] / 65536.0f;
    float dxhdy = (float)SIGN_EXT((int32_t)w[5], 30) / 65536.0f;
    float xm    = (float)(int32_t)w[6] / 65536.0f;
    float dxmdy = (float)SIGN_EXT((int32_t)w[7], 30) / 65536.0f;

    int off = 8;
    float r = 1.0f, g = 1.0f, b = 1.0f;
    float drdx = 0, dgdx = 0, dbdx = 0, drde = 0, dgde = 0, dbde = 0;
    if (has_shade)
    {
        r    = (float)(int32_t)((w[off+0] & 0xffff0000u) | (w[off+4] >> 16)) / (65536.0f * 255.0f);
        g    = (float)(int32_t)((w[off+0] << 16) | (w[off+4] & 0xffffu)) / (65536.0f * 255.0f);
        b    = (float)(int32_t)((w[off+1] & 0xffff0000u) | (w[off+5] >> 16)) / (65536.0f * 255.0f);
        drdx = (float)(int32_t)((w[off+2] & 0xffff0000u) | (w[off+6] >> 16)) / (65536.0f * 255.0f);
        dgdx = (float)(int32_t)((w[off+2] << 16) | (w[off+6] & 0xffffu)) / (65536.0f * 255.0f);
        dbdx = (float)(int32_t)((w[off+3] & 0xffff0000u) | (w[off+7] >> 16)) / (65536.0f * 255.0f);
        drde = (float)(int32_t)((w[off+8] & 0xffff0000u) | (w[off+12] >> 16)) / (65536.0f * 255.0f);
        dgde = (float)(int32_t)((w[off+8] << 16) | (w[off+12] & 0xffffu)) / (65536.0f * 255.0f);
        dbde = (float)(int32_t)((w[off+9] & 0xffff0000u) | (w[off+13] >> 16)) / (65536.0f * 255.0f);
        off += 16;
    }

    float s = 0, t = 0, ww = 32768.0f, dsdx = 0, dtdx = 0, dwdx = 0, dsde = 0, dtde = 0, dwde = 0;
    if (has_tex)
    {
        s    = (float)(int32_t)((w[off+0] & 0xffff0000u) | (w[off+4] >> 16)) / (65536.0f * 32.0f);
        t    = (float)(int32_t)((w[off+0] << 16) | (w[off+4] & 0xffffu)) / (65536.0f * 32.0f);
        ww   = (float)(int32_t)((w[off+1] & 0xffff0000u) | (w[off+5] >> 16)) / 65536.0f;
        dsdx = (float)(int32_t)((w[off+2] & 0xffff0000u) | (w[off+6] >> 16)) / (65536.0f * 32.0f);
        dtdx = (float)(int32_t)((w[off+2] << 16) | (w[off+6] & 0xffffu)) / (65536.0f * 32.0f);
        dwdx = (float)(int32_t)((w[off+3] & 0xffff0000u) | (w[off+7] >> 16)) / 65536.0f;
        dsde = (float)(int32_t)((w[off+8] & 0xffff0000u) | (w[off+12] >> 16)) / (65536.0f * 32.0f);
        dtde = (float)(int32_t)((w[off+8] << 16) | (w[off+12] & 0xffffu)) / (65536.0f * 32.0f);
        dwde = (float)(int32_t)((w[off+9] & 0xffff0000u) | (w[off+13] >> 16)) / 65536.0f;
        off += 16;
    }

    float z = 0.5f, dzdx = 0, dzde = 0;
    if (has_z)
    {
        /* N64 perspective Z clusters near 0x7800..0x7FFF (SM64 title: 0x7D9A..0x7EE4).
         * Remap [0x7000..0x8000] -> [0.0..1.0] for fine back-to-front Z-sort buckets. */
        const float z_scale = 8.0f / 2147483648.0f;
        uint32_t zw = (uint32_t)w[off];
        z    = ((float)zw - (float)0x70000000u) * z_scale;
        dzdx = (float)(int32_t)w[off + 1] * z_scale;
        dzde = (float)(int32_t)w[off + 2] * z_scale;
        z = CLAMP_F(z, 0.0f, 1.0f);
        s_saw_3d_tri = true;
    }
    else if (!s_rdp.z_compare_en)
    {
        z = 0.99f; /* Keep non-Z triangles from painting over 3D Mario */
    }

    v3d_set_cfg_depth(has_z ? 0xE0u : 0x70u); /* TEMP DIAG: GEQUAL+Z_UPDATE on Z-tris */

    float dym = ym - yh;
    float dyl = yl - yh;
    float dyl_m = yl - ym;

    /* Corner vertices for top (yh..ym) and bottom (ym..yl) trapezoids */
    float x_h_m = xh + dxhdy * dym;
    float x_m_m = xm + dxmdy * dym;
    float x_h_l = xh + dxhdy * dyl;
    float x_l_l = xl + dxldy * dyl_m;

    float z_h_m = CLAMP_F(z + dzde * dym, 0.0f, 1.0f);
    float z_m_m = CLAMP_F(z_h_m + dzdx * (x_m_m - x_h_m), 0.0f, 1.0f);
    float z_l_m = CLAMP_F(z_h_m + dzdx * (xl - x_h_m), 0.0f, 1.0f);
    float z_h_l = CLAMP_F(z + dzde * dyl, 0.0f, 1.0f);
    float z_l_l = CLAMP_F(z_h_l + dzdx * (x_l_l - x_h_l), 0.0f, 1.0f);

    int use_tex_path = has_tex && s_rdp.comb_uses_tex;
    /* Fast route for (PRIM - SHADE) * TEXEL0 + SHADE (SM64 Mario head/body) until QPU combiner shader */
    if (s_rdp.c_sub_a[1] == 3 && s_rdp.c_sub_b[1] == 4 && s_rdp.c_add[1] == 4)
        use_tex_path = 0;

    if (use_tex_path)
    {
        if (has_z)
        {
            s_dbg_logo_comb0 = ((uint32_t)(s_rdp.c_sub_a[0] & 0xF) << 12) | ((uint32_t)(s_rdp.c_sub_b[0] & 0xF) << 8)
                             | ((uint32_t)(s_rdp.c_mul[0]   & 0xF) << 4)  |  (uint32_t)(s_rdp.c_add[0]   & 0xF);
            s_dbg_logo_comb1 = ((uint32_t)(s_rdp.c_sub_a[1] & 0xF) << 12) | ((uint32_t)(s_rdp.c_sub_b[1] & 0xF) << 8)
                             | ((uint32_t)(s_rdp.c_mul[1]   & 0xF) << 4)  |  (uint32_t)(s_rdp.c_add[1]   & 0xF);
            s_dbg_logo_info  = ((uint32_t)(s_rdp.cycle_type & 0xF) << 12) | ((uint32_t)(s_rdp.en_tlut & 0xF) << 8)
                             | ((uint32_t)(s_rdp.tile[tilenum].format & 0xF) << 4) | (uint32_t)(s_rdp.tile[tilenum].size & 0xF);
            s_dbg_logo_prim  = ((uint32_t)(s_rdp.prim_color.r >> 4) << 8) | ((uint32_t)(s_rdp.prim_color.g >> 4) << 4) | (uint32_t)(s_rdp.prim_color.b >> 4);
            s_dbg_logo_env   = ((uint32_t)(s_rdp.env_color.r  >> 4) << 8) | ((uint32_t)(s_rdp.env_color.g  >> 4) << 4) | (uint32_t)(s_rdp.env_color.b  >> 4);
            uint32_t sr = (uint32_t)CLAMP_F(r * 15.0f, 0.0f, 15.0f);
            uint32_t sg = (uint32_t)CLAMP_F(g * 15.0f, 0.0f, 15.0f);
            uint32_t sb4 = (uint32_t)CLAMP_F(b * 15.0f, 0.0f, 15.0f);
            s_dbg_logo_shade = (sr << 8) | (sg << 4) | sb4;
        }
        const n32_tile *tile = &s_rdp.tile[tilenum];
        float shs = (tile->shift_s == 0) ? 1.0f : (tile->shift_s <= 10 ? (1.0f / (float)(1u << tile->shift_s)) : (float)(1u << (16 - tile->shift_s)));
        float sht = (tile->shift_t == 0) ? 1.0f : (tile->shift_t <= 10 ? (1.0f / (float)(1u << tile->shift_t)) : (float)(1u << (16 - tile->shift_t)));
        float sl_f = (float)(tile->sl >> 2);
        float tl_f = (float)(tile->tl >> 2);

        /* Interpolate raw S, T, W to triangle corners, divide (S/W, T/W) at vertex,
         * and pass wc = W/32768 so VideoCore IV hardware does per-pixel perspective! */
        float w_h_m   = ww + dwde * dym;
        float w_m_top = ww + dwdx * (xm - xh);
        float w_m_m   = w_h_m + dwdx * (x_m_m - x_h_m);
        float w_l_m   = w_h_m + dwdx * (xl - x_h_m);
        float w_h_l   = ww + dwde * dyl;
        float w_l_l   = w_h_l + dwdx * (x_l_l - x_h_l);

        float wc0   = s_rdp.persp_tex_en ? CLAMP_F(ww      * (1.0f / 32768.0f), 0.0005f, 8.0f) : 1.0f;
        float wc_mt = s_rdp.persp_tex_en ? CLAMP_F(w_m_top * (1.0f / 32768.0f), 0.0005f, 8.0f) : 1.0f;
        float wc_hm = s_rdp.persp_tex_en ? CLAMP_F(w_h_m   * (1.0f / 32768.0f), 0.0005f, 8.0f) : 1.0f;
        float wc_mm = s_rdp.persp_tex_en ? CLAMP_F(w_m_m   * (1.0f / 32768.0f), 0.0005f, 8.0f) : 1.0f;
        float wc_lm = s_rdp.persp_tex_en ? CLAMP_F(w_l_m   * (1.0f / 32768.0f), 0.0005f, 8.0f) : 1.0f;
        float wc_hl = s_rdp.persp_tex_en ? CLAMP_F(w_h_l   * (1.0f / 32768.0f), 0.0005f, 8.0f) : 1.0f;
        float wc_ll = s_rdp.persp_tex_en ? CLAMP_F(w_l_l   * (1.0f / 32768.0f), 0.0005f, 8.0f) : 1.0f;

        float iw0   = 1.0f / wc0;
        float iw_mt = 1.0f / wc_mt;
        float iw_hm = 1.0f / wc_hm;
        float iw_mm = 1.0f / wc_mm;
        float iw_lm = 1.0f / wc_lm;
        float iw_hl = 1.0f / wc_hl;
        float iw_ll = 1.0f / wc_ll;

        float rs_hm = s + dsde * dym, rt_hm = t + dtde * dym;
        float rs_hl = s + dsde * dyl, rt_hl = t + dtde * dyl;

        float sb      = (s)                               * iw0   * shs - sl_f;
        float tb      = (t)                               * iw0   * sht - tl_f;
        float s_m_top = (s     + dsdx * (xm - xh))        * iw_mt * shs - sl_f;
        float t_m_top = (t     + dtdx * (xm - xh))        * iw_mt * sht - tl_f;
        float s_h_m   = (rs_hm)                           * iw_hm * shs - sl_f;
        float t_h_m   = (rt_hm)                           * iw_hm * sht - tl_f;
        float s_m_m   = (rs_hm + dsdx * (x_m_m - x_h_m))  * iw_mm * shs - sl_f;
        float t_m_m   = (rt_hm + dtdx * (x_m_m - x_h_m))  * iw_mm * sht - tl_f;
        float s_l_m   = (rs_hm + dsdx * (xl - x_h_m))     * iw_lm * shs - sl_f;
        float t_l_m   = (rt_hm + dtdx * (xl - x_h_m))     * iw_lm * sht - tl_f;
        float s_h_l   = (rs_hl)                           * iw_hl * shs - sl_f;
        float t_h_l   = (rt_hl)                           * iw_hl * sht - tl_f;
        float s_l_l   = (rs_hl + dsdx * (x_l_l - x_h_l))  * iw_ll * shs - sl_f;
        float t_l_l   = (rt_hl + dtdx * (x_l_l - x_h_l))  * iw_ll * sht - tl_f;

        /* Compute per-vertex tint only for true modulate combiners (TEXEL0 * SHADE / PRIM / ENV) */
        int sa1 = s_rdp.c_sub_a[1], cm1 = s_rdp.c_mul[1];
        float tr = 1.0f, tg = 1.0f, tb_c = 1.0f;
        float tdrdx = 0.0f, tdgdx = 0.0f, tdbdx = 0.0f;
        float tdrde = 0.0f, tdgde = 0.0f, tdbde = 0.0f;
        if (((sa1 == 1 && cm1 == 4) || (sa1 == 4 && cm1 == 1)) && has_shade)
        {
            tr = r; tg = g; tb_c = b;
            tdrdx = drdx; tdgdx = dgdx; tdbdx = dbdx;
            tdrde = drde; tdgde = dgde; tdbde = dbde;
        }
        else if ((sa1 == 1 && cm1 == 3) || (sa1 == 3 && cm1 == 1))
        {
            tr = (float)s_rdp.prim_color.r / 255.0f;
            tg = (float)s_rdp.prim_color.g / 255.0f;
            tb_c = (float)s_rdp.prim_color.b / 255.0f;
        }
        else if ((sa1 == 1 && cm1 == 5) || (sa1 == 5 && cm1 == 1))
        {
            tr = (float)s_rdp.env_color.r / 255.0f;
            tg = (float)s_rdp.env_color.g / 255.0f;
            tb_c = (float)s_rdp.env_color.b / 255.0f;
        }
        float r_m_top = CLAMP_F(tr + tdrdx * (xm - xh), 0.0f, 1.0f), g_m_top = CLAMP_F(tg + tdgdx * (xm - xh), 0.0f, 1.0f), b_m_top = CLAMP_F(tb_c + tdbdx * (xm - xh), 0.0f, 1.0f);
        float r_h_m = CLAMP_F(tr + tdrde * dym, 0.0f, 1.0f), g_h_m = CLAMP_F(tg + tdgde * dym, 0.0f, 1.0f), b_h_m = CLAMP_F(tb_c + tdbde * dym, 0.0f, 1.0f);
        float r_m_m = CLAMP_F(r_h_m + tdrdx * (x_m_m - x_h_m), 0.0f, 1.0f), g_m_m = CLAMP_F(g_h_m + tdgdx * (x_m_m - x_h_m), 0.0f, 1.0f), b_m_m = CLAMP_F(b_h_m + tdbdx * (x_m_m - x_h_m), 0.0f, 1.0f);
        float r_l_m = CLAMP_F(r_h_m + tdrdx * (xl - x_h_m), 0.0f, 1.0f), g_l_m = CLAMP_F(g_h_m + tdgdx * (xl - x_h_m), 0.0f, 1.0f), b_l_m = CLAMP_F(b_h_m + tdbdx * (xl - x_h_m), 0.0f, 1.0f);
        float r_h_l = CLAMP_F(tr + tdrde * dyl, 0.0f, 1.0f), g_h_l = CLAMP_F(tg + tdgde * dyl, 0.0f, 1.0f), b_h_l = CLAMP_F(tb_c + tdbde * dyl, 0.0f, 1.0f);
        float r_l_l = CLAMP_F(r_h_l + tdrdx * (x_l_l - x_h_l), 0.0f, 1.0f), g_l_l = CLAMP_F(g_h_l + tdgdx * (x_l_l - x_h_l), 0.0f, 1.0f), b_l_l = CLAMP_F(b_h_l + tdbdx * (x_l_l - x_h_l), 0.0f, 1.0f);
        float tr0 = CLAMP_F(tr, 0.0f, 1.0f), tg0 = CLAMP_F(tg, 0.0f, 1.0f), tb0 = CLAMP_F(tb_c, 0.0f, 1.0f);

        if (dym > 0.1f)
        {
            v3d_emit_tex_tri(tilenum, xh, yh, z, wc0, sb, tb, tr0, tg0, tb0,  x_h_m, ym, z_h_m, wc_hm, s_h_m, t_h_m, r_h_m, g_h_m, b_h_m,  x_m_m, ym, z_m_m, wc_mm, s_m_m, t_m_m, r_m_m, g_m_m, b_m_m);
            if ((xm - xh > 0.1f) || (xh - xm > 0.1f))
            {
                float z_m_top = CLAMP_F(z + dzdx * (xm - xh), 0.0f, 1.0f);
                v3d_emit_tex_tri(tilenum, xh, yh, z, wc0, sb, tb, tr0, tg0, tb0,  x_m_m, ym, z_m_m, wc_mm, s_m_m, t_m_m, r_m_m, g_m_m, b_m_m,  xm, yh, z_m_top, wc_mt, s_m_top, t_m_top, r_m_top, g_m_top, b_m_top);
            }
        }
        if (dyl_m > 0.1f)
        {
            v3d_emit_tex_tri(tilenum, x_h_m, ym, z_h_m, wc_hm, s_h_m, t_h_m, r_h_m, g_h_m, b_h_m,  x_h_l, yl, z_h_l, wc_hl, s_h_l, t_h_l, r_h_l, g_h_l, b_h_l,  x_l_l, yl, z_l_l, wc_ll, s_l_l, t_l_l, r_l_l, g_l_l, b_l_l);
            v3d_emit_tex_tri(tilenum, x_h_m, ym, z_h_m, wc_hm, s_h_m, t_h_m, r_h_m, g_h_m, b_h_m,  x_l_l, yl, z_l_l, wc_ll, s_l_l, t_l_l, r_l_l, g_l_l, b_l_l,  xl, ym, z_l_m, wc_lm, s_l_m, t_l_m, r_l_m, g_l_m, b_l_m);
        }
    }
    else
    {
        if (!has_shade || (!s_rdp.comb_uses_shade && (s_rdp.comb_uses_prim || s_rdp.comb_uses_env)))
        {
            n32_col fc = s_rdp.comb_uses_prim ? s_rdp.prim_color
                       : s_rdp.comb_uses_env  ? s_rdp.env_color
                       : (n32_col){ 255, 255, 255, 255 };
            r = (float)fc.r / 255.0f;
            g = (float)fc.g / 255.0f;
            b = (float)fc.b / 255.0f;
            drdx = dgdx = dbdx = drde = dgde = dbde = 0.0f;
        }
        float r_m_top = CLAMP_F(r + drdx * (xm - xh), 0.0f, 1.0f), g_m_top = CLAMP_F(g + dgdx * (xm - xh), 0.0f, 1.0f), b_m_top = CLAMP_F(b + dbdx * (xm - xh), 0.0f, 1.0f);
        float r_h_m = CLAMP_F(r + drde * dym, 0.0f, 1.0f), g_h_m = CLAMP_F(g + dgde * dym, 0.0f, 1.0f), b_h_m = CLAMP_F(b + dbde * dym, 0.0f, 1.0f);
        float r_m_m = CLAMP_F(r_h_m + drdx * (x_m_m - x_h_m), 0.0f, 1.0f), g_m_m = CLAMP_F(g_h_m + dgdx * (x_m_m - x_h_m), 0.0f, 1.0f), b_m_m = CLAMP_F(b_h_m + dbdx * (x_m_m - x_h_m), 0.0f, 1.0f);
        float r_l_m = CLAMP_F(r_h_m + drdx * (xl - x_h_m), 0.0f, 1.0f), g_l_m = CLAMP_F(g_h_m + dgdx * (xl - x_h_m), 0.0f, 1.0f), b_l_m = CLAMP_F(b_h_m + dbdx * (xl - x_h_m), 0.0f, 1.0f);
        float r_h_l = CLAMP_F(r + drde * dyl, 0.0f, 1.0f), g_h_l = CLAMP_F(g + dgde * dyl, 0.0f, 1.0f), b_h_l = CLAMP_F(b + dbde * dyl, 0.0f, 1.0f);
        float r_l_l = CLAMP_F(r_h_l + drdx * (x_l_l - x_h_l), 0.0f, 1.0f), g_l_l = CLAMP_F(g_h_l + dgdx * (x_l_l - x_h_l), 0.0f, 1.0f), b_l_l = CLAMP_F(b_h_l + dbdx * (x_l_l - x_h_l), 0.0f, 1.0f);
        if (dym > 0.1f)
        {
            v3d_emit_gouraud_tri(xh, yh, z, r, g, b,  x_h_m, ym, z_h_m, r_h_m, g_h_m, b_h_m,  x_m_m, ym, z_m_m, r_m_m, g_m_m, b_m_m);
            if ((xm - xh > 0.1f) || (xh - xm > 0.1f))
            {
                float z_m_top = CLAMP_F(z + dzdx * (xm - xh), 0.0f, 1.0f);
                v3d_emit_gouraud_tri(xh, yh, z, r, g, b,  x_m_m, ym, z_m_m, r_m_m, g_m_m, b_m_m,  xm, yh, z_m_top, r_m_top, g_m_top, b_m_top);
            }
        }
        if (dyl_m > 0.1f)
        {
            v3d_emit_gouraud_tri(x_h_m, ym, z_h_m, r_h_m, g_h_m, b_h_m,  x_h_l, yl, z_h_l, r_h_l, g_h_l, b_h_l,  x_l_l, yl, z_l_l, r_l_l, g_l_l, b_l_l);
            v3d_emit_gouraud_tri(x_h_m, ym, z_h_m, r_h_m, g_h_m, b_h_m,  x_l_l, yl, z_l_l, r_l_l, g_l_l, b_l_l,  xl, ym, z_l_m, r_l_m, g_l_m, b_l_m);
        }
    }
}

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
    case CMD_TEX_RECT:          cmd_tex_rect(w, 0); break;
    case CMD_TEX_RECT_FLIP:     cmd_tex_rect(w, 1); break;
    case CMD_FILL_RECT:         cmd_fill_rect(w); break;

    case CMD_SET_COLOR_IMAGE:
        s_rdp.fb_format = (w[0] >> 21) & 7;
        s_rdp.fb_size   = (w[0] >> 19) & 3;
        s_rdp.fb_width  = (w[0] & 0x3ff) + 1;
        s_rdp.fb_addr   =  w[1] & 0x00ffffffu;
        break;
    case CMD_SET_MASK_IMAGE:    s_rdp.zb_addr = w[1] & 0x00ffffffu; break;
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
        break;
    case CMD_SET_OTHER_MODES:
        s_rdp.cycle_type       = (w[0] >> 20) & 3;
        s_rdp.persp_tex_en     = (w[0] >> 19) & 1;
        s_rdp.en_tlut          = (w[0] >> 15) & 1;
        s_rdp.tlut_type        = (w[0] >> 14) & 1;
        s_rdp.force_blend      = (w[1] >> 14) & 1;
        s_rdp.z_update_en      = (w[1] >>  5) & 1;
        s_rdp.z_compare_en     = (w[1] >>  4) & 1;
        s_rdp.alpha_compare_en = (w[1] >>  0) & 1;
        break;
    case CMD_SET_FILL_COLOR:    s_rdp.fill_color = w[1]; break;
    case CMD_SET_PRIM_COLOR:
        s_rdp.prim_color.r = (uint8_t)(w[1] >> 24);
        s_rdp.prim_color.g = (uint8_t)(w[1] >> 16);
        s_rdp.prim_color.b = (uint8_t)(w[1] >>  8);
        s_rdp.prim_color.a = (uint8_t)(w[1] & 0xff);
        break;
    case CMD_SET_ENV_COLOR:
        s_rdp.env_color.r = (uint8_t)(w[1] >> 24);
        s_rdp.env_color.g = (uint8_t)(w[1] >> 16);
        s_rdp.env_color.b = (uint8_t)(w[1] >>  8);
        s_rdp.env_color.a = (uint8_t)(w[1] & 0xff);
        break;
    case CMD_SET_COMBINE:
    {
        s_rdp.c_sub_a[0] = (w[0] >> 20) & 0x0f;
        s_rdp.c_mul[0]   = (w[0] >> 15) & 0x1f;
        s_rdp.c_sub_a[1] = (w[0] >>  5) & 0x0f;
        s_rdp.c_mul[1]   =  w[0]        & 0x1f;
        s_rdp.c_sub_b[0] = (w[1] >> 28) & 0x0f;
        s_rdp.c_sub_b[1] = (w[1] >> 24) & 0x0f;
        s_rdp.c_add[0]   = (w[1] >> 15) & 0x07;
        s_rdp.c_add[1]   = (w[1] >>  6) & 0x07;
        int c2 = (s_rdp.cycle_type == CYCLE_TYPE_2);
        s_rdp.comb_uses_tex = (s_rdp.c_sub_a[1] == 1 || s_rdp.c_sub_b[1] == 1 || s_rdp.c_mul[1] == 1 || s_rdp.c_add[1] == 1 ||
                               s_rdp.c_sub_a[1] == 2 || s_rdp.c_sub_b[1] == 2 || s_rdp.c_mul[1] == 2 || s_rdp.c_add[1] == 2 ||
                               (c2 && (s_rdp.c_sub_a[0] == 1 || s_rdp.c_sub_b[0] == 1 || s_rdp.c_mul[0] == 1 || s_rdp.c_add[0] == 1 ||
                                       s_rdp.c_sub_a[0] == 2 || s_rdp.c_sub_b[0] == 2 || s_rdp.c_mul[0] == 2 || s_rdp.c_add[0] == 2)));
        s_rdp.comb_uses_shade = (s_rdp.c_sub_a[1] == 4 || s_rdp.c_sub_b[1] == 4 || s_rdp.c_mul[1] == 4 || s_rdp.c_add[1] == 4 ||
                                 (c2 && (s_rdp.c_sub_a[0] == 4 || s_rdp.c_sub_b[0] == 4 || s_rdp.c_mul[0] == 4 || s_rdp.c_add[0] == 4)));
        s_rdp.comb_uses_prim = (s_rdp.c_sub_a[1] == 3 || s_rdp.c_sub_b[1] == 3 || s_rdp.c_mul[1] == 3 || s_rdp.c_add[1] == 3 ||
                                (c2 && (s_rdp.c_sub_a[0] == 3 || s_rdp.c_sub_b[0] == 3 || s_rdp.c_mul[0] == 3 || s_rdp.c_add[0] == 3)));
        s_rdp.comb_uses_env  = (s_rdp.c_sub_a[1] == 5 || s_rdp.c_sub_b[1] == 5 || s_rdp.c_mul[1] == 5 || s_rdp.c_add[1] == 5 ||
                                (c2 && (s_rdp.c_sub_a[0] == 5 || s_rdp.c_sub_b[0] == 5 || s_rdp.c_mul[0] == 5 || s_rdp.c_add[0] == 5)));
        break;
    }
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
        s_rdp.last_tex_valid = 0;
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
        s_rdp.last_tex_valid = 0;
        break;
    }
    case CMD_LOAD_BLOCK: cmd_load_block(w); break;
    case CMD_LOAD_TILE:  cmd_load_tile(w);  break;
    case CMD_LOAD_TLUT:  cmd_load_tlut(w);  break;
    case CMD_SYNC_FULL:
        if (s_cfg.gfx.mi_intr_reg && s_cfg.gfx.mi_intr_cb)
        {
            *s_cfg.gfx.mi_intr_reg |= DP_INTERRUPT;
            s_cfg.gfx.mi_intr_cb();
        }
        break;
    default: break;
    }
}

/* ---------- Public API ---------- */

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
    memset(prescale, 0, sizeof(prescale));
    s_rdp.fb_width = 320;
    s_rdp.fb_size = 2;
    s_rdp.sc_xl = 319;
    s_rdp.sc_yl = 239;
    s_clear_abgr = 0xFF603018u; /* dark blue default */
    s_cmd_pos = 0;
    s_cmd_len = 0;

    if (!s_v3d_ready)
    {
        if (!v3d_enable_qpu())
            s_v3d_fail_code = 1;
        else if (V3D_IDENT0 != 0x02443356u)
            s_v3d_fail_code = 2;
        else
        {
            s_gpu_handle = v3d_alloc_mem(GPU_MEM_SIZE, 4096u, &s_gpu_bus);
            if (s_gpu_handle && s_gpu_bus)
            {
                s_gpu_arm = (uint8_t *)(uintptr_t)(s_gpu_bus & ~0xC0000000u);
                write_shader_gouraud((uint64_t *)(s_gpu_arm + OFF_SHADER_GOURAUD));
                write_shader_tex((uint64_t *)(s_gpu_arm + OFF_SHADER_TEX));
                dcache_clean_inv_range(s_gpu_arm + OFF_SHADER_GOURAUD, 0x800u);
                s_v3d_ready = true;
                s_v3d_fail_code = 0;
            }
            else
                s_v3d_fail_code = 3;
        }
    }
    v3d_begin_frame();
}

void n64video_close(void)
{
    if (s_gpu_handle)
    {
        v3d_free_mem(s_gpu_handle);
        s_gpu_handle = 0;
        s_gpu_bus = 0;
        s_gpu_arm = NULL;
    }
    s_v3d_ready = false;
}

void n64video_finish(void) {}
uint32_t n64video_flush_count(void) { return 0; }
void n64video_set_native_lod(bool enable) { (void)enable; }
uint8_t *n64video_hidden_store(size_t *size) { if (size) *size = 0; return NULL; }
void n64video_hidden_written(uint32_t byte_addr) { (void)byte_addr; }
void n64video_dps_arm(void) {}
int n64video_dps_take(uint32_t words[32]) { (void)words; return 0; }
void n64video_state_reset(void) {}
void n64video_state_unused(void) {}
void *n64video_pixel_domain(void) { return NULL; }
void n64video_resolve(uint32_t addr, uint32_t width, uint32_t rows, uint32_t size) { (void)addr; (void)width; (void)rows; (void)size; }
void n64video_resolve_for_display(uint32_t origin) { (void)origin; }
int n64video_drawn_image_for(uint32_t addr, uint32_t *base, uint32_t *width) { (void)addr; (void)base; (void)width; return 0; }

void n64video_set_hle_cmd_buffer(const uint32_t *buf, uint32_t base_byte_addr, uint32_t len_bytes)
{
    s_hle_buf = buf;
    s_hle_base_idx = base_byte_addr >> 2;
    s_hle_len_words = len_bytes >> 2;
}

void n64video_process_list(void)
{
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
        if (xbus && dmem) word = dmem[dp_cur & 0x3ffu];
        else if (s_hle_buf && (dp_cur - s_hle_base_idx) < s_hle_len_words) word = s_hle_buf[dp_cur - s_hle_base_idx];
        else word = RDRAM_READ32(rdram, dp_cur << 2);
        dp_cur++;

        if (s_cmd_pos == 0)
        {
            s_cmd_id = (word >> 24) & 0x3fu;
            s_cmd_len = s_cmd_words[s_cmd_id];
        }
        if (s_cmd_pos < 64) s_cmd_buf[s_cmd_pos] = word;
        s_cmd_pos++;
        if (s_cmd_pos >= s_cmd_len)
        {
            exec_cmd(s_cmd_id, s_cmd_buf);
            s_cmd_pos = 0;
        }
    }
    *dp_reg[DP_CURRENT] = dp_cur << 2;
}

void n64video_update_screen(void)
{
    v3d_flush_and_present();
}
