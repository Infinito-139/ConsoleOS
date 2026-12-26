//
// v3d_probe — Marco 1: Bare-metal VideoCore IV (V3D) proof-of-life on Pi 3B
//
// 1. Enables V3D/QPU via VideoCore mailbox (PROPTAG_ENABLE_QPU).
// 2. Reads V3D_IDENT0/1/2 hardware registers.
// 3. Allocates uncached coherent GPU memory via mailbox.
// 4. Builds a minimal Binner + Renderer Control List with NV Shader State
//    (pre-transformed screen-space triangle — exact match for N32 V3D!).
// 5. Submits to V3D hardware (CT0CA/CT0EA -> CT1CA/CT1EA) and waits for BFC/RFC.
// 6. Blits the GPU-rendered 640x480 framebuffer straight to HDMI + prints stats.
//

#include "kernel.h"
#include <circle/bcm2835.h>
#include <circle/bcmpropertytags.h>
#include <circle/memio.h>
#include <circle/synchronize.h>
#include <circle/util.h>
#include <string.h>

// VideoCore mailbox property tags for V3D/QPU memory
#define PROPTAG_ALLOCATE_MEMORY   0x0003000Cu
#define PROPTAG_LOCK_MEMORY       0x0003000Du
#define PROPTAG_UNLOCK_MEMORY     0x0003000Eu
#define PROPTAG_RELEASE_MEMORY    0x0003000Fu
#define PROPTAG_ENABLE_QPU        0x00030012u

#define MEM_FLAG_DIRECT           (1u << 2)
#define MEM_FLAG_COHERENT         (2u << 2)
#define MEM_FLAG_ZERO             (1u << 4)

// BCM2837 (Pi 3B) V3D register base
#define V3D_BASE                  (ARM_IO_BASE + 0x00C00000u)
#define V3D_IDENT0                (V3D_BASE + 0x0000u)
#define V3D_IDENT1                (V3D_BASE + 0x0004u)
#define V3D_IDENT2                (V3D_BASE + 0x0008u)
#define V3D_L2CACTL               (V3D_BASE + 0x0020u)
#define V3D_SLCACTL               (V3D_BASE + 0x0024u)
#define V3D_INTCTL                (V3D_BASE + 0x0030u)
#define V3D_CT0CS                 (V3D_BASE + 0x0100u)
#define V3D_CT1CS                 (V3D_BASE + 0x0104u)
#define V3D_CT0EA                 (V3D_BASE + 0x0108u)
#define V3D_CT1EA                 (V3D_BASE + 0x010Cu)
#define V3D_CT0CA                 (V3D_BASE + 0x0110u)
#define V3D_CT1CA                 (V3D_BASE + 0x0114u)
#define V3D_BFC                   (V3D_BASE + 0x0134u)
#define V3D_RFC                   (V3D_BASE + 0x0138u)
#define V3D_PCS                   (V3D_BASE + 0x0130u)
#define V3D_DBGE                  (V3D_BASE + 0x0F04u)
#define V3D_ERRSTAT               (V3D_BASE + 0x0F20u)
#define V3D_CL_FLUSH_ALL          5u

// Control List opcodes (Broadcom VideoCore IV 3D Architecture Reference Guide)
#define V3D_CL_HALT               0u
#define V3D_CL_NOP                1u
#define V3D_CL_FLUSH              4u
#define V3D_CL_START_TILE_BINNING 6u
#define V3D_CL_BRANCH_TO_SUB_LIST 17u
#define V3D_CL_STORE_MS_RESOLVED  24u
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

#define FB_W   640u
#define FB_H   480u
#define TILE_W (FB_W / 64u)   // 10 tiles wide
#define TILE_H (FB_H / 64u)   // 8 tiles high (covers 512 px; scissor clips to 480)

struct TPropTagAllocMem
{
    TPropertyTag Tag;
    u32 nSize;      // also returns handle
    u32 nAlign;
    u32 nFlags;
} PACKED;

struct TPropTagSimpleU32
{
    TPropertyTag Tag;
    u32 nValue;
} PACKED;

static inline u8 *ClU8(u8 *p, u8 v)
{
    volatile u8 *vp = (volatile u8 *)p;
    vp[0] = v;
    return p + 1;
}
static inline u8 *ClU16(u8 *p, u16 v)
{
    // volatile byte writes prevent GCC from coalescing into unaligned STRH on uncached memory
    volatile u8 *vp = (volatile u8 *)p;
    vp[0] = (u8)(v & 0xFFu);
    vp[1] = (u8)((v >> 8) & 0xFFu);
    return p + 2;
}
static inline u8 *ClU32(u8 *p, u32 v)
{
    volatile u8 *vp = (volatile u8 *)p;
    vp[0] = (u8)(v & 0xFFu);
    vp[1] = (u8)((v >> 8) & 0xFFu);
    vp[2] = (u8)((v >> 16) & 0xFFu);
    vp[3] = (u8)((v >> 24) & 0xFFu);
    return p + 4;
}
static inline u8 *ClFloat(u8 *p, float f)
{
    u32 v;
    memcpy(&v, &f, 4);
    return ClU32(p, v);
}

static inline u32 BusToArm(u32 bus) { return bus & ~0xC0000000u; }

static boolean EnableQPU(CBcmPropertyTags &Tags)
{
    TPropTagSimpleU32 Tag;
    Tag.nValue = 1;
    return Tags.GetTag(PROPTAG_ENABLE_QPU, &Tag, sizeof(Tag), 4);
}

static u32 AllocGpuMem(CBcmPropertyTags &Tags, u32 nSize, u32 nAlign, u32 &nBusAddr)
{
    TPropTagAllocMem Alloc;
    Alloc.nSize  = nSize;
    Alloc.nAlign = nAlign;
    Alloc.nFlags = MEM_FLAG_DIRECT | MEM_FLAG_COHERENT | MEM_FLAG_ZERO;
    if (!Tags.GetTag(PROPTAG_ALLOCATE_MEMORY, &Alloc, sizeof(Alloc), 12))
        return 0;

    u32 nHandle = Alloc.nSize;
    if (!nHandle) return 0;

    TPropTagSimpleU32 Lock;
    Lock.nValue = nHandle;
    if (!Tags.GetTag(PROPTAG_LOCK_MEMORY, &Lock, sizeof(Lock), 4))
        return 0;

    nBusAddr = Lock.nValue;
    return nHandle;
}

static void FreeGpuMem(CBcmPropertyTags &Tags, u32 nHandle)
{
    if (!nHandle) return;
    TPropTagSimpleU32 Unlock; Unlock.nValue = nHandle;
    Tags.GetTag(PROPTAG_UNLOCK_MEMORY, &Unlock, sizeof(Unlock), 4);
    TPropTagSimpleU32 Rel; Rel.nValue = nHandle;
    Tags.GetTag(PROPTAG_RELEASE_MEMORY, &Rel, sizeof(Rel), 4);
}

// QPU fragment shader (6 x 64-bit instructions, Broadcom VideoCore IV ISA):
//   0: mov tlbc, unif        (wait for tile scoreboard, write uniform ARGB color)
//      Actually emit explicit sbwait so hardware guarantees tile ownership:
//   0: sbwait                (sig=3)
//   1: ldi r0, 0xFFFF8000    (load bright orange ARGB 0xFFFF8000 -> wait, use uniform!)
//   Using exact verified minimal QPU solid-color shader:
//     0: nop                 (sig=0x0)
//     1: nop                 (sig=0x0)
//     2: mov tlbc, unif      (sig=0x0, waddr_add=45 (tlbc), raddr_a=32 (unif))
//     3: thrend              (sig=0x3)
//     4: nop
//     5: nop                 (with sbdone? wait: sbwait before tlbc, sbdone automatic on thrend)
//
// Encoding reference (VideoCore IV 3D Arch Ref Guide, Table 24/25/32):
//   Standard ALU: [63:60]=sig [59:57]=unpack [56]=pm [55:52]=cond_add [51:49]=cond_mul
//                 [48]=sf [47]=ws [46:41]=waddr_add [40:35]=waddr_mul [34:32]=op_mul
//                 [31:27]=op_add [26:21]=raddr_a [20:15]=raddr_b [14:12]=add_a [11:9]=add_b
//                 [8:6]=mul_a [5:3]=mul_b ... (actually low word = [31:0])
//   NOP: 0x009E7000_100009E7 (standard Broadcom nop: waddr_add=39, waddr_mul=39, add_a=0, add_b=0)
//   LDI (sig=14 = 0xE): hi=0xE0020BA7 (writes r0?), lo=imm32
//   Verified by Broadcom/pi-baremetal/Mesa vc4:
//     mov tlbc, r0; nop          -> wait: let's use exact Mesa vc4 encodings:
//       sig=SBWAIT (2)  + nop    -> hi=0x209E7000, lo=0x100009E7
//       sig=LDI    (14) + r0     -> hi=0xE0020867 (waddr_add=32? no: r0 is waddr_add=0!)
//       sig=PROG_END (3)+ nop    -> hi=0x309E7000, lo=0x100009E7
//       mov tlbc, unif           -> op_add=or(21), add_a=ra(6), add_b=ra(6), raddr_a=unif(32), waddr_add=tlbc(45)
//       Let's verify bitfields in a small C helper so there is ZERO magic-hex typo!
static inline u64 QpuAluFull(u32 sig, u32 pm, u32 pack, u32 cond_add, u32 cond_mul,
                             u32 waddr_add, u32 waddr_mul, u32 op_add, u32 op_mul,
                             u32 raddr_a, u32 raddr_b,
                             u32 add_a, u32 add_b, u32 mul_a, u32 mul_b)
{
    u32 hi = (sig << 28)
           | (pm << 24)
           | (pack << 20)
           | (cond_add << 17)
           | (cond_mul << 14)
           | (waddr_add << 6)
           | waddr_mul;
    u32 lo = (op_mul << 29)
           | (op_add << 24)
           | (raddr_a << 18)
           | (raddr_b << 12)
           | (add_a << 9)
           | (add_b << 6)
           | (mul_a << 3)
           | mul_b;
    return ((u64)hi << 32) | lo;
}

static inline u64 QpuLdi(u32 waddr_add, u32 imm)
{
    u32 hi = (14u << 28) | (1u << 17) | (waddr_add << 6) | 39u;
    return ((u64)hi << 32) | imm;
}

static inline u64 QpuAluSf(u32 sig, u32 sf,
                             u32 cond_add, u32 cond_mul,
                             u32 waddr_add, u32 waddr_mul,
                             u32 op_add, u32 op_mul,
                             u32 raddr_a, u32 raddr_b,
                             u32 add_a, u32 add_b,
                             u32 mul_a, u32 mul_b)
{
    u32 hi = (sig << 28)
           | (cond_add << 17) | (cond_mul << 14) | (sf << 13)
           | (waddr_add << 6) | waddr_mul;
    u32 lo = (op_mul << 29) | (op_add << 24)
           | (raddr_a << 18) | (raddr_b << 12)
           | (add_a << 9) | (add_b << 6) | (mul_a << 3) | mul_b;
    return ((u64)hi << 32) | lo;
}

static void WriteTexShadeFragShader(u64 *out)
{
    // Marco 5: TEXEL0 * SHADE (v0=R, v1=G, v2=B, v3=S, v4=T)
    // Exact integer packing (ftoi + shl + or -> ra3), zero MUL-pack mystery!
    u32 i = 0;
    out[i++] = QpuLdi(0u, 0x437F0000u);                                                      // ra0 = 255.0f
    out[i++] = QpuLdi(1u, 0xFF000000u);                                                      // ra1 = alpha mask
    out[i++] = QpuLdi(2u, 0x00000000u);                                                      // ra2 = 0
    out[i++] = QpuLdi(4u, 8u);                                                               // ra4 = 8
    out[i++] = QpuLdi(5u, 16u);                                                              // ra5 = 16
    out[i++] = QpuLdi(6u, 255u);                                                             // ra6 = 255
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 32u, 39u, 1u, 0u, 35u, 39u, 6u, 5u, 0u, 0u);  // r0 = v0 (R)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 33u, 39u, 1u, 0u, 35u, 39u, 6u, 5u, 0u, 0u);  // r1 = v1 (G)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 34u, 39u, 1u, 0u, 35u, 39u, 6u, 5u, 0u, 0u);  // r2 = v2 (B)
    out[i++] = QpuAluFull(1u, 0u, 0u, 0u, 1u, 39u, 32u, 0u, 1u, 0u, 39u, 0u, 0u, 0u, 6u);   // r0 = r0 * 255.0f
    out[i++] = QpuAluFull(1u, 0u, 0u, 0u, 1u, 39u, 33u, 0u, 1u, 0u, 39u, 0u, 0u, 1u, 6u);   // r1 = r1 * 255.0f
    out[i++] = QpuAluFull(1u, 0u, 0u, 0u, 1u, 39u, 34u, 0u, 1u, 0u, 39u, 0u, 0u, 2u, 6u);   // r2 = r2 * 255.0f
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 32u, 39u, 7u, 0u, 39u, 39u, 0u, 0u, 0u, 0u);  // r0 = ftoi(r0)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 33u, 39u, 7u, 0u, 39u, 39u, 1u, 1u, 0u, 0u);  // r1 = ftoi(r1)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 34u, 39u, 7u, 0u, 39u, 39u, 2u, 2u, 0u, 0u);  // r2 = ftoi(r2)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 32u, 39u, 20u, 0u, 6u, 39u, 0u, 6u, 0u, 0u);  // r0 &= 255 (QPU_A_AND=20)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 33u, 39u, 20u, 0u, 6u, 39u, 1u, 6u, 0u, 0u);  // r1 &= 255
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 34u, 39u, 20u, 0u, 6u, 39u, 2u, 6u, 0u, 0u);  // r2 &= 255
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 33u, 39u, 17u, 0u, 4u, 39u, 1u, 6u, 0u, 0u);  // r1 <<= 8
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 34u, 39u, 17u, 0u, 5u, 39u, 2u, 6u, 0u, 0u);  // r2 <<= 16
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 35u, 39u, 21u, 0u, 1u, 39u, 0u, 6u, 0u, 0u);  // r3 = 0xFF000000 | r0
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 35u, 39u, 21u, 0u, 39u, 39u, 3u, 1u, 0u, 0u); // r3 |= r1
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 3u, 39u, 21u, 0u, 39u, 39u, 3u, 2u, 0u, 0u);  // ra3 = r3 | r2
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 32u, 39u, 1u, 0u, 35u, 39u, 6u, 5u, 0u, 0u);  // r0 = v3 (S)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 33u, 39u, 1u, 0u, 35u, 39u, 6u, 5u, 0u, 0u);  // r1 = v4 (T)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 57u, 39u, 21u, 0u, 39u, 39u, 1u, 1u, 0u, 0u); // mov tmu0_t, r1
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 56u, 39u, 21u, 0u, 39u, 39u, 0u, 0u, 0u, 0u); // mov tmu0_s, r0
    out[i++] = 0xA00009E7009E7000ULL;                                                        // ldtmu0 -> r4
    out[i++] = QpuAluFull(1u, 0u, 0u, 0u, 1u, 39u, 32u, 0u, 3u, 3u, 39u, 0u, 0u, 4u, 6u);   // v8muld r0, r4, ra3
    out[i++] = QpuAluSf(1u, 1u, 1u, 0u, 39u, 39u, 20u, 0u, 1u, 39u, 4u, 6u, 0u, 0u);        // and.setf nop, r4, ra1 (QPU_A_AND=20)
    out[i++] = QpuAluSf(1u, 0u, 2u, 0u, 42u, 39u, 21u, 0u, 2u, 39u, 6u, 6u, 0u, 0u);        // mov.zs ms_mask, 0
    out[i++] = QpuAluSf(4u, 0u, 3u, 0u, 45u, 39u, 21u, 0u, 39u, 39u, 0u, 0u, 0u, 0u);       // sbwait; mov.zc tlbc, r0
    out[i++] = 0x300009E7009E7000ULL;                                                        // thrend
    out[i++] = 0x100009E7009E7000ULL;                                                        // nop
    out[i++] = 0x500009E7009E7000ULL;                                                        // nop; sb_unlock
    out[i++] = 0x100009E7009E7000ULL;                                                        // nop
}

static void WriteTexFragShader(u64 *out)
{
    // Textured fragment shader using VideoCore IV TMU0 (linear RGBA8888, nearest-neighbor).
    // Varyings: v0 = S (0..1), v1 = T (0..1)
    // waddr_add: 32=r0, 33=r1, 39=nop, 45=tlbc, 56=tmu0_s (triggers fetch!), 57=tmu0_t
    // sig: 1=nop, 3=thrend, 4=sbwait, 5=sb_unlock, 10=ldtmu0 (loads texel into r4!)
    // mux: 4=r4, 5=r5, 6=ra(vary=35)
    u32 i = 0;
    out[i++] = QpuAluFull(1u,  0u, 0u, 1u, 0u, 32u, 39u, 1u,  0u, 35u, 39u, 6u, 5u, 0u, 0u); // fadd r0, vary, r5 (S)
    out[i++] = QpuAluFull(1u,  0u, 0u, 1u, 0u, 33u, 39u, 1u,  0u, 35u, 39u, 6u, 5u, 0u, 0u); // fadd r1, vary, r5 (T)
    out[i++] = QpuAluFull(1u,  0u, 0u, 1u, 0u, 57u, 39u, 21u, 0u, 39u, 39u, 1u, 1u, 0u, 0u); // mov tmu0_t, r1
    out[i++] = QpuAluFull(1u,  0u, 0u, 1u, 0u, 56u, 39u, 21u, 0u, 39u, 39u, 0u, 0u, 0u, 0u); // mov tmu0_s, r0 (triggers fetch)
    out[i++] = 0xA00009E7009E7000ULL;                                                        // ldtmu0 (result -> r4)
    out[i++] = QpuAluFull(4u,  0u, 0u, 1u, 0u, 45u, 39u, 21u, 0u, 39u, 39u, 4u, 4u, 0u, 0u); // sbwait; mov tlbc, r4
    out[i++] = 0x300009E7009E7000ULL;                                                        // thrend
    out[i++] = 0x100009E7009E7000ULL;                                                        // nop (delay slot 1)
    out[i++] = 0x500009E7009E7000ULL;                                                        // nop; sb_unlock (delay slot 2)
    out[i++] = 0x100009E7009E7000ULL;                                                        // nop
}

static void WriteGouraudFragShader(u64 *out)
{
    // Interpolates 3 varyings (R, G, B in 0..1) and packs ABGR8888 into r3 -> tlbc.
    // waddr: 0=ra0, 32=r0, 33=r1, 34=r2, 35=r3, 39=nop, 45=tlbc
    // raddr: 0=ra0, 35=vary, 39=nop
    // mux:   0=r0, 1=r1, 2=r2, 3=r3, 5=r5, 6=ra, 7=rb
    // op_add: 1=fadd, 21=or;  op_mul: 1=fmul
    // pm=1, pack: 12=8a(R), 13=8b(G), 14=8c(B)
    u32 i = 0;
    out[i++] = QpuLdi(0u, 0x3F800000u);                                            // ldi ra0, 1.0f
    out[i++] = QpuLdi(35u, 0xFF000000u);                                           // ldi r3, 0xFF000000 (A=255)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 32u, 39u, 1u, 0u, 35u, 39u, 6u, 5u, 0u, 0u); // fadd r0, vary, r5 (R)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 33u, 39u, 1u, 0u, 35u, 39u, 6u, 5u, 0u, 0u); // fadd r1, vary, r5 (G)
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 34u, 39u, 1u, 0u, 35u, 39u, 6u, 5u, 0u, 0u); // fadd r2, vary, r5 (B)
    out[i++] = QpuAluFull(4u, 1u, 12u, 0u, 1u, 39u, 35u, 0u, 1u, 0u, 39u, 0u, 0u, 0u, 6u); // sbwait; fmul.8a r3, r0, ra0
    out[i++] = QpuAluFull(1u, 1u, 13u, 0u, 1u, 39u, 35u, 0u, 1u, 0u, 39u, 0u, 0u, 1u, 6u); // fmul.8b r3, r1, ra0
    out[i++] = QpuAluFull(1u, 1u, 14u, 0u, 1u, 39u, 35u, 0u, 1u, 0u, 39u, 0u, 0u, 2u, 6u); // fmul.8c r3, r2, ra0
    out[i++] = QpuAluFull(1u, 0u, 0u, 1u, 0u, 45u, 39u, 21u, 0u, 39u, 39u, 3u, 3u, 0u, 0u);// mov tlbc, r3
    out[i++] = 0x300009E7009E7000ULL;                                              // thrend
    out[i++] = 0x100009E7009E7000ULL;                                              // nop (delay slot 1)
    out[i++] = 0x500009E7009E7000ULL;                                              // nop; sb_unlock (delay slot 2)
    out[i++] = 0x100009E7009E7000ULL;                                              // nop
}

static void WriteSolidFragShader(u64 *out, u32 argbColor)
{
    // Exact Broadcom VideoCore IV QPU instruction encodings (Table 23/24):
    //   NOP       (sig=1 = no signal): 0x100009E7_009E7000
    //   SBWAIT    (sig=4):             0x400009E7_009E7000
    //   THREND    (sig=3):             0x300009E7_009E7000
    //   SB_UNLOCK (sig=5):             0x500009E7_009E7000
    //   LDI tlbc  (sig=14, cond_add=1<<17, waddr_add=45<<6, waddr_mul=39): 0xE0020B67_imm32
    out[0] = 0x400009E7009E7000ULL;                  // sbwait
    out[1] = ((u64)0xE0020B67u << 32) | argbColor;   // ldi tlbc, argbColor
    out[2] = 0x300009E7009E7000ULL;                  // thrend
    out[3] = 0x100009E7009E7000ULL;                  // nop (delay slot 1)
    out[4] = 0x500009E7009E7000ULL;                  // nop; sb_unlock (delay slot 2)
    out[5] = 0x100009E7009E7000ULL;                  // nop
}

CKernel::CKernel(void)
:   m_Screen(m_Options.GetWidth(), m_Options.GetHeight()),
    m_Timer(&m_Interrupt),
    m_Logger(m_Options.GetLogLevel(), &m_Timer)
{
    m_ActLED.Blink(3);
}

CKernel::~CKernel(void)
{
}

boolean CKernel::Initialize(void)
{
    boolean bOK = TRUE;
    if (bOK) bOK = m_Screen.Initialize();
    if (bOK) bOK = m_Serial.Initialize(115200);
    if (bOK)
    {
        CDevice *pTarget = m_DeviceNameService.GetDevice(m_Options.GetLogDevice(), FALSE);
        if (!pTarget) pTarget = &m_Screen;
        bOK = m_Logger.Initialize(pTarget);
    }
    if (bOK) bOK = m_Interrupt.Initialize();
    if (bOK) bOK = m_Timer.Initialize();
    return bOK;
}

TShutdownMode CKernel::Run(void)
{
    m_Logger.Write("v3d", LogNotice, "=== ConsoleOS V3D Probe (Marco 1) ===");

    CBcmPropertyTags Tags;
    boolean bQpuOk = EnableQPU(Tags);
    m_Logger.Write("v3d", LogNotice, "PROPTAG_ENABLE_QPU: %s", bQpuOk ? "OK" : "FAILED");

    u32 nIdent0 = read32(V3D_IDENT0);
    u32 nIdent1 = read32(V3D_IDENT1);
    u32 nIdent2 = read32(V3D_IDENT2);
    m_Logger.Write("v3d", LogNotice, "IDENT0=0x%08X (expect 0x02443356)", nIdent0);
    m_Logger.Write("v3d", LogNotice, "IDENT1=0x%08X  IDENT2=0x%08X", nIdent1, nIdent2);

    if (nIdent0 != 0x02443356u)
    {
        m_Logger.Write("v3d", LogError, "V3D hardware not responding!");
        return ShutdownHalt;
    }

    // Allocate 4 MB uncached coherent GPU buffer for FB + tile alloc + shader + verts + CLs
    const u32 nGpuBufSize = 4u * 1024u * 1024u;
    u32 nBusBase = 0;
    u32 nHandle = AllocGpuMem(Tags, nGpuBufSize, 4096u, nBusBase);
    if (!nHandle || !nBusBase)
    {
        m_Logger.Write("v3d", LogError, "GPU memory allocation failed!");
        return ShutdownHalt;
    }
    u8 *pArmBase = (u8 *)(uintptr)BusToArm(nBusBase);
    m_Logger.Write("v3d", LogNotice, "GPU mem handle=0x%X bus=0x%08X arm=0x%08X",
                   nHandle, nBusBase, (u32)(uintptr)pArmBase);

    // Partition buffer (all 4KB-aligned for simplicity)
    const u32 offFB       = 0x000000u; // 640*480*4 = 1,228,800 bytes
    const u32 offTileAlloc= 0x180000u; // 1 MB tile allocation memory
    const u32 offTileState= 0x280000u; // TILE_W * TILE_H * 48 bytes
    const u32 offBinCL    = 0x290000u; // Binner control list
    const u32 offRenCL    = 0x2A0000u; // Renderer control list
    const u32 offShaderA  = 0x2B0000u; // QPU frag shader A (orange, close Z=0.2)
    const u32 offShaderB  = 0x2B0400u; // QPU frag shader B (cyan, far Z=0.8)
    const u32 offUniforms = 0x2B1000u; // Uniforms (unused for ldi)
    const u32 offVertsA   = 0x2B2000u; // Triangle A (textured, Z=0.2)
    const u32 offVertsB   = 0x2B2100u; // Triangle B (solid, Z=0.8)
    const u32 offNVStateA = 0x2B3000u; // NV shader state A
    const u32 offNVStateB = 0x2B3100u; // NV shader state B
    const u32 offTex      = 0x2C0000u; // 32x32 linear RGBA8888 checkerboard texture

    // 0. Build 32x32 checkerboard texture (white & mid-gray, 4x4 texel squares)
    u32 *pTex = (u32 *)(pArmBase + offTex);
    for (u32 ty = 0; ty < 32; ty++)
    {
        for (u32 tx = 0; tx < 32; tx++)
        {
            u32 chk = ((tx >> 2) ^ (ty >> 2)) & 1u;
            pTex[ty * 32 + tx] = chk ? 0xFFFFFFFFu : 0xFF808080u;
        }
    }

    // 0b. Write TMU0 texture config uniforms (VideoCore IV Table 29: Texture P0/P1/P2/P3)
    //     Linear RGBA8888 (type=16 -> P0 bits [7:4] = 0 | P0 bit 31 = 1? Wait:
    //     In VideoCore IV: P0[31:12] = base addr >> 12, P0[11:8] = miplevels (0),
    //                      P0[7:4] = type (0 = RGBA8888, 16 = RGBA8888_LINEAR -> type=16 puts bit 0 in P1[31]!).
    //     Broadcom Table 29 exact layout:
    //       P0 = (busAddr & ~0xFFFu) | (0u << 8) | (0u << 4) | 0u;  // cswidth=0, miplevels=0, type_lo=0
    //       P1 = (1u << 31) | (32u << 20) | (32u << 8) | (1u << 7) | (1u << 4) | (0u << 2) | 0u;
    //            bit 31 = type_hi (1 -> type 16 = linear RGBA8888!)
    //            [30:20] = height (32), [18:8] = width (32)
    //            [7] = mag_filt (1=nearest), [6:4] = min_filt (1=nearest), [3:2] = wrap_t, [1:0] = wrap_s
    u32 *pUni = (u32 *)(pArmBase + offUniforms);
    pUni[0] = ((nBusBase + offTex) & 0xFFFFF000u) | (0u << 8) | (0u << 4);
    pUni[1] = (1u << 31) | (32u << 20) | (32u << 8) | (1u << 7) | (1u << 4);
    pUni[2] = 0u;
    pUni[3] = 0u;

    // 1. Triangle A = Marco 5 TEXEL0 * SHADE shader; Triangle B = solid orange
    WriteTexShadeFragShader((u64 *)(pArmBase + offShaderA));
    WriteSolidFragShader((u64 *)(pArmBase + offShaderB), 0xFFFF6622u);

    // 2. Write 2 overlapping pre-transformed triangles at different Z depths:
    //    Triangle A (textured+shaded, stride=32, num_vary=5): R,G,B,S,T
    u8 *vp = pArmBase + offVertsA;
    // Top: RED (1, 0, 0), UV (0.5, 0.0)
    vp = ClU16(vp, 280u << 4); vp = ClU16(vp, 90u << 4);  vp = ClFloat(vp, 0.2f); vp = ClFloat(vp, 1.0f);
    vp = ClFloat(vp, 1.0f); vp = ClFloat(vp, 0.0f); vp = ClFloat(vp, 0.0f);
    vp = ClFloat(vp, 0.5f); vp = ClFloat(vp, 0.0f);
    // Bottom-left: GREEN (0, 1, 0), UV (0.0, 1.0)
    vp = ClU16(vp, 110u << 4); vp = ClU16(vp, 390u << 4); vp = ClFloat(vp, 0.2f); vp = ClFloat(vp, 1.0f);
    vp = ClFloat(vp, 0.0f); vp = ClFloat(vp, 1.0f); vp = ClFloat(vp, 0.0f);
    vp = ClFloat(vp, 0.0f); vp = ClFloat(vp, 1.0f);
    // Bottom-right: BLUE (0, 0, 1), UV (1.0, 1.0)
    vp = ClU16(vp, 430u << 4); vp = ClU16(vp, 390u << 4); vp = ClFloat(vp, 0.2f); vp = ClFloat(vp, 1.0f);
    vp = ClFloat(vp, 0.0f); vp = ClFloat(vp, 0.0f); vp = ClFloat(vp, 1.0f);
    vp = ClFloat(vp, 1.0f); vp = ClFloat(vp, 1.0f);

    //    Triangle B (solid, stride=12): Z = 0.8 (BACK, overlaps right half of Triangle A)
    vp = pArmBase + offVertsB;
    vp = ClU16(vp, 360u << 4); vp = ClU16(vp, 60u << 4);  vp = ClFloat(vp, 0.8f); vp = ClFloat(vp, 1.0f);
    vp = ClU16(vp, 210u << 4); vp = ClU16(vp, 420u << 4); vp = ClFloat(vp, 0.8f); vp = ClFloat(vp, 1.0f);
    vp = ClU16(vp, 540u << 4); vp = ClU16(vp, 420u << 4); vp = ClFloat(vp, 0.8f); vp = ClFloat(vp, 1.0f);

    // 3. Write NV Shader State Records (16 bytes each)
    u8 *sp = pArmBase + offNVStateA;
    sp = ClU8(sp, 0u); sp = ClU8(sp, 32u); sp = ClU8(sp, 4u); sp = ClU8(sp, 5u); // stride=32, 4 uniforms, 5 varyings (R,G,B,S,T)
    sp = ClU32(sp, nBusBase + offShaderA);
    sp = ClU32(sp, nBusBase + offUniforms);
    sp = ClU32(sp, nBusBase + offVertsA);

    sp = pArmBase + offNVStateB;
    sp = ClU8(sp, 0u); sp = ClU8(sp, 12u); sp = ClU8(sp, 0u); sp = ClU8(sp, 0u);
    sp = ClU32(sp, nBusBase + offShaderB);
    sp = ClU32(sp, nBusBase + offUniforms);
    sp = ClU32(sp, nBusBase + offVertsB);

    // 4. Build Binner Control List (with hardware Z-buffer enabled!)
    //    Draw BACK (Z=0.8 green) SECOND so we prove hardware Z-test rejects it behind FRONT (Z=0.2 orange)!
    u8 *bp = pArmBase + offBinCL;
    bp = ClU8(bp, V3D_CL_TILE_BINNING_CFG);
    bp = ClU32(bp, nBusBase + offTileAlloc);
    bp = ClU32(bp, 0x100000u);
    bp = ClU32(bp, nBusBase + offTileState);
    bp = ClU8(bp, TILE_W);
    bp = ClU8(bp, TILE_H);
    bp = ClU8(bp, 0x04u);                  // bit 2 = auto-init tile state data array

    bp = ClU8(bp, V3D_CL_START_TILE_BINNING);

    bp = ClU8(bp, V3D_CL_CLIP_WINDOW);
    bp = ClU16(bp, 0u); bp = ClU16(bp, 0u);
    bp = ClU16(bp, FB_W); bp = ClU16(bp, FB_H);

    // CFG_BITS byte 0: enable fwd+rev facing (0x03)
    // CFG_BITS byte 1: depth test func LEQUAL (3 << 4 = 0x30) | Z updates enable (1 << 7 = 0x80) = 0xB0
    bp = ClU8(bp, V3D_CL_CFG_BITS);
    bp = ClU8(bp, 0x03u);
    bp = ClU8(bp, 0xB0u);
    bp = ClU8(bp, 0x00u);

    bp = ClU8(bp, V3D_CL_VIEWPORT_OFFSET);
    bp = ClU16(bp, 0u); bp = ClU16(bp, 0u);

    // Draw FRONT triangle (orange, Z=0.2) FIRST
    bp = ClU8(bp, V3D_CL_NV_SHADER_STATE);
    bp = ClU32(bp, nBusBase + offNVStateA);
    bp = ClU8(bp, V3D_CL_VERTEX_ARRAY_PRIMS);
    bp = ClU8(bp, 4u); bp = ClU32(bp, 3u); bp = ClU32(bp, 0u);

    // Draw BACK triangle (green, Z=0.8) SECOND — Z-buffer must keep orange IN FRONT!
    bp = ClU8(bp, V3D_CL_NV_SHADER_STATE);
    bp = ClU32(bp, nBusBase + offNVStateB);
    bp = ClU8(bp, V3D_CL_VERTEX_ARRAY_PRIMS);
    bp = ClU8(bp, 4u); bp = ClU32(bp, 3u); bp = ClU32(bp, 0u);

    bp = ClU8(bp, V3D_CL_FLUSH_ALL);
    u32 nBinCLSize = (u32)(bp - (pArmBase + offBinCL));

    // 5. Build Renderer Control List (dark blue clear in Circle ARGB: R=18, G=30, B=60)
    u8 *rp = pArmBase + offRenCL;
    rp = ClU8(rp, V3D_CL_CLEAR_COLORS);
    rp = ClU32(rp, 0xFF183060u);           // clear color dark blue
    rp = ClU32(rp, 0xFF183060u);           // clear color dark blue
    rp = ClU32(rp, 0x00FFFFFFu);           // clear Z = max (1.0)
    rp = ClU8(rp, 0u);                     // clear stencil

    rp = ClU8(rp, V3D_CL_TILE_RENDER_CFG);
    rp = ClU32(rp, nBusBase + offFB);      // memory address
    rp = ClU16(rp, FB_W);                  // width
    rp = ClU16(rp, FB_H);                  // height
    rp = ClU8(rp, 0x04u);                  // RGBA8888 (fmt=1 -> bits [3:2] = 01 = 0x04)
    rp = ClU8(rp, 0x00u);

    rp = ClU8(rp, V3D_CL_TILE_COORDS);
    rp = ClU8(rp, 0u); rp = ClU8(rp, 0u);
    rp = ClU8(rp, V3D_CL_STORE_TILE_BUF_GEN);
    rp = ClU16(rp, 0u); rp = ClU32(rp, 0u);

    for (u32 ty = 0; ty < TILE_H; ty++)
    {
        for (u32 tx = 0; tx < TILE_W; tx++)
        {
            rp = ClU8(rp, V3D_CL_TILE_COORDS);
            rp = ClU8(rp, (u8)tx);
            rp = ClU8(rp, (u8)ty);

            rp = ClU8(rp, V3D_CL_BRANCH_TO_SUB_LIST);
            rp = ClU32(rp, nBusBase + offTileAlloc + (ty * TILE_W + tx) * 32u);

            if (tx == TILE_W - 1 && ty == TILE_H - 1)
                rp = ClU8(rp, 25u);        // STORE_MS_RESOLVED_AND_END
            else
                rp = ClU8(rp, V3D_CL_STORE_MS_RESOLVED);
        }
    }
    u32 nRenCLSize = (u32)(rp - (pArmBase + offRenCL));

    // Ensure ARM caches are completely flushed to DRAM before V3D reads control lists
    CleanAndInvalidateDataCacheRange((uintptr)pArmBase, nGpuBufSize);

    // Check V3D control list reset & status
    write32(V3D_CT0CS, (1u << 15));        // reset CT0
    write32(V3D_CT1CS, (1u << 15));        // reset CT1
    DataSyncBarrier();
    write32(V3D_L2CACTL, (1u << 2));       // clear L2 cache
    write32(V3D_SLCACTL, 0x0F0F0F0Fu);     // clear slices caches
    write32(V3D_BFC, 1u);                  // clear BFC
    write32(V3D_RFC, 1u);                  // clear RFC
    write32(V3D_ERRSTAT, 0xFFFFFFFFu);     // clear any stale errors
    DataSyncBarrier();

    u32 nSpinMax = 5000000u;
    u32 t0 = m_Timer.GetClockTicks();

    // 6. Run Binner (CT0)
    write32(V3D_CT0CA, nBusBase + offBinCL);
    DataSyncBarrier();
    write32(V3D_CT0EA, nBusBase + offBinCL + nBinCLSize);
    DataSyncBarrier();
    u32 nSpin = 0;
    while (read32(V3D_BFC) == 0 && ++nSpin < nSpinMax) {}
    u32 t1 = m_Timer.GetClockTicks();
    u32 nBfc = read32(V3D_BFC);

    m_Logger.Write("v3d", LogNotice, "CT0 BFC=%u t=%uus CS=%08X", nBfc, t1 - t0, read32(V3D_CT0CS));
    m_Logger.Write("v3d", LogNotice, "CT0 CA=%08X EA=%08X", read32(V3D_CT0CA), read32(V3D_CT0EA));

    // 7. Run Renderer (CT1)
    write32(V3D_CT1CA, nBusBase + offRenCL);
    DataSyncBarrier();
    write32(V3D_CT1EA, nBusBase + offRenCL + nRenCLSize);
    DataSyncBarrier();
    nSpin = 0;
    while (read32(V3D_RFC) == 0 && ++nSpin < nSpinMax) {}
    u32 t2 = m_Timer.GetClockTicks();
    u32 nRfc = read32(V3D_RFC);

    m_Logger.Write("v3d", LogNotice, "CT1 RFC=%u t=%uus CS=%08X", nRfc, t2 - t1, read32(V3D_CT1CS));
    m_Logger.Write("v3d", LogNotice, "CT1 CA=%08X EA=%08X", read32(V3D_CT1CA), read32(V3D_CT1EA));
    m_Logger.Write("v3d", LogNotice, "PCS=%08X DBGE=%08X", read32(V3D_PCS), read32(V3D_DBGE));
    m_Logger.Write("v3d", LogNotice, "ERRSTAT=%08X", read32(V3D_ERRSTAT));

    CleanAndInvalidateDataCacheRange((uintptr)(pArmBase + offFB), FB_W * FB_H * 4u);

    // 8. Blit GPU framebuffer (640x480) to HDMI screen center
    const u32 *pSrc = (const u32 *)(pArmBase + offFB);
    u32 nScrW = m_Screen.GetWidth();
    u32 nScrH = m_Screen.GetHeight();
    u32 nOx = (nScrW > FB_W) ? ((nScrW - FB_W) / 2) : 0;
    u32 nOy = (nScrH > FB_H) ? ((nScrH - FB_H) / 2) : 0;
    if (nOy + FB_H > nScrH) nOy = 0;

    u32 nNonZero = 0;
    for (u32 y = 0; y < FB_H && (nOy + y) < nScrH; y++)
    {
        for (u32 x = 0; x < FB_W && (nOx + x) < nScrW; x++)
        {
            u32 abgr = pSrc[y * FB_W + x];
            if (abgr != 0) nNonZero++;
            // Swap R <-> B for Circle ARGB screen format
            u32 argb = (abgr & 0xFF00FF00u)
                     | ((abgr & 0x00FF0000u) >> 16)
                     | ((abgr & 0x000000FFu) << 16);
            m_Screen.SetPixel(nOx + x, nOy + y, argb);
        }
    }
    m_Logger.Write("v3d", LogNotice, "Non-zero pixels written by GPU: %u / %u", nNonZero, FB_W * FB_H);
    m_Logger.Write("v3d", LogNotice, "Marco 5: CHECKERBOARD * RGB (RED top, GREEN BL, BLUE BR) over solid!");

    FreeGpuMem(Tags, nHandle);
    return ShutdownHalt;
}
