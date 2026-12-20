/*
 * igfx_d3d_rast.c - OS-independent, integer-only DX7-class fixed-function
 *                   software rasterizer for igfx2kd.dll and host unit tests.
 *
 * Zero float/double types, zero libgcc 64-bit division helpers (__udivdi3),
 * zero CRT calls. Compiles cleanly under i686/x86_64 freestanding kernel
 * builds and host gcc -fsanitize=address,undefined.
 */
#include "igfx_d3d_rast.h"

/* ---- Self-contained D3D7 constants (matches inc/d3dnthal.h) ------------- */

#define R_D3D_OK                      ((int32_t)0)
#define R_D3DERR_COMMAND_UNPARSED     ((int32_t)0x88760384U)
#define R_D3DERR_TOOMANYOPERATIONS    ((int32_t)0x8876081DU)
#define R_D3DERR_UNSUPPORTEDCOLOROP   ((int32_t)0x88760819U)
#define R_D3DERR_UNSUPPORTEDALPHAOP   ((int32_t)0x8876081CU)
#define R_D3DERR_UNSUPPORTEDCOLORARG  ((int32_t)0x8876081AU)
#define R_D3DERR_UNSUPPORTEDALPHAARG  ((int32_t)0x8876081BU)
#define R_D3DERR_INVALIDCALL          ((int32_t)0x8876086CU)

#define R_D3DFVF_POSITION_MASK        0x0000000EU
#define R_D3DFVF_XYZ                  0x00000002U
#define R_D3DFVF_XYZRHW               0x00000004U
#define R_D3DFVF_NORMAL               0x00000010U
#define R_D3DFVF_RESERVED1            0x00000020U
#define R_D3DFVF_DIFFUSE              0x00000040U
#define R_D3DFVF_SPECULAR             0x00000080U
#define R_D3DFVF_TEXCOUNT_MASK        0x00000F00U
#define R_D3DFVF_TEXCOUNT_SHIFT       8

#define R_D3DCLEAR_TARGET             0x00000001U
#define R_D3DCLEAR_ZBUFFER            0x00000002U

#define R_DP2OP_POINTS                1
#define R_DP2OP_INDEXEDLINELIST       2
#define R_DP2OP_INDEXEDTRIANGLELIST   3
#define R_DP2OP_RENDERSTATE           8
#define R_DP2OP_LINELIST              15
#define R_DP2OP_LINESTRIP             16
#define R_DP2OP_INDEXEDLINESTRIP      17
#define R_DP2OP_TRIANGLELIST          18
#define R_DP2OP_TRIANGLESTRIP         19
#define R_DP2OP_INDEXEDTRIANGLESTRIP  20
#define R_DP2OP_TRIANGLEFAN           21
#define R_DP2OP_INDEXEDTRIANGLEFAN    22
#define R_DP2OP_TRIANGLEFAN_IMM       23
#define R_DP2OP_LINELIST_IMM          24
#define R_DP2OP_TEXTURESTAGESTATE     25
#define R_DP2OP_INDEXEDTRIANGLELIST2  26
#define R_DP2OP_INDEXEDLINELIST2      27
#define R_DP2OP_VIEWPORTINFO          28
#define R_DP2OP_WINFO                 29
#define R_DP2OP_SETPALETTE            30
#define R_DP2OP_UPDATEPALETTE         31
#define R_DP2OP_ZRANGE                32
#define R_DP2OP_SETMATERIAL           33
#define R_DP2OP_SETLIGHT              34
#define R_DP2OP_CREATELIGHT           35
#define R_DP2OP_SETTRANSFORM          36
#define R_DP2OP_TEXBLT                38
#define R_DP2OP_STATESET              39
#define R_DP2OP_SETPRIORITY           40
#define R_DP2OP_SETRENDERTARGET       41
#define R_DP2OP_CLEAR                 42
#define R_DP2OP_SETTEXLOD             43
#define R_DP2OP_SETCLIPPLANE          44

#define R_RS_ZENABLE                  7U
#define R_RS_FILLMODE                 8U
#define R_RS_SHADEMODE                9U
#define R_RS_ZWRITEENABLE             14U
#define R_RS_ALPHATESTENABLE          15U
#define R_RS_SRCBLEND                 19U
#define R_RS_DESTBLEND                20U
#define R_RS_CULLMODE                 22U
#define R_RS_ZFUNC                    23U
#define R_RS_ALPHAREF                 24U
#define R_RS_ALPHAFUNC                25U
#define R_RS_ALPHABLENDENABLE         27U
#define R_RS_SPECULARENABLE           29U
#define R_RS_TEXTUREFACTOR            60U

#define R_FILL_POINT                  1U
#define R_FILL_WIREFRAME              2U
#define R_FILL_SOLID                  3U

#define R_SHADE_FLAT                  1U
#define R_SHADE_GOURAUD               2U

#define R_CULL_NONE                   1U
#define R_CULL_CW                     2U
#define R_CULL_CCW                    3U

#define R_BLEND_ZERO                  1U
#define R_BLEND_ONE                   2U
#define R_BLEND_SRCCOLOR              3U
#define R_BLEND_INVSRCCOLOR           4U
#define R_BLEND_SRCALPHA              5U
#define R_BLEND_INVSRCALPHA           6U
#define R_BLEND_DESTALPHA             7U
#define R_BLEND_INVDESTALPHA          8U
#define R_BLEND_DESTCOLOR             9U
#define R_BLEND_INVDESTCOLOR          10U
#define R_BLEND_SRCALPHASAT           11U

#define R_CMP_NEVER                   1U
#define R_CMP_LESS                    2U
#define R_CMP_EQUAL                   3U
#define R_CMP_LESSEQUAL               4U
#define R_CMP_GREATER                 5U
#define R_CMP_NOTEQUAL                6U
#define R_CMP_GREATEREQUAL            7U
#define R_CMP_ALWAYS                  8U

#define R_TADDRESS_WRAP               1U
#define R_TADDRESS_MIRROR             2U
#define R_TADDRESS_CLAMP              3U
#define R_TADDRESS_BORDER             4U

#define R_TSS_TEXTUREMAP              0U
#define R_TSS_COLOROP                 1U
#define R_TSS_COLORARG1               2U
#define R_TSS_COLORARG2               3U
#define R_TSS_ALPHAOP                 4U
#define R_TSS_ALPHAARG1               5U
#define R_TSS_ALPHAARG2               6U
#define R_TSS_ADDRESS                 12U
#define R_TSS_ADDRESSU                13U
#define R_TSS_ADDRESSV                14U
#define R_TSS_BORDERCOLOR             15U

#define R_TOP_DISABLE                 1U
#define R_TOP_SELECTARG1              2U
#define R_TOP_SELECTARG2              3U
#define R_TOP_MODULATE                4U
#define R_TOP_MODULATE2X              5U
#define R_TOP_MODULATE4X              6U
#define R_TOP_ADD                     7U
#define R_TOP_ADDSIGNED               8U
#define R_TOP_SUBTRACT                10U
#define R_TOP_BLENDDIFFUSEALPHA       12U
#define R_TOP_BLENDTEXTUREALPHA       13U
#define R_TOP_BLENDFACTORALPHA        14U

#define R_TA_SELECTMASK               0x0FU
#define R_TA_DIFFUSE                  0x00U
#define R_TA_CURRENT                  0x01U
#define R_TA_TEXTURE                  0x02U
#define R_TA_TFACTOR                  0x03U
#define R_TA_SPECULAR                 0x04U
#define R_TA_COMPLEMENT               0x10U
#define R_TA_ALPHAREPLICATE           0x20U

/* ---- Freestanding helpers (zero CRT / zero libgcc) ---------------------- */

static void rast_zero(void *ptr, uint32_t bytes) {
    uint8_t *p = (uint8_t *)ptr;
    while (bytes--) {
        *p++ = 0;
    }
}

static __inline uint32_t rast_rd_u16(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static __inline uint32_t rast_rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static __inline int32_t rast_rd_i32(const uint8_t *p) {
    return (int32_t)rast_rd_u32(p);
}

static __inline uint32_t rast_clamp_u8(int32_t v) {
    if (v < 0) return 0U;
    if (v > 255) return 255U;
    return (uint32_t)v;
}

/* Portable unsigned 64-bit division (never emits __udivdi3 on 32-bit i586) */
#if !defined(__x86_64__) && !defined(_WIN64)
static uint64_t igfx_udiv64(uint64_t num, uint64_t den) {
    uint64_t quot = 0ULL;
    uint64_t rem = 0ULL;
    int i;
    if (den == 0ULL) {
        return 0ULL;
    }
    if (num < den) {
        return 0ULL;
    }
    if ((den >> 32) == 0ULL && (num >> 32) == 0ULL) {
        return (uint64_t)((uint32_t)num / (uint32_t)den);
    }
    for (i = 63; i >= 0; i--) {
        rem = (rem << 1) | ((num >> i) & 1ULL);
        if (rem >= den) {
            rem -= den;
            quot |= (1ULL << i);
        }
    }
    return quot;
}
#endif

static int64_t igfx_sdiv64(int64_t num, int64_t den) {
#if defined(__x86_64__) || defined(_WIN64)
    if (den == 0LL) return 0LL;
    return num / den;
#else
    int neg = 0;
    uint64_t un, ud, uq;
    if (den == 0LL) {
        return 0LL;
    }
    if (num < 0LL) {
        neg ^= 1;
        un = (uint64_t)(-(num + 1LL)) + 1ULL;
    } else {
        un = (uint64_t)num;
    }
    if (den < 0LL) {
        neg ^= 1;
        ud = (uint64_t)(-(den + 1LL)) + 1ULL;
    } else {
        ud = (uint64_t)den;
    }
    uq = igfx_udiv64(un, ud);
    if (neg) {
        return (int64_t)(0ULL - uq);
    }
    return (int64_t)uq;
#endif
}

/* ---- Integer-only IEEE-754 float32 conversion helpers ------------------- */

static int igfx_f32_is_finite(uint32_t bits) {
    return ((bits >> 23) & 0xFFU) != 0xFFU;
}

int32_t igfx_f32_to_fx(uint32_t bits, int fracBits, int32_t clampAbs) {
    uint32_t sign = bits >> 31;
    uint32_t expRaw = (bits >> 23) & 0xFFU;
    uint32_t mant = bits & 0x007FFFFFU;
    int32_t shift;
    uint64_t val;
    int32_t res;

    if (expRaw == 0U) {
        return 0;
    }
    if (expRaw == 0xFFU) {
        if (mant != 0U) {
            return 0; /* NaN */
        }
        return sign ? -clampAbs : clampAbs;
    }
    val = (uint64_t)(0x00800000U | mant);
    shift = (int)expRaw - 127 - 23 + fracBits;
    if (shift >= 0) {
        if (shift > 39) {
            return sign ? -clampAbs : clampAbs;
        }
        val <<= shift;
    } else {
        int rsh = -shift;
        if (rsh >= 64) {
            return 0;
        }
        val >>= rsh;
    }
    if (val > (uint64_t)(uint32_t)clampAbs) {
        res = clampAbs;
    } else {
        res = (int32_t)val;
    }
    return sign ? -res : res;
}

uint32_t igfx_f32_to_z24(uint32_t bits) {
    int32_t z;
    if ((bits & 0x80000000U) != 0U) {
        return 0U;
    }
    if (((bits >> 23) & 0xFFU) == 0xFFU) {
        return ((bits & 0x007FFFFFU) != 0U) ? 0U : 0x00FFFFFFU;
    }
    z = igfx_f32_to_fx(bits, 24, 0x00FFFFFF);
    if (z < 0) return 0U;
    if (z > 0x00FFFFFF) return 0x00FFFFFFU;
    return (uint32_t)z;
}

uint32_t igfx_f32_to_z16(uint32_t bits) {
    return igfx_f32_to_z24(bits) >> 8;
}

/* Convert positive IEEE-754 float32 bits scaled by 2^(scaleExp - maxExp) into [0, 16384] */
static int32_t igfx_f32_rel_w(uint32_t bits, int32_t targetExp) {
    uint32_t expRaw = (bits >> 23) & 0xFFU;
    uint32_t mant = bits & 0x007FFFFFU;
    int32_t shift;
    uint32_t val;

    if ((bits & 0x80000000U) != 0U || expRaw == 0U || expRaw == 0xFFU) {
        return 0;
    }
    shift = (int32_t)expRaw - targetExp - 9; /* 14-bit mantissa => 2^14 = 16384 */
    val = 0x00800000U | mant;
    if (shift >= 0) {
        if (shift > 8) return 16384;
        val <<= shift;
        if (val > 16384U) val = 16384U;
    } else {
        int32_t rsh = -shift;
        if (rsh >= 32) return 0;
        val >>= rsh;
    }
    return (int32_t)val;
}

/* ---- State & dirty-rect helpers ----------------------------------------- */

void igfx_d3d_dirty_reset(IGFX_D3D_STATE *st) {
    if (!st) return;
    st->dirtyValid = 0U;
    st->dirtyL = 0;
    st->dirtyT = 0;
    st->dirtyR = 0;
    st->dirtyB = 0;
}

void igfx_d3d_dirty_add(IGFX_D3D_STATE *st, int32_t l, int32_t t, int32_t r, int32_t b) {
    if (!st || l >= r || t >= b) {
        return;
    }
    if (!st->dirtyValid) {
        st->dirtyL = l;
        st->dirtyT = t;
        st->dirtyR = r;
        st->dirtyB = b;
        st->dirtyValid = 1U;
    } else {
        if (l < st->dirtyL) st->dirtyL = l;
        if (t < st->dirtyT) st->dirtyT = t;
        if (r > st->dirtyR) st->dirtyR = r;
        if (b > st->dirtyB) st->dirtyB = b;
    }
}

void igfx_d3d_state_init(IGFX_D3D_STATE *st, uint32_t rtW, uint32_t rtH, int hasZ) {
    if (!st) return;
    rast_zero(st, (uint32_t)sizeof(*st));
    st->rs[R_RS_ZENABLE]          = hasZ ? 1U : 0U;
    st->rs[R_RS_FILLMODE]         = R_FILL_SOLID;
    st->rs[R_RS_SHADEMODE]        = R_SHADE_GOURAUD;
    st->rs[R_RS_ZWRITEENABLE]     = 1U;
    st->rs[R_RS_ALPHATESTENABLE]  = 0U;
    st->rs[R_RS_SRCBLEND]         = R_BLEND_ONE;
    st->rs[R_RS_DESTBLEND]        = R_BLEND_ZERO;
    st->rs[R_RS_CULLMODE]         = R_CULL_CCW;
    st->rs[R_RS_ZFUNC]            = R_CMP_LESSEQUAL;
    st->rs[R_RS_ALPHAREF]         = 0U;
    st->rs[R_RS_ALPHAFUNC]        = R_CMP_ALWAYS;
    st->rs[R_RS_ALPHABLENDENABLE] = 0U;
    st->rs[R_RS_SPECULARENABLE]   = 0U;
    st->rs[R_RS_TEXTUREFACTOR]    = 0xFFFFFFFFU;

    st->tss0[R_TSS_TEXTUREMAP]    = 0U;
    st->tss0[R_TSS_COLOROP]       = R_TOP_MODULATE;
    st->tss0[R_TSS_COLORARG1]     = R_TA_TEXTURE;
    st->tss0[R_TSS_COLORARG2]     = R_TA_CURRENT;
    st->tss0[R_TSS_ALPHAOP]       = R_TOP_SELECTARG1;
    st->tss0[R_TSS_ALPHAARG1]     = R_TA_TEXTURE;
    st->tss0[R_TSS_ALPHAARG2]     = R_TA_CURRENT;
    st->tss0[R_TSS_ADDRESSU]      = R_TADDRESS_WRAP;
    st->tss0[R_TSS_ADDRESSV]      = R_TADDRESS_WRAP;
    st->tss0[R_TSS_BORDERCOLOR]   = 0x00000000U;

    st->vpX = 0U;
    st->vpY = 0U;
    st->vpW = rtW;
    st->vpH = rtH;
    st->zMin24 = 0U;
    st->zMax24 = 0x00FFFFFFU;
}

/* ---- FVF decoding ------------------------------------------------------- */

uint32_t igfx_d3d_fvf_stride(uint32_t fvf) {
    uint32_t pos = fvf & R_D3DFVF_POSITION_MASK;
    uint32_t stride = 0U;
    uint32_t texCount, i;

    if (pos == R_D3DFVF_XYZRHW) {
        stride = 16U;
    } else if (pos == R_D3DFVF_XYZ) {
        stride = 12U;
    } else {
        return 0U;
    }
    if (fvf & R_D3DFVF_NORMAL)    stride += 12U;
    if (fvf & R_D3DFVF_RESERVED1) stride += 4U;
    if (fvf & R_D3DFVF_DIFFUSE)   stride += 4U;
    if (fvf & R_D3DFVF_SPECULAR)  stride += 4U;

    texCount = (fvf & R_D3DFVF_TEXCOUNT_MASK) >> R_D3DFVF_TEXCOUNT_SHIFT;
    if (texCount > 8U) {
        return 0U;
    }
    for (i = 0U; i < texCount; i++) {
        uint32_t code = (fvf >> (16U + i * 2U)) & 3U;
        switch (code) {
        case 0U: stride += 8U;  break; /* TEXCOORDSIZE2 */
        case 1U: stride += 12U; break; /* TEXCOORDSIZE3 */
        case 2U: stride += 16U; break; /* TEXCOORDSIZE4 */
        case 3U: stride += 4U;  break; /* TEXCOORDSIZE1 */
        }
    }
    return stride;
}

static void igfx_decode_vert(
    const uint8_t *vtxBase,
    uint32_t stride,
    uint32_t fvf,
    uint32_t idx,
    IGFX_D3D_VERT *out)
{
    const uint8_t *p = vtxBase + (uint64_t)idx * (uint64_t)stride;
    uint32_t pos = fvf & R_D3DFVF_POSITION_MASK;
    uint32_t off;
    uint32_t sxBits, syBits, szBits, rhwBits;
    uint32_t texCount;

    if (pos != R_D3DFVF_XYZRHW) {
        out->valid = 0;
        return;
    }

    sxBits  = rast_rd_u32(p + 0);
    syBits  = rast_rd_u32(p + 4);
    szBits  = rast_rd_u32(p + 8);
    rhwBits = rast_rd_u32(p + 12);
    if (!igfx_f32_is_finite(sxBits) || !igfx_f32_is_finite(syBits)) {
        out->valid = 0;
        return;
    }

    /* Screen coords in 28.4 fixed-point, clamped to +/-16384 px to avoid edge overflow */
    out->sx4 = igfx_f32_to_fx(sxBits, 4, 16384 * 16);
    out->sy4 = igfx_f32_to_fx(syBits, 4, 16384 * 16);
    out->sz24 = igfx_f32_to_z24(szBits);
    out->rhwBits = rhwBits;
    out->rhw16 = igfx_f32_to_fx(rhwBits, 16, 0x00FFFFFF);
    if (out->rhw16 < 0) {
        out->rhw16 = 0;
    }
    off = 16U;

    if (fvf & R_D3DFVF_RESERVED1) {
        off += 4U;
    }
    if (fvf & R_D3DFVF_DIFFUSE) {
        out->diffuse = rast_rd_u32(p + off);
        off += 4U;
    } else {
        out->diffuse = 0xFFFFFFFFU;
    }
    if (fvf & R_D3DFVF_SPECULAR) {
        out->specular = rast_rd_u32(p + off);
        off += 4U;
    } else {
        out->specular = 0x00000000U;
    }

    texCount = (fvf & R_D3DFVF_TEXCOUNT_MASK) >> R_D3DFVF_TEXCOUNT_SHIFT;
    if (texCount >= 1U) {
        uint32_t code0 = (fvf >> 16U) & 3U;
        uint32_t uBits = rast_rd_u32(p + off);
        out->u16 = igfx_f32_to_fx(uBits, 16, 0x00FFFFFF);
        if (code0 != 3U) { /* 2D, 3D, or 4D */
            uint32_t vBits = rast_rd_u32(p + off + 4U);
            out->v16 = igfx_f32_to_fx(vBits, 16, 0x00FFFFFF);
        } else {
            out->v16 = 0;
        }
    } else {
        out->u16 = 0;
        out->v16 = 0;
    }
    out->valid = 1;
}

/* ---- Pixel format pack / unpack ----------------------------------------- */

static __inline uint32_t igfx_unpack_pixel(const uint8_t *row, uint32_t x, uint32_t pf) {
    switch (pf) {
    case IGFX_PF_X8R8G8B8: {
        uint32_t p = ((const uint32_t *)row)[x];
        return 0xFF000000U | (p & 0x00FFFFFFU);
    }
    case IGFX_PF_A8R8G8B8:
        return ((const uint32_t *)row)[x];
    case IGFX_PF_R5G6B5: {
        uint32_t p = ((const uint16_t *)row)[x];
        uint32_t r = (p >> 11) & 0x1FU;
        uint32_t g = (p >> 5)  & 0x3FU;
        uint32_t b = p & 0x1FU;
        r = (r << 3) | (r >> 2);
        g = (g << 2) | (g >> 4);
        b = (b << 3) | (b >> 2);
        return 0xFF000000U | (r << 16) | (g << 8) | b;
    }
    case IGFX_PF_X1R5G5B5: {
        uint32_t p = ((const uint16_t *)row)[x];
        uint32_t r = (p >> 10) & 0x1FU;
        uint32_t g = (p >> 5)  & 0x1FU;
        uint32_t b = p & 0x1FU;
        r = (r << 3) | (r >> 2);
        g = (g << 3) | (g >> 2);
        b = (b << 3) | (b >> 2);
        return 0xFF000000U | (r << 16) | (g << 8) | b;
    }
    case IGFX_PF_A1R5G5B5: {
        uint32_t p = ((const uint16_t *)row)[x];
        uint32_t a = (p >> 15) ? 0xFFU : 0x00U;
        uint32_t r = (p >> 10) & 0x1FU;
        uint32_t g = (p >> 5)  & 0x1FU;
        uint32_t b = p & 0x1FU;
        r = (r << 3) | (r >> 2);
        g = (g << 3) | (g >> 2);
        b = (b << 3) | (b >> 2);
        return (a << 24) | (r << 16) | (g << 8) | b;
    }
    case IGFX_PF_A4R4G4B4: {
        uint32_t p = ((const uint16_t *)row)[x];
        uint32_t a = (p >> 12) & 0x0FU;
        uint32_t r = (p >> 8)  & 0x0FU;
        uint32_t g = (p >> 4)  & 0x0FU;
        uint32_t b = p & 0x0FU;
        a = (a << 4) | a;
        r = (r << 4) | r;
        g = (g << 4) | g;
        b = (b << 4) | b;
        return (a << 24) | (r << 16) | (g << 8) | b;
    }
    default:
        return 0xFF000000U;
    }
}

static __inline void igfx_pack_pixel(uint8_t *row, uint32_t x, uint32_t pf, uint32_t argb) {
    switch (pf) {
    case IGFX_PF_X8R8G8B8:
        ((uint32_t *)row)[x] = argb & 0x00FFFFFFU;
        break;
    case IGFX_PF_A8R8G8B8:
        ((uint32_t *)row)[x] = argb;
        break;
    case IGFX_PF_R5G6B5: {
        uint32_t r = (argb >> 19) & 0x1FU;
        uint32_t g = (argb >> 10) & 0x3FU;
        uint32_t b = (argb >> 3)  & 0x1FU;
        ((uint16_t *)row)[x] = (uint16_t)((r << 11) | (g << 5) | b);
        break;
    }
    case IGFX_PF_X1R5G5B5: {
        uint32_t r = (argb >> 19) & 0x1FU;
        uint32_t g = (argb >> 11) & 0x1FU;
        uint32_t b = (argb >> 3)  & 0x1FU;
        ((uint16_t *)row)[x] = (uint16_t)((r << 10) | (g << 5) | b);
        break;
    }
    case IGFX_PF_A1R5G5B5: {
        uint32_t a = (argb >> 31) & 0x01U;
        uint32_t r = (argb >> 19) & 0x1FU;
        uint32_t g = (argb >> 11) & 0x1FU;
        uint32_t b = (argb >> 3)  & 0x1FU;
        ((uint16_t *)row)[x] = (uint16_t)((a << 15) | (r << 10) | (g << 5) | b);
        break;
    }
    default:
        break;
    }
}

static __inline uint32_t igfx_argb_to_native_fill(uint32_t pf, uint32_t argb) {
    switch (pf) {
    case IGFX_PF_X8R8G8B8:
        return argb & 0x00FFFFFFU;
    case IGFX_PF_A8R8G8B8:
        return argb;
    case IGFX_PF_R5G6B5:
        return (((argb >> 19) & 0x1FU) << 11) |
               (((argb >> 10) & 0x3FU) << 5) |
               ((argb >> 3) & 0x1FU);
    case IGFX_PF_X1R5G5B5:
        return (((argb >> 19) & 0x1FU) << 10) |
               (((argb >> 11) & 0x1FU) << 5) |
               ((argb >> 3) & 0x1FU);
    case IGFX_PF_A1R5G5B5:
        return (((argb >> 31) & 0x01U) << 15) |
               (((argb >> 19) & 0x1FU) << 10) |
               (((argb >> 11) & 0x1FU) << 5) |
               ((argb >> 3) & 0x1FU);
    default:
        return argb;
    }
}

/* ---- Compare, alpha-test, Z-test, texture sampling, blend --------------- */

static __inline int igfx_cmp_u32(uint32_t func, uint32_t a, uint32_t b) {
    switch (func) {
    case R_CMP_NEVER:        return 0;
    case R_CMP_LESS:         return a < b;
    case R_CMP_EQUAL:        return a == b;
    case R_CMP_LESSEQUAL:    return a <= b;
    case R_CMP_GREATER:      return a > b;
    case R_CMP_NOTEQUAL:     return a != b;
    case R_CMP_GREATEREQUAL: return a >= b;
    case R_CMP_ALWAYS:
    default:                 return 1;
    }
}

static __inline int igfx_z_pass(
    const IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *zb,
    uint32_t x,
    uint32_t y,
    uint32_t z24)
{
    uint8_t *row;
    uint32_t cur, incoming;

    if (!zb || !zb->pvBits || !st->rs[R_RS_ZENABLE]) {
        return 1;
    }
    row = zb->pvBits + (uint64_t)y * (uint64_t)zb->pitch;
    if (zb->bpp == 16U) {
        incoming = z24 >> 8;
        cur = ((const uint16_t *)row)[x];
        if (!igfx_cmp_u32(st->rs[R_RS_ZFUNC], incoming, cur)) {
            return 0;
        }
        if (st->rs[R_RS_ZWRITEENABLE]) {
            ((uint16_t *)row)[x] = (uint16_t)incoming;
        }
        return 1;
    } else if (zb->bpp == 32U) {
        uint32_t mask = (zb->zBitMask != 0U) ? zb->zBitMask : 0x00FFFFFFU;
        uint32_t raw;
        if (mask == 0x00FFFFFFU) {
            incoming = z24;
        } else {
            incoming = (z24 << 8) | (z24 >> 16);
            incoming &= mask;
        }
        raw = ((const uint32_t *)row)[x];
        cur = raw & mask;
        if (!igfx_cmp_u32(st->rs[R_RS_ZFUNC], incoming, cur)) {
            return 0;
        }
        if (st->rs[R_RS_ZWRITEENABLE]) {
            ((uint32_t *)row)[x] = (raw & ~mask) | incoming;
        }
        return 1;
    }
    return 1;
}

static __inline int32_t igfx_tex_addr(int32_t coord16, uint32_t dim, uint32_t mode, int *outBorder) {
    int32_t texel;
    uint32_t idim = dim;
    *outBorder = 0;

    if (dim == 0U) {
        return 0;
    }
    switch (mode) {
    case R_TADDRESS_CLAMP:
        if (coord16 < 0) return 0;
        texel = (int32_t)(((uint64_t)(uint32_t)coord16 * (uint64_t)idim) >> 16);
        if (texel >= (int32_t)idim) texel = (int32_t)idim - 1;
        return texel;
    case R_TADDRESS_BORDER:
        if (coord16 < 0 || coord16 >= 65536) {
            *outBorder = 1;
            return 0;
        }
        texel = (int32_t)(((uint64_t)(uint32_t)coord16 * (uint64_t)idim) >> 16);
        if (texel >= (int32_t)idim) texel = (int32_t)idim - 1;
        return texel;
    case R_TADDRESS_MIRROR: {
        int32_t period = coord16 >> 16;
        uint32_t frac = (uint32_t)coord16 & 0xFFFFU;
        if (period & 1) {
            frac = 0xFFFFU - frac;
        }
        texel = (int32_t)(((uint64_t)frac * (uint64_t)idim) >> 16);
        if (texel >= (int32_t)idim) texel = (int32_t)idim - 1;
        return texel;
    }
    case R_TADDRESS_WRAP:
    default: {
        uint32_t frac = (uint32_t)coord16 & 0xFFFFU;
        texel = (int32_t)(((uint64_t)frac * (uint64_t)idim) >> 16);
        if (texel >= (int32_t)idim) texel = (int32_t)idim - 1;
        return texel;
    }
    }
}

static __inline uint32_t igfx_sample_tex0(
    const IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *tex,
    int32_t u16,
    int32_t v16)
{
    int bU = 0, bV = 0;
    int32_t tx, ty;
    const uint8_t *row;

    if (!tex || !tex->pvBits || tex->width == 0U || tex->height == 0U) {
        return 0xFFFFFFFFU;
    }
    tx = igfx_tex_addr(u16, tex->width, st->tss0[R_TSS_ADDRESSU], &bU);
    ty = igfx_tex_addr(v16, tex->height, st->tss0[R_TSS_ADDRESSV], &bV);
    if (bU || bV) {
        return st->tss0[R_TSS_BORDERCOLOR];
    }
    row = tex->pvBits + (uint64_t)(uint32_t)ty * (uint64_t)tex->pitch;
    return igfx_unpack_pixel(row, (uint32_t)tx, tex->pf);
}

static __inline uint32_t igfx_pick_arg(
    uint32_t argDesc,
    uint32_t diffuse,
    uint32_t specular,
    uint32_t texel,
    uint32_t tfactor)
{
    uint32_t c;
    switch (argDesc & R_TA_SELECTMASK) {
    case R_TA_TEXTURE:  c = texel; break;
    case R_TA_TFACTOR:  c = tfactor; break;
    case R_TA_SPECULAR: c = specular; break;
    case R_TA_DIFFUSE:
    case R_TA_CURRENT:
    default:            c = diffuse; break;
    }
    if (argDesc & R_TA_ALPHAREPLICATE) {
        uint32_t a = (c >> 24) & 0xFFU;
        c = (a << 24) | (a << 16) | (a << 8) | a;
    }
    if (argDesc & R_TA_COMPLEMENT) {
        c = ~c;
    }
    return c;
}

static __inline uint32_t igfx_combine_chan(uint32_t op, uint32_t a1, uint32_t a2, uint32_t f) {
    switch (op) {
    case R_TOP_SELECTARG1: return a1;
    case R_TOP_SELECTARG2: return a2;
    case R_TOP_MODULATE:   return (a1 * a2 + 127U) / 255U;
    case R_TOP_MODULATE2X: return rast_clamp_u8((int32_t)((a1 * a2 * 2U + 127U) / 255U));
    case R_TOP_MODULATE4X: return rast_clamp_u8((int32_t)((a1 * a2 * 4U + 127U) / 255U));
    case R_TOP_ADD:        return rast_clamp_u8((int32_t)a1 + (int32_t)a2);
    case R_TOP_ADDSIGNED:  return rast_clamp_u8((int32_t)a1 + (int32_t)a2 - 128);
    case R_TOP_SUBTRACT:   return rast_clamp_u8((int32_t)a1 - (int32_t)a2);
    case R_TOP_BLENDDIFFUSEALPHA:
    case R_TOP_BLENDTEXTUREALPHA:
    case R_TOP_BLENDFACTORALPHA:
        return (a1 * f + a2 * (255U - f) + 127U) / 255U;
    case R_TOP_DISABLE:
    default:
        return a2;
    }
}

static __inline uint32_t igfx_tex_stage0(
    const IGFX_D3D_STATE *st,
    uint32_t diffuse,
    uint32_t specular,
    uint32_t texel,
    int hasTex)
{
    uint32_t colorOp = st->tss0[R_TSS_COLOROP];
    uint32_t alphaOp = st->tss0[R_TSS_ALPHAOP];
    uint32_t tfactor = st->rs[R_RS_TEXTUREFACTOR];
    uint32_t r, g, b, a;

    if (!hasTex || colorOp == R_TOP_DISABLE) {
        r = (diffuse >> 16) & 0xFFU;
        g = (diffuse >> 8)  & 0xFFU;
        b = diffuse & 0xFFU;
        a = (diffuse >> 24) & 0xFFU;
    } else {
        uint32_t c1 = igfx_pick_arg(st->tss0[R_TSS_COLORARG1], diffuse, specular, texel, tfactor);
        uint32_t c2 = igfx_pick_arg(st->tss0[R_TSS_COLORARG2], diffuse, specular, texel, tfactor);
        uint32_t cf = 255U;
        if (colorOp == R_TOP_BLENDDIFFUSEALPHA)      cf = (diffuse >> 24) & 0xFFU;
        else if (colorOp == R_TOP_BLENDTEXTUREALPHA) cf = (texel >> 24) & 0xFFU;
        else if (colorOp == R_TOP_BLENDFACTORALPHA)  cf = (tfactor >> 24) & 0xFFU;

        r = igfx_combine_chan(colorOp, (c1 >> 16) & 0xFFU, (c2 >> 16) & 0xFFU, cf);
        g = igfx_combine_chan(colorOp, (c1 >> 8)  & 0xFFU, (c2 >> 8)  & 0xFFU, cf);
        b = igfx_combine_chan(colorOp, c1 & 0xFFU,         c2 & 0xFFU,         cf);

        if (alphaOp == R_TOP_DISABLE) {
            a = (diffuse >> 24) & 0xFFU;
        } else {
            uint32_t a1 = igfx_pick_arg(st->tss0[R_TSS_ALPHAARG1], diffuse, specular, texel, tfactor);
            uint32_t a2 = igfx_pick_arg(st->tss0[R_TSS_ALPHAARG2], diffuse, specular, texel, tfactor);
            uint32_t af = 255U;
            if (alphaOp == R_TOP_BLENDDIFFUSEALPHA)      af = (diffuse >> 24) & 0xFFU;
            else if (alphaOp == R_TOP_BLENDTEXTUREALPHA) af = (texel >> 24) & 0xFFU;
            else if (alphaOp == R_TOP_BLENDFACTORALPHA)  af = (tfactor >> 24) & 0xFFU;
            a = igfx_combine_chan(alphaOp, (a1 >> 24) & 0xFFU, (a2 >> 24) & 0xFFU, af);
        }
    }

    if (st->rs[R_RS_SPECULARENABLE] && specular != 0U) {
        r = rast_clamp_u8((int32_t)r + (int32_t)((specular >> 16) & 0xFFU));
        g = rast_clamp_u8((int32_t)g + (int32_t)((specular >> 8)  & 0xFFU));
        b = rast_clamp_u8((int32_t)b + (int32_t)(specular & 0xFFU));
    }
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static __inline uint32_t igfx_blend_factor(
    uint32_t mode,
    uint32_t srcC, uint32_t dstC,
    uint32_t srcA, uint32_t dstA)
{
    switch (mode) {
    case R_BLEND_ZERO:         return 0U;
    case R_BLEND_ONE:          return 255U;
    case R_BLEND_SRCCOLOR:     return srcC;
    case R_BLEND_INVSRCCOLOR:  return 255U - srcC;
    case R_BLEND_SRCALPHA:     return srcA;
    case R_BLEND_INVSRCALPHA:  return 255U - srcA;
    case R_BLEND_DESTALPHA:    return dstA;
    case R_BLEND_INVDESTALPHA: return 255U - dstA;
    case R_BLEND_DESTCOLOR:    return dstC;
    case R_BLEND_INVDESTCOLOR: return 255U - dstC;
    case R_BLEND_SRCALPHASAT: {
        uint32_t inv = 255U - dstA;
        return (srcA < inv) ? srcA : inv;
    }
    default: return 255U;
    }
}

static __inline void igfx_write_pixel(
    const IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    const IGFX_D3D_SURF_DESC *zb,
    uint32_t x,
    uint32_t y,
    uint32_t z24,
    uint32_t srcArgb)
{
    uint8_t *row;
    uint32_t srcA = (srcArgb >> 24) & 0xFFU;

    if (st->rs[R_RS_ALPHATESTENABLE]) {
        if (!igfx_cmp_u32(st->rs[R_RS_ALPHAFUNC], srcA, st->rs[R_RS_ALPHAREF] & 0xFFU)) {
            return;
        }
    }
    if (!igfx_z_pass(st, zb, x, y, z24)) {
        return;
    }

    row = rt->pvBits + (uint64_t)y * (uint64_t)rt->pitch;
    if (st->rs[R_RS_ALPHABLENDENABLE]) {
        uint32_t dstArgb = igfx_unpack_pixel(row, x, rt->pf);
        uint32_t dstA = (dstArgb >> 24) & 0xFFU;
        uint32_t sb = st->rs[R_RS_SRCBLEND];
        uint32_t db = st->rs[R_RS_DESTBLEND];

        uint32_t sr = (srcArgb >> 16) & 0xFFU, dr = (dstArgb >> 16) & 0xFFU;
        uint32_t sg = (srcArgb >> 8)  & 0xFFU, dg = (dstArgb >> 8)  & 0xFFU;
        uint32_t sbv = srcArgb & 0xFFU,        dbv = dstArgb & 0xFFU;

        uint32_t sfr = igfx_blend_factor(sb, sr, dr, srcA, dstA);
        uint32_t sfg = igfx_blend_factor(sb, sg, dg, srcA, dstA);
        uint32_t sfb = igfx_blend_factor(sb, sbv, dbv, srcA, dstA);
        uint32_t sfa = (sb == R_BLEND_SRCALPHASAT) ? 255U : igfx_blend_factor(sb, srcA, dstA, srcA, dstA);

        uint32_t dfr = igfx_blend_factor(db, sr, dr, srcA, dstA);
        uint32_t dfg = igfx_blend_factor(db, sg, dg, srcA, dstA);
        uint32_t dfb = igfx_blend_factor(db, sbv, dbv, srcA, dstA);
        uint32_t dfa = igfx_blend_factor(db, srcA, dstA, srcA, dstA);

        uint32_t rr = rast_clamp_u8((int32_t)((sr * sfr + dr * dfr + 127U) / 255U));
        uint32_t rg = rast_clamp_u8((int32_t)((sg * sfg + dg * dfg + 127U) / 255U));
        uint32_t rb = rast_clamp_u8((int32_t)((sbv * sfb + dbv * dfb + 127U) / 255U));
        uint32_t ra = rast_clamp_u8((int32_t)((srcA * sfa + dstA * dfa + 127U) / 255U));
        srcArgb = (ra << 24) | (rr << 16) | (rg << 8) | rb;
    }

    igfx_pack_pixel(row, x, rt->pf, srcArgb);
}

static __inline void igfx_clip_bounds(
    const IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    int32_t *outL, int32_t *outT, int32_t *outR, int32_t *outB)
{
    int32_t l = (int32_t)st->vpX;
    int32_t t = (int32_t)st->vpY;
    int32_t r = l + (int32_t)st->vpW;
    int32_t b = t + (int32_t)st->vpH;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > (int32_t)rt->width)  r = (int32_t)rt->width;
    if (b > (int32_t)rt->height) b = (int32_t)rt->height;
    *outL = l; *outT = t; *outR = r; *outB = b;
}

/* ---- Clear -------------------------------------------------------------- */

void igfx_d3d_clear(
    IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    const IGFX_D3D_SURF_DESC *zb,
    uint32_t flags,
    uint32_t fillColor,
    uint32_t fillDepthBits,
    const int32_t *rects4,
    uint32_t rectCount)
{
    int32_t vpL, vpT, vpR, vpB;
    int32_t defaultRect[4];
    uint32_t i, nativeFill = 0U, zFill = 0U, zMask = 0U;
    int doColor, doZ;

    if (!st) {
        return;
    }

    doColor = ((flags & R_D3DCLEAR_TARGET) != 0U) && rt && rt->pvBits;
    doZ = ((flags & R_D3DCLEAR_ZBUFFER) != 0U) && zb && zb->pvBits;
    if (!doColor && !doZ) {
        return;
    }

    igfx_clip_bounds(st, (rt && rt->pvBits) ? rt : zb, &vpL, &vpT, &vpR, &vpB);
    if (vpL >= vpR || vpT >= vpB) {
        return;
    }

    if (doColor) {
        nativeFill = igfx_argb_to_native_fill(rt->pf, fillColor);
    }
    if (doZ) {
        uint32_t z24 = igfx_f32_to_z24(fillDepthBits);
        if (zb->bpp == 16U) {
            zFill = z24 >> 8;
        } else {
            zMask = (zb->zBitMask != 0U) ? zb->zBitMask : 0x00FFFFFFU;
            zFill = (zMask == 0x00FFFFFFU) ? z24 : (((z24 << 8) | (z24 >> 16)) & zMask);
        }
    }

    if (!rects4 || rectCount == 0U) {
        defaultRect[0] = vpL;
        defaultRect[1] = vpT;
        defaultRect[2] = vpR;
        defaultRect[3] = vpB;
        rects4 = defaultRect;
        rectCount = 1U;
    }

    for (i = 0U; i < rectCount; i++) {
        int32_t l = rects4[i * 4U + 0U];
        int32_t t = rects4[i * 4U + 1U];
        int32_t r = rects4[i * 4U + 2U];
        int32_t b = rects4[i * 4U + 3U];
        int32_t y, x;

        if (l < vpL) l = vpL;
        if (t < vpT) t = vpT;
        if (r > vpR) r = vpR;
        if (b > vpB) b = vpB;
        if (l >= r || t >= b) {
            continue;
        }

        if (doColor) {
            for (y = t; y < b; y++) {
                uint8_t *row = rt->pvBits + (uint64_t)(uint32_t)y * (uint64_t)rt->pitch;
                if (rt->bpp == 32U) {
                    uint32_t *d = (uint32_t *)row + l;
                    for (x = l; x < r; x++) {
                        *d++ = nativeFill;
                    }
                } else if (rt->bpp == 16U) {
                    uint16_t *d = (uint16_t *)row + l;
                    uint16_t v = (uint16_t)nativeFill;
                    for (x = l; x < r; x++) {
                        *d++ = v;
                    }
                }
            }
            igfx_d3d_dirty_add(st, l, t, r, b);
        }

        if (doZ) {
            int32_t zr = r, zb_end = b;
            if (zr > (int32_t)zb->width)  zr = (int32_t)zb->width;
            if (zb_end > (int32_t)zb->height) zb_end = (int32_t)zb->height;
            for (y = t; y < zb_end; y++) {
                uint8_t *row = zb->pvBits + (uint64_t)(uint32_t)y * (uint64_t)zb->pitch;
                if (zb->bpp == 16U) {
                    uint16_t *d = (uint16_t *)row + l;
                    uint16_t v = (uint16_t)zFill;
                    for (x = l; x < zr; x++) {
                        *d++ = v;
                    }
                } else if (zb->bpp == 32U) {
                    uint32_t *d = (uint32_t *)row + l;
                    if (zMask == 0xFFFFFFFFU) {
                        for (x = l; x < zr; x++) {
                            *d++ = zFill;
                        }
                    } else {
                        for (x = l; x < zr; x++) {
                            *d = (*d & ~zMask) | zFill;
                            d++;
                        }
                    }
                }
            }
        }
    }
}

/* ---- Point & Line rasterizers ------------------------------------------- */

void igfx_d3d_raster_point(
    IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    const IGFX_D3D_SURF_DESC *zb,
    const IGFX_D3D_VERT *v)
{
    int32_t vpL, vpT, vpR, vpB, px, py;
    uint32_t c;

    if (!st || !rt || !rt->pvBits || !v || !v->valid) {
        return;
    }
    igfx_clip_bounds(st, rt, &vpL, &vpT, &vpR, &vpB);
    px = (v->sx4 + 8) >> 4;
    py = (v->sy4 + 8) >> 4;
    if (px < vpL || px >= vpR || py < vpT || py >= vpB) {
        return;
    }
    c = igfx_tex_stage0(st, v->diffuse, v->specular, 0xFFFFFFFFU, 0);
    igfx_write_pixel(st, rt, zb, (uint32_t)px, (uint32_t)py, v->sz24, c);
    igfx_d3d_dirty_add(st, px, py, px + 1, py + 1);
}

static __inline uint32_t igfx_lerp_argb(uint32_t c0, uint32_t c1, int32_t num, int32_t den) {
    uint32_t a0 = (c0 >> 24) & 0xFFU, a1 = (c1 >> 24) & 0xFFU;
    uint32_t r0 = (c0 >> 16) & 0xFFU, r1 = (c1 >> 16) & 0xFFU;
    uint32_t g0 = (c0 >> 8)  & 0xFFU, g1 = (c1 >> 8)  & 0xFFU;
    uint32_t b0 = c0 & 0xFFU,         b1 = c1 & 0xFFU;
    uint32_t a = a0 + (uint32_t)igfx_sdiv64((int64_t)((int32_t)a1 - (int32_t)a0) * num, den);
    uint32_t r = r0 + (uint32_t)igfx_sdiv64((int64_t)((int32_t)r1 - (int32_t)r0) * num, den);
    uint32_t g = g0 + (uint32_t)igfx_sdiv64((int64_t)((int32_t)g1 - (int32_t)g0) * num, den);
    uint32_t b = b0 + (uint32_t)igfx_sdiv64((int64_t)((int32_t)b1 - (int32_t)b0) * num, den);
    return (rast_clamp_u8((int32_t)a) << 24) |
           (rast_clamp_u8((int32_t)r) << 16) |
           (rast_clamp_u8((int32_t)g) << 8)  |
           rast_clamp_u8((int32_t)b);
}

void igfx_d3d_raster_line(
    IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    const IGFX_D3D_SURF_DESC *zb,
    const IGFX_D3D_VERT *v0,
    const IGFX_D3D_VERT *v1)
{
    int32_t vpL, vpT, vpR, vpB;
    int32_t x0, y0, x1, y1, dx, dy, sx, sy, err, steps, i;
    int flat;

    if (!st || !rt || !rt->pvBits || !v0 || !v1 || !v0->valid || !v1->valid) {
        return;
    }
    igfx_clip_bounds(st, rt, &vpL, &vpT, &vpR, &vpB);
    if (vpL >= vpR || vpT >= vpB) {
        return;
    }
    x0 = (v0->sx4 + 8) >> 4;
    y0 = (v0->sy4 + 8) >> 4;
    x1 = (v1->sx4 + 8) >> 4;
    y1 = (v1->sy4 + 8) >> 4;

    dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    dy = (y1 >= y0) ? (y1 - y0) : (y0 - y1);
    if (dx > 8192 || dy > 8192) {
        return;
    }
    sx = (x0 < x1) ? 1 : -1;
    sy = (y0 < y1) ? 1 : -1;
    err = dx - dy;
    steps = (dx > dy) ? dx : dy;
    flat = (st->rs[R_RS_SHADEMODE] == R_SHADE_FLAT);

    for (i = 0; i <= steps; i++) {
        if (x0 >= vpL && x0 < vpR && y0 >= vpT && y0 < vpB) {
            uint32_t z = v0->sz24;
            uint32_t diff = v0->diffuse;
            uint32_t spec = v0->specular;
            uint32_t c;
            if (steps > 0) {
                z = (uint32_t)((int32_t)v0->sz24 +
                    (int32_t)igfx_sdiv64((int64_t)((int32_t)v1->sz24 - (int32_t)v0->sz24) * i, steps));
                if (!flat) {
                    diff = igfx_lerp_argb(v0->diffuse, v1->diffuse, i, steps);
                    if (st->rs[R_RS_SPECULARENABLE]) {
                        spec = igfx_lerp_argb(v0->specular, v1->specular, i, steps);
                    }
                }
            }
            c = igfx_tex_stage0(st, diff, spec, 0xFFFFFFFFU, 0);
            igfx_write_pixel(st, rt, zb, (uint32_t)x0, (uint32_t)y0, z, c);
            igfx_d3d_dirty_add(st, x0, y0, x0 + 1, y0 + 1);
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        {
            int32_t e2 = err * 2;
            if (e2 > -dy) { err -= dy; x0 += sx; }
            if (e2 < dx)  { err += dx; y0 += sy; }
        }
    }
}

/* ---- Triangle rasterizer (28.4 fixed-point edge functions + perspective) - */

static __inline int igfx_is_top_left(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    /* Clockwise edge in Y-down screen space: left goes up (y1 < y0), top goes right (y1 == y0 && x1 > x0) */
    return (y1 < y0) || (y1 == y0 && x1 > x0);
}

static __inline int64_t igfx_edge(int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t px, int32_t py) {
    return (int64_t)(px - ax) * (int64_t)(by - ay) -
           (int64_t)(py - ay) * (int64_t)(bx - ax);
}

static __inline uint32_t igfx_f32_exp(uint32_t bits) {
    if ((bits & 0x80000000U) != 0U) return 0U;
    uint32_t e = (bits >> 23) & 0xFFU;
    return (e == 0xFFU) ? 0U : e;
}

void igfx_d3d_raster_tri(
    IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    const IGFX_D3D_SURF_DESC *zb,
    const IGFX_D3D_SURF_DESC *tex0,
    const IGFX_D3D_VERT *in0,
    const IGFX_D3D_VERT *in1,
    const IGFX_D3D_VERT *in2)
{
    IGFX_D3D_VERT v0, v1, v2;
    int32_t vpL, vpT, vpR, vpB;
    int32_t minX, minY, maxX, maxY;
    int32_t x0, y0, x1, y1, x2, y2;
    int64_t area;
    uint32_t cull;
    uint32_t fillMode;
    int flat, hasTex, useSpec;
    int32_t bias0, bias1, bias2;
    int64_t e0_dx, e1_dx, e2_dx, e0_dy, e1_dy, e2_dy;
    int64_t row_e0, row_e1, row_e2;
    int32_t x, y;
    int32_t z0, dz_dx, dz_dy;
    int32_t a0, r0, g0, b0, da_dx, dr_dx, dg_dx, db_dx, da_dy, dr_dy, dg_dy, db_dy;
    int32_t sr0 = 0, sg0 = 0, sb0 = 0, dsr_dx = 0, dsg_dx = 0, dsb_dx = 0, dsr_dy = 0, dsg_dy = 0, dsb_dy = 0;
    int32_t w0 = 0, w1 = 0, w2 = 0;
    int64_t pw_dx = 0, pw_dy = 0, puw_dx = 0, puw_dy = 0, pvw_dx = 0, pvw_dy = 0;
    int64_t row_pw = 0, row_puw = 0, row_pvw = 0;
    int32_t row_z, row_a, row_r, row_g, row_b, row_sr, row_sg, row_sb;
    int32_t flatDiff, flatSpec;
    int32_t pxStart, pyStart;

    if (!st || !rt || !rt->pvBits || !in0 || !in1 || !in2 ||
        !in0->valid || !in1->valid || !in2->valid) {
        return;
    }

    v0 = *in0;
    v1 = *in1;
    v2 = *in2;
    flatDiff = (int32_t)v0.diffuse;
    flatSpec = (int32_t)v0.specular;

    x0 = v0.sx4; y0 = v0.sy4;
    x1 = v1.sx4; y1 = v1.sy4;
    x2 = v2.sx4; y2 = v2.sy4;

    /* Signed area in Y-down screen space: >0 is CW (D3D front-facing) */
    area = (int64_t)(x1 - x0) * (int64_t)(y2 - y0) -
           (int64_t)(y1 - y0) * (int64_t)(x2 - x0);
    if (area == 0LL) {
        return;
    }

    cull = st->rs[R_RS_CULLMODE];
    if (cull == R_CULL_CCW) {
        if (area < 0LL) return;
    } else if (cull == R_CULL_CW) {
        if (area > 0LL) return;
    }

    fillMode = st->rs[R_RS_FILLMODE];
    if (fillMode == R_FILL_POINT) {
        igfx_d3d_raster_point(st, rt, zb, &v0);
        igfx_d3d_raster_point(st, rt, zb, &v1);
        igfx_d3d_raster_point(st, rt, zb, &v2);
        return;
    }
    if (fillMode == R_FILL_WIREFRAME) {
        igfx_d3d_raster_line(st, rt, zb, &v0, &v1);
        igfx_d3d_raster_line(st, rt, zb, &v1, &v2);
        igfx_d3d_raster_line(st, rt, zb, &v2, &v0);
        return;
    }

    /* Normalize to CW (area > 0) for edge tests */
    if (area < 0LL) {
        IGFX_D3D_VERT tmp = v1;
        v1 = v2;
        v2 = tmp;
        x1 = v1.sx4; y1 = v1.sy4;
        x2 = v2.sx4; y2 = v2.sy4;
        area = -area;
    }

    igfx_clip_bounds(st, rt, &vpL, &vpT, &vpR, &vpB);
    if (vpL >= vpR || vpT >= vpB) {
        return;
    }

    /* Screen-space integer bounding box (pixel centers at x + 0.5 => (x<<4)+8) */
    minX = x0; if (x1 < minX) minX = x1; if (x2 < minX) minX = x2;
    maxX = x0; if (x1 > maxX) maxX = x1; if (x2 > maxX) maxX = x2;
    minY = y0; if (y1 < minY) minY = y1; if (y2 < minY) minY = y2;
    maxY = y0; if (y1 > maxY) maxY = y1; if (y2 > maxY) maxY = y2;

    minX = (minX + 7) >> 4;
    minY = (minY + 7) >> 4;
    maxX = (maxX + 8) >> 4;
    maxY = (maxY + 8) >> 4;

    if (minX < vpL) minX = vpL;
    if (minY < vpT) minY = vpT;
    if (maxX > vpR) maxX = vpR;
    if (maxY > vpB) maxY = vpB;
    if (minX >= maxX || minY >= maxY) {
        return;
    }

    igfx_d3d_dirty_add(st, minX, minY, maxX, maxY);

    /* Edge functions oriented so interior >= 0 for CW triangle (area > 0).
     * For edge A->B, E(P) = (P.x - A.x)*(B.y - A.y) - (P.y - A.y)*(B.x - A.x).
     * Note for CW in Y-down, interior is to the RIGHT of A->B, so -E >= 0!
     */
    e0_dx = (int64_t)(y1 - y2) * 16LL;
    e0_dy = (int64_t)(x2 - x1) * 16LL;
    e1_dx = (int64_t)(y2 - y0) * 16LL;
    e1_dy = (int64_t)(x0 - x2) * 16LL;
    e2_dx = (int64_t)(y0 - y1) * 16LL;
    e2_dy = (int64_t)(x1 - x0) * 16LL;

    /* Note: check edge sign with opposite vertex:
     * -igfx_edge(v1, v2, v0) = area > 0.
     * Wait: -[(x0-x1)(y2-y1) - (y0-y1)(x2-x1)] = (x0-x1)(y1-y2) + (y0-y1)(x2-x1)
     * Derivative w.r.t. px = (y1-y2), w.r.t. py = (x2-x1). Matches e0_dx/e0_dy!
     */
    bias0 = igfx_is_top_left(x1, y1, x2, y2) ? 0 : -1;
    bias1 = igfx_is_top_left(x2, y2, x0, y0) ? 0 : -1;
    bias2 = igfx_is_top_left(x0, y0, x1, y1) ? 0 : -1;

    pxStart = (minX << 4) + 8;
    pyStart = (minY << 4) + 8;

    row_e0 = -igfx_edge(x1, y1, x2, y2, pxStart, pyStart);
    row_e1 = -igfx_edge(x2, y2, x0, y0, pxStart, pyStart);
    row_e2 = -igfx_edge(x0, y0, x1, y1, pxStart, pyStart);

    flat = (st->rs[R_RS_SHADEMODE] == R_SHADE_FLAT);
    useSpec = (st->rs[R_RS_SPECULARENABLE] != 0U);
    hasTex = (tex0 != 0 && tex0->pvBits != 0 && tex0->width > 0U && tex0->height > 0U &&
              st->tss0[R_TSS_COLOROP] != R_TOP_DISABLE);

    /* Attribute gradients: for attr A with vertex values A0, A1, A2:
     * A(x,y) = A0 + ((e1/area)*(A1-A0) + (e2/area)*(A2-A0))
     * Use 8 fractional bits for color channels and exact 24-bit Z.
     */
    {
        int64_t dz1 = (int64_t)v1.sz24 - (int64_t)v0.sz24;
        int64_t dz2 = (int64_t)v2.sz24 - (int64_t)v0.sz24;
        dz_dx = (int32_t)igfx_sdiv64(e1_dx * dz1 + e2_dx * dz2, area);
        dz_dy = (int32_t)igfx_sdiv64(e1_dy * dz1 + e2_dy * dz2, area);
        z0 = (int32_t)v0.sz24;
        row_z = z0 + (int32_t)igfx_sdiv64(row_e1 * dz1 + row_e2 * dz2, area);
    }

    if (flat) {
        a0 = ((flatDiff >> 24) & 0xFF) << 8;
        r0 = ((flatDiff >> 16) & 0xFF) << 8;
        g0 = ((flatDiff >> 8)  & 0xFF) << 8;
        b0 = (flatDiff & 0xFF) << 8;
        da_dx = dr_dx = dg_dx = db_dx = 0;
        da_dy = dr_dy = dg_dy = db_dy = 0;
        row_a = a0; row_r = r0; row_g = g0; row_b = b0;

        sr0 = ((flatSpec >> 16) & 0xFF) << 8;
        sg0 = ((flatSpec >> 8)  & 0xFF) << 8;
        sb0 = (flatSpec & 0xFF) << 8;
        row_sr = sr0; row_sg = sg0; row_sb = sb0;
    } else {
        int64_t va0 = ((int64_t)((v0.diffuse >> 24) & 0xFFU)) << 8;
        int64_t va1 = ((int64_t)((v1.diffuse >> 24) & 0xFFU)) << 8;
        int64_t va2 = ((int64_t)((v2.diffuse >> 24) & 0xFFU)) << 8;
        int64_t vr0 = ((int64_t)((v0.diffuse >> 16) & 0xFFU)) << 8;
        int64_t vr1 = ((int64_t)((v1.diffuse >> 16) & 0xFFU)) << 8;
        int64_t vr2 = ((int64_t)((v2.diffuse >> 16) & 0xFFU)) << 8;
        int64_t vg0 = ((int64_t)((v0.diffuse >> 8)  & 0xFFU)) << 8;
        int64_t vg1 = ((int64_t)((v1.diffuse >> 8)  & 0xFFU)) << 8;
        int64_t vg2 = ((int64_t)((v2.diffuse >> 8)  & 0xFFU)) << 8;
        int64_t vb0 = ((int64_t)(v0.diffuse & 0xFFU)) << 8;
        int64_t vb1 = ((int64_t)(v1.diffuse & 0xFFU)) << 8;
        int64_t vb2 = ((int64_t)(v2.diffuse & 0xFFU)) << 8;

        da_dx = (int32_t)igfx_sdiv64(e1_dx * (va1 - va0) + e2_dx * (va2 - va0), area);
        da_dy = (int32_t)igfx_sdiv64(e1_dy * (va1 - va0) + e2_dy * (va2 - va0), area);
        dr_dx = (int32_t)igfx_sdiv64(e1_dx * (vr1 - vr0) + e2_dx * (vr2 - vr0), area);
        dr_dy = (int32_t)igfx_sdiv64(e1_dy * (vr1 - vr0) + e2_dy * (vr2 - vr0), area);
        dg_dx = (int32_t)igfx_sdiv64(e1_dx * (vg1 - vg0) + e2_dx * (vg2 - vg0), area);
        dg_dy = (int32_t)igfx_sdiv64(e1_dy * (vg1 - vg0) + e2_dy * (vg2 - vg0), area);
        db_dx = (int32_t)igfx_sdiv64(e1_dx * (vb1 - vb0) + e2_dx * (vb2 - vb0), area);
        db_dy = (int32_t)igfx_sdiv64(e1_dy * (vb1 - vb0) + e2_dy * (vb2 - vb0), area);

        row_a = (int32_t)(va0 + igfx_sdiv64(row_e1 * (va1 - va0) + row_e2 * (va2 - va0), area));
        row_r = (int32_t)(vr0 + igfx_sdiv64(row_e1 * (vr1 - vr0) + row_e2 * (vr2 - vr0), area));
        row_g = (int32_t)(vg0 + igfx_sdiv64(row_e1 * (vg1 - vg0) + row_e2 * (vg2 - vg0), area));
        row_b = (int32_t)(vb0 + igfx_sdiv64(row_e1 * (vb1 - vb0) + row_e2 * (vb2 - vb0), area));

        if (useSpec) {
            int64_t vsr0 = ((int64_t)((v0.specular >> 16) & 0xFFU)) << 8;
            int64_t vsr1 = ((int64_t)((v1.specular >> 16) & 0xFFU)) << 8;
            int64_t vsr2 = ((int64_t)((v2.specular >> 16) & 0xFFU)) << 8;
            int64_t vsg0 = ((int64_t)((v0.specular >> 8)  & 0xFFU)) << 8;
            int64_t vsg1 = ((int64_t)((v1.specular >> 8)  & 0xFFU)) << 8;
            int64_t vsg2 = ((int64_t)((v2.specular >> 8)  & 0xFFU)) << 8;
            int64_t vsb0 = ((int64_t)(v0.specular & 0xFFU)) << 8;
            int64_t vsb1 = ((int64_t)(v1.specular & 0xFFU)) << 8;
            int64_t vsb2 = ((int64_t)(v2.specular & 0xFFU)) << 8;

            dsr_dx = (int32_t)igfx_sdiv64(e1_dx * (vsr1 - vsr0) + e2_dx * (vsr2 - vsr0), area);
            dsr_dy = (int32_t)igfx_sdiv64(e1_dy * (vsr1 - vsr0) + e2_dy * (vsr2 - vsr0), area);
            dsg_dx = (int32_t)igfx_sdiv64(e1_dx * (vsg1 - vsg0) + e2_dx * (vsg2 - vsg0), area);
            dsg_dy = (int32_t)igfx_sdiv64(e1_dy * (vsg1 - vsg0) + e2_dy * (vsg2 - vsg0), area);
            dsb_dx = (int32_t)igfx_sdiv64(e1_dx * (vsb1 - vsb0) + e2_dx * (vsb2 - vsb0), area);
            dsb_dy = (int32_t)igfx_sdiv64(e1_dy * (vsb1 - vsb0) + e2_dy * (vsb2 - vsb0), area);

            row_sr = (int32_t)(vsr0 + igfx_sdiv64(row_e1 * (vsr1 - vsr0) + row_e2 * (vsr2 - vsr0), area));
            row_sg = (int32_t)(vsg0 + igfx_sdiv64(row_e1 * (vsg1 - vsg0) + row_e2 * (vsg2 - vsg0), area));
            row_sb = (int32_t)(vsb0 + igfx_sdiv64(row_e1 * (vsb1 - vsb0) + row_e2 * (vsb2 - vsb0), area));
        } else {
            row_sr = row_sg = row_sb = 0;
        }
    }

    if (hasTex) {
        uint32_t e0 = igfx_f32_exp(v0.rhwBits);
        uint32_t e1 = igfx_f32_exp(v1.rhwBits);
        uint32_t e2 = igfx_f32_exp(v2.rhwBits);
        uint32_t maxE = e0;
        if (e1 > maxE) maxE = e1;
        if (e2 > maxE) maxE = e2;

        if (maxE == 0U) {
            /* Affine fallback if rhw missing/zero */
            w0 = 16384; w1 = 16384; w2 = 16384;
        } else {
            w0 = igfx_f32_rel_w(v0.rhwBits, (int32_t)maxE);
            w1 = igfx_f32_rel_w(v1.rhwBits, (int32_t)maxE);
            w2 = igfx_f32_rel_w(v2.rhwBits, (int32_t)maxE);
            if (w0 <= 0 && w1 <= 0 && w2 <= 0) {
                w0 = 16384; w1 = 16384; w2 = 16384;
            }
        }
        {
            /* Keep u_w = (u16 >> 4) * w in int64_t so max = 2^20 * 2^14 = 2^34;
             * wait: for big triangles, e1_dx * duw1 <= 2^18 * 2^34 = 2^52 (fits in int64_t!).
             * Even safer: multiply w scaled to [0, 4096] and u16 shifted right 2 -> max 2^22 * 2^12 = 2^34. */
            int64_t pw0 = ((int64_t)w0) << 12;
            int64_t pw1 = ((int64_t)w1) << 12;
            int64_t pw2 = ((int64_t)w2) << 12;
            int64_t puw0 = ((int64_t)(v0.u16 >> 4)) * (int64_t)w0;
            int64_t puw1 = ((int64_t)(v1.u16 >> 4)) * (int64_t)w1;
            int64_t puw2 = ((int64_t)(v2.u16 >> 4)) * (int64_t)w2;
            int64_t pvw0 = ((int64_t)(v0.v16 >> 4)) * (int64_t)w0;
            int64_t pvw1 = ((int64_t)(v1.v16 >> 4)) * (int64_t)w1;
            int64_t pvw2 = ((int64_t)(v2.v16 >> 4)) * (int64_t)w2;

            /* Note: row_e1 * (puw1 - puw0) could overflow int64_t if row_e1 is huge;
             * use 128-bit or safe shifted weights: scale d_pw/d_puw by dividing down when area > 1<<24. */
            int64_t dw1 = pw1 - pw0, dw2 = pw2 - pw0;
            int64_t du1 = puw1 - puw0, du2 = puw2 - puw0;
            int64_t dv1 = pvw1 - pvw0, dv2 = pvw2 - pvw0;

            pw_dx  = igfx_sdiv64(e1_dx * dw1 + e2_dx * dw2, area);
            pw_dy  = igfx_sdiv64(e1_dy * dw1 + e2_dy * dw2, area);
            puw_dx = igfx_sdiv64(e1_dx * du1 + e2_dx * du2, area);
            puw_dy = igfx_sdiv64(e1_dy * du1 + e2_dy * du2, area);
            pvw_dx = igfx_sdiv64(e1_dx * dv1 + e2_dx * dv2, area);
            pvw_dy = igfx_sdiv64(e1_dy * dv1 + e2_dy * dv2, area);

            row_pw  = pw0  + igfx_sdiv64(row_e1 * dw1 + row_e2 * dw2, area);
            row_puw = puw0 + igfx_sdiv64(row_e1 * du1 + row_e2 * du2, area);
            row_pvw = pvw0 + igfx_sdiv64(row_e1 * dv1 + row_e2 * dv2, area);
        }
    }

    for (y = minY; y < maxY; y++) {
        int64_t e0 = row_e0, e1 = row_e1, e2 = row_e2;
        int32_t cz = row_z;
        int32_t ca = row_a, cr = row_r, cg = row_g, cb = row_b;
        int32_t csr = row_sr, csg = row_sg, csb = row_sb;
        int64_t cpw = row_pw, cpuw = row_puw, cpvw = row_pvw;
        int insideAny = 0;

        for (x = minX; x < maxX; x++) {
            if (e0 + bias0 >= 0LL && e1 + bias1 >= 0LL && e2 + bias2 >= 0LL) {
                uint32_t z24 = (cz < 0) ? 0U : ((cz > 0x00FFFFFF) ? 0x00FFFFFFU : (uint32_t)cz);
                uint32_t diff = (rast_clamp_u8(ca >> 8) << 24) |
                                (rast_clamp_u8(cr >> 8) << 16) |
                                (rast_clamp_u8(cg >> 8) << 8)  |
                                rast_clamp_u8(cb >> 8);
                uint32_t spec = useSpec ? ((rast_clamp_u8(csr >> 8) << 16) |
                                           (rast_clamp_u8(csg >> 8) << 8)  |
                                           rast_clamp_u8(csb >> 8)) : 0U;
                uint32_t texel = 0xFFFFFFFFU;
                uint32_t finalC;

                insideAny = 1;
                if (hasTex && cpw > 0LL) {
                    int32_t u16 = (int32_t)(igfx_sdiv64(cpuw << 16, cpw));
                    int32_t v16 = (int32_t)(igfx_sdiv64(cpvw << 16, cpw));
                    texel = igfx_sample_tex0(st, tex0, u16, v16);
                }
                finalC = igfx_tex_stage0(st, diff, spec, texel, hasTex);
                igfx_write_pixel(st, rt, zb, (uint32_t)x, (uint32_t)y, z24, finalC);
            } else if (insideAny) {
                /* Convex triangle: once we exit a scanline, we're done with this row */
                break;
            }
            e0 += e0_dx; e1 += e1_dx; e2 += e2_dx;
            cz += dz_dx;
            ca += da_dx; cr += dr_dx; cg += dg_dx; cb += db_dx;
            csr += dsr_dx; csg += dsg_dx; csb += dsb_dx;
            cpw += pw_dx; cpuw += puw_dx; cpvw += pvw_dx;
        }

        row_e0 += e0_dy; row_e1 += e1_dy; row_e2 += e2_dy;
        row_z += dz_dy;
        row_a += da_dy; row_r += dr_dy; row_g += dg_dy; row_b += db_dy;
        row_sr += dsr_dy; row_sg += dsg_dy; row_sb += dsb_dy;
        row_pw += pw_dy; row_puw += puw_dy; row_pvw += pvw_dy;
    }
}

/* ---- ValidateTextureStageState helper ----------------------------------- */

int32_t igfx_d3d_validate_tss(const IGFX_D3D_STATE *st, uint32_t *outNumPasses) {
    uint32_t cop, aop;
    if (outNumPasses) {
        *outNumPasses = 1U;
    }
    if (!st) {
        return R_D3DERR_INVALIDCALL;
    }
    cop = st->tss0[R_TSS_COLOROP];
    aop = st->tss0[R_TSS_ALPHAOP];
    switch (cop) {
    case R_TOP_DISABLE:
    case R_TOP_SELECTARG1:
    case R_TOP_SELECTARG2:
    case R_TOP_MODULATE:
    case R_TOP_MODULATE2X:
    case R_TOP_MODULATE4X:
    case R_TOP_ADD:
    case R_TOP_ADDSIGNED:
    case R_TOP_SUBTRACT:
    case R_TOP_BLENDDIFFUSEALPHA:
    case R_TOP_BLENDTEXTUREALPHA:
    case R_TOP_BLENDFACTORALPHA:
        break;
    default:
        return R_D3DERR_UNSUPPORTEDCOLOROP;
    }
    switch (aop) {
    case R_TOP_DISABLE:
    case R_TOP_SELECTARG1:
    case R_TOP_SELECTARG2:
    case R_TOP_MODULATE:
    case R_TOP_MODULATE2X:
    case R_TOP_MODULATE4X:
    case R_TOP_ADD:
    case R_TOP_ADDSIGNED:
    case R_TOP_SUBTRACT:
    case R_TOP_BLENDDIFFUSEALPHA:
    case R_TOP_BLENDTEXTUREALPHA:
    case R_TOP_BLENDFACTORALPHA:
        break;
    default:
        return R_D3DERR_UNSUPPORTEDALPHAOP;
    }
    return R_D3D_OK;
}

/* ---- DP2 command stream interpreter ------------------------------------- */

static __inline int igfx_avail(uint32_t pos, uint32_t need, uint32_t total) {
    return (pos <= total) && (need <= total - pos);
}

int32_t igfx_d3d_exec_dp2(
    IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    const IGFX_D3D_SURF_DESC *zb,
    uint32_t fvf,
    const uint8_t *cmdBuf,
    uint32_t cmdLen,
    const uint8_t *vtxBuf,
    uint32_t vtxLen,
    uint32_t *lpdwRStates,
    const IGFX_D3D_HOST_OPS *ops,
    void *user,
    uint32_t *outErrorOffset)
{
    uint32_t pos = 0U;
    uint32_t stride = igfx_d3d_fvf_stride(fvf);
    uint32_t numVerts = (stride > 0U && vtxBuf != 0) ? (vtxLen / stride) : 0U;
    IGFX_D3D_SURF_DESC curRT, curZ, tex0;
    int hasRT = 0, hasZ = 0, hasTex0 = 0, tex0Dirty = 1;

    if (outErrorOffset) {
        *outErrorOffset = 0U;
    }
    if (!st || !cmdBuf) {
        return R_D3DERR_INVALIDCALL;
    }
    if (rt && rt->pvBits) {
        curRT = *rt;
        hasRT = 1;
    } else {
        rast_zero(&curRT, (uint32_t)sizeof(curRT));
    }
    if (zb && zb->pvBits) {
        curZ = *zb;
        hasZ = 1;
    } else {
        rast_zero(&curZ, (uint32_t)sizeof(curZ));
    }
    rast_zero(&tex0, (uint32_t)sizeof(tex0));

    while (pos < cmdLen) {
        uint32_t cmdOff = pos;
        uint8_t op;
        uint32_t count;

        if (!igfx_avail(pos, 4U, cmdLen)) {
            if (outErrorOffset) *outErrorOffset = cmdOff;
            return R_D3DERR_COMMAND_UNPARSED;
        }
        op = cmdBuf[pos];
        count = rast_rd_u16(cmdBuf + pos + 2U);
        pos += 4U;

        /* Lazy resolve texture 0 if dirty */
        if (tex0Dirty && ops && ops->resolve_surface && st->tss0[R_TSS_TEXTUREMAP] != 0U) {
            hasTex0 = ops->resolve_surface(user, st->tss0[R_TSS_TEXTUREMAP], &tex0) ? 1 : 0;
            tex0Dirty = 0;
        } else if (tex0Dirty && st->tss0[R_TSS_TEXTUREMAP] == 0U) {
            hasTex0 = 0;
            tex0Dirty = 0;
        }

        switch (op) {
        case R_DP2OP_RENDERSTATE: {
            uint32_t i;
            if (!igfx_avail(pos, count * 8U, cmdLen)) goto unparsed;
            for (i = 0U; i < count; i++) {
                uint32_t rs = rast_rd_u32(cmdBuf + pos);
                uint32_t val = rast_rd_u32(cmdBuf + pos + 4U);
                pos += 8U;
                if (rs < 256U) {
                    st->rs[rs] = val;
                    if (lpdwRStates) {
                        lpdwRStates[rs] = val;
                    }
                }
            }
            break;
        }

        case R_DP2OP_TEXTURESTAGESTATE: {
            uint32_t i;
            if (!igfx_avail(pos, count * 8U, cmdLen)) goto unparsed;
            for (i = 0U; i < count; i++) {
                uint32_t stage = rast_rd_u16(cmdBuf + pos);
                uint32_t ts = rast_rd_u16(cmdBuf + pos + 2U);
                uint32_t val = rast_rd_u32(cmdBuf + pos + 4U);
                pos += 8U;
                if (stage == 0U && ts < 32U) {
                    if (ts == R_TSS_ADDRESS) {
                        st->tss0[R_TSS_ADDRESSU] = val;
                        st->tss0[R_TSS_ADDRESSV] = val;
                    } else {
                        st->tss0[ts] = val;
                        if (ts == R_TSS_TEXTUREMAP) {
                            tex0Dirty = 1;
                        }
                    }
                }
            }
            break;
        }

        case R_DP2OP_VIEWPORTINFO: {
            uint32_t i;
            if (!igfx_avail(pos, count * 16U, cmdLen)) goto unparsed;
            for (i = 0U; i < count; i++) {
                st->vpX = rast_rd_u32(cmdBuf + pos + 0U);
                st->vpY = rast_rd_u32(cmdBuf + pos + 4U);
                st->vpW = rast_rd_u32(cmdBuf + pos + 8U);
                st->vpH = rast_rd_u32(cmdBuf + pos + 12U);
                pos += 16U;
            }
            break;
        }

        case R_DP2OP_WINFO: {
            uint32_t bytes = count * 8U;
            if (!igfx_avail(pos, bytes, cmdLen)) goto unparsed;
            pos += bytes;
            break;
        }

        case R_DP2OP_ZRANGE: {
            uint32_t i;
            if (!igfx_avail(pos, count * 8U, cmdLen)) goto unparsed;
            for (i = 0U; i < count; i++) {
                st->zMin24 = igfx_f32_to_z24(rast_rd_u32(cmdBuf + pos));
                st->zMax24 = igfx_f32_to_z24(rast_rd_u32(cmdBuf + pos + 4U));
                pos += 8U;
            }
            break;
        }

        case R_DP2OP_CLEAR: {
            uint32_t flags, fillColor, fillDepth;
            const int32_t *rectsPtr = 0;
            int32_t rectBuf[16 * 4];
            uint32_t i;
            if (!igfx_avail(pos, 16U + count * 16U, cmdLen)) goto unparsed;
            flags = rast_rd_u32(cmdBuf + pos + 0U);
            fillColor = rast_rd_u32(cmdBuf + pos + 4U);
            fillDepth = rast_rd_u32(cmdBuf + pos + 8U);
            pos += 16U;
            if (hasRT || hasZ) {
                uint32_t done = 0U;
                while (done < count) {
                    uint32_t chunk = count - done;
                    if (chunk > 16U) chunk = 16U;
                    for (i = 0U; i < chunk; i++) {
                        rectBuf[i * 4U + 0U] = rast_rd_i32(cmdBuf + pos + 0U);
                        rectBuf[i * 4U + 1U] = rast_rd_i32(cmdBuf + pos + 4U);
                        rectBuf[i * 4U + 2U] = rast_rd_i32(cmdBuf + pos + 8U);
                        rectBuf[i * 4U + 3U] = rast_rd_i32(cmdBuf + pos + 12U);
                        pos += 16U;
                    }
                    rectsPtr = rectBuf;
                    igfx_d3d_clear(st, hasRT ? &curRT : 0, hasZ ? &curZ : 0,
                                   flags, fillColor, fillDepth, rectsPtr, chunk);
                    done += chunk;
                }
                if (count == 0U) {
                    igfx_d3d_clear(st, hasRT ? &curRT : 0, hasZ ? &curZ : 0,
                                   flags, fillColor, fillDepth, 0, 0U);
                }
            } else {
                pos += count * 16U;
            }
            break;
        }

        case R_DP2OP_SETRENDERTARGET: {
            uint32_t i;
            if (!igfx_avail(pos, count * 8U, cmdLen)) goto unparsed;
            for (i = 0U; i < count; i++) {
                uint32_t hRT = rast_rd_u32(cmdBuf + pos + 0U);
                uint32_t hZ  = rast_rd_u32(cmdBuf + pos + 4U);
                pos += 8U;
                if (ops && ops->set_render_target) {
                    ops->set_render_target(user, hRT, hZ);
                }
                if (ops && ops->resolve_surface) {
                    hasRT = (hRT != 0U && ops->resolve_surface(user, hRT, &curRT)) ? 1 : 0;
                    hasZ  = (hZ  != 0U && ops->resolve_surface(user, hZ,  &curZ))  ? 1 : 0;
                }
            }
            break;
        }

        case R_DP2OP_TEXBLT: {
            uint32_t i;
            if (!igfx_avail(pos, count * 36U, cmdLen)) goto unparsed;
            for (i = 0U; i < count; i++) {
                uint32_t hDst = rast_rd_u32(cmdBuf + pos + 0U);
                uint32_t hSrc = rast_rd_u32(cmdBuf + pos + 4U);
                int32_t dstX  = rast_rd_i32(cmdBuf + pos + 8U);
                int32_t dstY  = rast_rd_i32(cmdBuf + pos + 12U);
                int32_t srcL  = rast_rd_i32(cmdBuf + pos + 16U);
                int32_t srcT  = rast_rd_i32(cmdBuf + pos + 20U);
                int32_t srcR  = rast_rd_i32(cmdBuf + pos + 24U);
                int32_t srcB  = rast_rd_i32(cmdBuf + pos + 28U);
                pos += 36U;
                if (ops && ops->tex_blt) {
                    ops->tex_blt(user, hDst, hSrc, dstX, dstY, srcL, srcT, srcR, srcB);
                }
                if (hDst == st->tss0[R_TSS_TEXTUREMAP]) {
                    tex0Dirty = 1;
                }
            }
            break;
        }

        case R_DP2OP_POINTS: {
            uint32_t i, j;
            if (!igfx_avail(pos, count * 4U, cmdLen)) goto unparsed;
            for (i = 0U; i < count; i++) {
                uint32_t wCnt = rast_rd_u16(cmdBuf + pos + 0U);
                uint32_t wStart = rast_rd_u16(cmdBuf + pos + 2U);
                pos += 4U;
                if (hasRT && stride > 0U && vtxBuf) {
                    for (j = 0U; j < wCnt; j++) {
                        uint32_t vi = wStart + j;
                        if (vi < numVerts) {
                            IGFX_D3D_VERT v;
                            igfx_decode_vert(vtxBuf, stride, fvf, vi, &v);
                            igfx_d3d_raster_point(st, &curRT, hasZ ? &curZ : 0, &v);
                        }
                    }
                }
            }
            break;
        }

        case R_DP2OP_LINELIST: {
            uint32_t vStart, i;
            if (!igfx_avail(pos, 2U, cmdLen)) goto unparsed;
            vStart = rast_rd_u16(cmdBuf + pos);
            pos += 2U;
            if (hasRT && stride > 0U && vtxBuf) {
                for (i = 0U; i < count; i++) {
                    uint32_t i0 = vStart + i * 2U;
                    uint32_t i1 = i0 + 1U;
                    if (i1 < numVerts) {
                        IGFX_D3D_VERT a, b;
                        igfx_decode_vert(vtxBuf, stride, fvf, i0, &a);
                        igfx_decode_vert(vtxBuf, stride, fvf, i1, &b);
                        igfx_d3d_raster_line(st, &curRT, hasZ ? &curZ : 0, &a, &b);
                    }
                }
            }
            break;
        }

        case R_DP2OP_LINESTRIP: {
            uint32_t vStart, i;
            if (!igfx_avail(pos, 2U, cmdLen)) goto unparsed;
            vStart = rast_rd_u16(cmdBuf + pos);
            pos += 2U;
            if (hasRT && stride > 0U && vtxBuf) {
                for (i = 0U; i < count; i++) {
                    uint32_t i0 = vStart + i;
                    uint32_t i1 = i0 + 1U;
                    if (i1 < numVerts) {
                        IGFX_D3D_VERT a, b;
                        igfx_decode_vert(vtxBuf, stride, fvf, i0, &a);
                        igfx_decode_vert(vtxBuf, stride, fvf, i1, &b);
                        igfx_d3d_raster_line(st, &curRT, hasZ ? &curZ : 0, &a, &b);
                    }
                }
            }
            break;
        }

        case R_DP2OP_INDEXEDLINELIST: {
            uint32_t i;
            if (!igfx_avail(pos, count * 4U, cmdLen)) goto unparsed;
            for (i = 0U; i < count; i++) {
                uint32_t i0 = rast_rd_u16(cmdBuf + pos + 0U);
                uint32_t i1 = rast_rd_u16(cmdBuf + pos + 2U);
                pos += 4U;
                if (hasRT && stride > 0U && vtxBuf && i0 < numVerts && i1 < numVerts) {
                    IGFX_D3D_VERT a, b;
                    igfx_decode_vert(vtxBuf, stride, fvf, i0, &a);
                    igfx_decode_vert(vtxBuf, stride, fvf, i1, &b);
                    igfx_d3d_raster_line(st, &curRT, hasZ ? &curZ : 0, &a, &b);
                }
            }
            break;
        }

        case R_DP2OP_INDEXEDLINELIST2: {
            uint32_t baseV, i;
            if (!igfx_avail(pos, 2U + count * 4U, cmdLen)) goto unparsed;
            baseV = rast_rd_u16(cmdBuf + pos);
            pos += 2U;
            for (i = 0U; i < count; i++) {
                uint32_t i0 = baseV + rast_rd_u16(cmdBuf + pos + 0U);
                uint32_t i1 = baseV + rast_rd_u16(cmdBuf + pos + 2U);
                pos += 4U;
                if (hasRT && stride > 0U && vtxBuf && i0 < numVerts && i1 < numVerts) {
                    IGFX_D3D_VERT a, b;
                    igfx_decode_vert(vtxBuf, stride, fvf, i0, &a);
                    igfx_decode_vert(vtxBuf, stride, fvf, i1, &b);
                    igfx_d3d_raster_line(st, &curRT, hasZ ? &curZ : 0, &a, &b);
                }
            }
            break;
        }

        case R_DP2OP_INDEXEDLINESTRIP: {
            uint32_t baseV, i;
            if (!igfx_avail(pos, 2U + (count + 1U) * 2U, cmdLen)) goto unparsed;
            baseV = rast_rd_u16(cmdBuf + pos);
            pos += 2U;
            for (i = 0U; i < count; i++) {
                uint32_t i0 = baseV + rast_rd_u16(cmdBuf + pos + i * 2U);
                uint32_t i1 = baseV + rast_rd_u16(cmdBuf + pos + (i + 1U) * 2U);
                if (hasRT && stride > 0U && vtxBuf && i0 < numVerts && i1 < numVerts) {
                    IGFX_D3D_VERT a, b;
                    igfx_decode_vert(vtxBuf, stride, fvf, i0, &a);
                    igfx_decode_vert(vtxBuf, stride, fvf, i1, &b);
                    igfx_d3d_raster_line(st, &curRT, hasZ ? &curZ : 0, &a, &b);
                }
            }
            pos += (count + 1U) * 2U;
            break;
        }

        case R_DP2OP_LINELIST_IMM: {
            uint32_t vCount = count * 2U;
            uint32_t vBytes = vCount * stride;
            uint32_t i;
            if (stride == 0U || !igfx_avail(pos, vBytes, cmdLen)) goto unparsed;
            if (hasRT) {
                for (i = 0U; i < count; i++) {
                    IGFX_D3D_VERT a, b;
                    igfx_decode_vert(cmdBuf + pos, stride, fvf, i * 2U, &a);
                    igfx_decode_vert(cmdBuf + pos, stride, fvf, i * 2U + 1U, &b);
                    igfx_d3d_raster_line(st, &curRT, hasZ ? &curZ : 0, &a, &b);
                }
            }
            pos += (vBytes + 3U) & ~3U;
            if (pos > cmdLen) pos = cmdLen;
            break;
        }

        case R_DP2OP_TRIANGLELIST: {
            uint32_t vStart, i;
            if (!igfx_avail(pos, 2U, cmdLen)) goto unparsed;
            vStart = rast_rd_u16(cmdBuf + pos);
            pos += 2U;
            if (hasRT && stride > 0U && vtxBuf) {
                for (i = 0U; i < count; i++) {
                    uint32_t i0 = vStart + i * 3U;
                    if (i0 + 2U < numVerts) {
                        IGFX_D3D_VERT a, b, c;
                        igfx_decode_vert(vtxBuf, stride, fvf, i0 + 0U, &a);
                        igfx_decode_vert(vtxBuf, stride, fvf, i0 + 1U, &b);
                        igfx_decode_vert(vtxBuf, stride, fvf, i0 + 2U, &c);
                        igfx_d3d_raster_tri(st, &curRT, hasZ ? &curZ : 0,
                                            hasTex0 ? &tex0 : 0, &a, &b, &c);
                    }
                }
            }
            break;
        }

        case R_DP2OP_TRIANGLESTRIP: {
            uint32_t vStart, i;
            if (!igfx_avail(pos, 2U, cmdLen)) goto unparsed;
            vStart = rast_rd_u16(cmdBuf + pos);
            pos += 2U;
            if (hasRT && stride > 0U && vtxBuf) {
                for (i = 0U; i < count; i++) {
                    uint32_t i0 = vStart + i;
                    if (i0 + 2U < numVerts) {
                        IGFX_D3D_VERT a, b, c;
                        if ((i & 1U) == 0U) {
                            igfx_decode_vert(vtxBuf, stride, fvf, i0 + 0U, &a);
                            igfx_decode_vert(vtxBuf, stride, fvf, i0 + 1U, &b);
                            igfx_decode_vert(vtxBuf, stride, fvf, i0 + 2U, &c);
                        } else {
                            igfx_decode_vert(vtxBuf, stride, fvf, i0 + 1U, &a);
                            igfx_decode_vert(vtxBuf, stride, fvf, i0 + 0U, &b);
                            igfx_decode_vert(vtxBuf, stride, fvf, i0 + 2U, &c);
                        }
                        igfx_d3d_raster_tri(st, &curRT, hasZ ? &curZ : 0,
                                            hasTex0 ? &tex0 : 0, &a, &b, &c);
                    }
                }
            }
            break;
        }

        case R_DP2OP_TRIANGLEFAN: {
            uint32_t vStart, i;
            if (!igfx_avail(pos, 2U, cmdLen)) goto unparsed;
            vStart = rast_rd_u16(cmdBuf + pos);
            pos += 2U;
            if (hasRT && stride > 0U && vtxBuf && count > 0U && vStart + count + 1U < numVerts) {
                IGFX_D3D_VERT a;
                igfx_decode_vert(vtxBuf, stride, fvf, vStart, &a);
                for (i = 0U; i < count; i++) {
                    IGFX_D3D_VERT b, c;
                    igfx_decode_vert(vtxBuf, stride, fvf, vStart + i + 1U, &b);
                    igfx_decode_vert(vtxBuf, stride, fvf, vStart + i + 2U, &c);
                    igfx_d3d_raster_tri(st, &curRT, hasZ ? &curZ : 0,
                                        hasTex0 ? &tex0 : 0, &a, &b, &c);
                }
            }
            break;
        }

        case R_DP2OP_TRIANGLEFAN_IMM: {
            uint32_t vCount = count + 2U;
            uint32_t vBytes = vCount * stride;
            uint32_t i;
            if (stride == 0U || !igfx_avail(pos, 4U + vBytes, cmdLen)) goto unparsed;
            pos += 4U; /* dwEdgeFlags */
            if (hasRT && count > 0U) {
                IGFX_D3D_VERT a;
                igfx_decode_vert(cmdBuf + pos, stride, fvf, 0U, &a);
                for (i = 0U; i < count; i++) {
                    IGFX_D3D_VERT b, c;
                    igfx_decode_vert(cmdBuf + pos, stride, fvf, i + 1U, &b);
                    igfx_decode_vert(cmdBuf + pos, stride, fvf, i + 2U, &c);
                    igfx_d3d_raster_tri(st, &curRT, hasZ ? &curZ : 0,
                                        hasTex0 ? &tex0 : 0, &a, &b, &c);
                }
            }
            pos += (vBytes + 3U) & ~3U;
            if (pos > cmdLen) pos = cmdLen;
            break;
        }

        case R_DP2OP_INDEXEDTRIANGLELIST: {
            uint32_t i;
            if (!igfx_avail(pos, count * 8U, cmdLen)) goto unparsed;
            for (i = 0U; i < count; i++) {
                uint32_t i0 = rast_rd_u16(cmdBuf + pos + 0U);
                uint32_t i1 = rast_rd_u16(cmdBuf + pos + 2U);
                uint32_t i2 = rast_rd_u16(cmdBuf + pos + 4U);
                pos += 8U;
                if (hasRT && stride > 0U && vtxBuf &&
                    i0 < numVerts && i1 < numVerts && i2 < numVerts) {
                    IGFX_D3D_VERT a, b, c;
                    igfx_decode_vert(vtxBuf, stride, fvf, i0, &a);
                    igfx_decode_vert(vtxBuf, stride, fvf, i1, &b);
                    igfx_decode_vert(vtxBuf, stride, fvf, i2, &c);
                    igfx_d3d_raster_tri(st, &curRT, hasZ ? &curZ : 0,
                                        hasTex0 ? &tex0 : 0, &a, &b, &c);
                }
            }
            break;
        }

        case R_DP2OP_INDEXEDTRIANGLELIST2: {
            uint32_t baseV, i;
            if (!igfx_avail(pos, 2U + count * 6U, cmdLen)) goto unparsed;
            baseV = rast_rd_u16(cmdBuf + pos);
            pos += 2U;
            for (i = 0U; i < count; i++) {
                uint32_t i0 = baseV + rast_rd_u16(cmdBuf + pos + 0U);
                uint32_t i1 = baseV + rast_rd_u16(cmdBuf + pos + 2U);
                uint32_t i2 = baseV + rast_rd_u16(cmdBuf + pos + 4U);
                pos += 6U;
                if (hasRT && stride > 0U && vtxBuf &&
                    i0 < numVerts && i1 < numVerts && i2 < numVerts) {
                    IGFX_D3D_VERT a, b, c;
                    igfx_decode_vert(vtxBuf, stride, fvf, i0, &a);
                    igfx_decode_vert(vtxBuf, stride, fvf, i1, &b);
                    igfx_decode_vert(vtxBuf, stride, fvf, i2, &c);
                    igfx_d3d_raster_tri(st, &curRT, hasZ ? &curZ : 0,
                                        hasTex0 ? &tex0 : 0, &a, &b, &c);
                }
            }
            break;
        }

        case R_DP2OP_INDEXEDTRIANGLESTRIP: {
            uint32_t baseV, i;
            if (!igfx_avail(pos, 2U + (count + 2U) * 2U, cmdLen)) goto unparsed;
            baseV = rast_rd_u16(cmdBuf + pos);
            pos += 2U;
            for (i = 0U; i < count; i++) {
                uint32_t i0 = baseV + rast_rd_u16(cmdBuf + pos + (i + 0U) * 2U);
                uint32_t i1 = baseV + rast_rd_u16(cmdBuf + pos + (i + 1U) * 2U);
                uint32_t i2 = baseV + rast_rd_u16(cmdBuf + pos + (i + 2U) * 2U);
                if (hasRT && stride > 0U && vtxBuf &&
                    i0 < numVerts && i1 < numVerts && i2 < numVerts) {
                    IGFX_D3D_VERT a, b, c;
                    if ((i & 1U) == 0U) {
                        igfx_decode_vert(vtxBuf, stride, fvf, i0, &a);
                        igfx_decode_vert(vtxBuf, stride, fvf, i1, &b);
                        igfx_decode_vert(vtxBuf, stride, fvf, i2, &c);
                    } else {
                        igfx_decode_vert(vtxBuf, stride, fvf, i1, &a);
                        igfx_decode_vert(vtxBuf, stride, fvf, i0, &b);
                        igfx_decode_vert(vtxBuf, stride, fvf, i2, &c);
                    }
                    igfx_d3d_raster_tri(st, &curRT, hasZ ? &curZ : 0,
                                        hasTex0 ? &tex0 : 0, &a, &b, &c);
                }
            }
            pos += (count + 2U) * 2U;
            break;
        }

        case R_DP2OP_INDEXEDTRIANGLEFAN: {
            uint32_t baseV, i, i0;
            if (!igfx_avail(pos, 2U + (count + 2U) * 2U, cmdLen)) goto unparsed;
            baseV = rast_rd_u16(cmdBuf + pos);
            pos += 2U;
            i0 = baseV + rast_rd_u16(cmdBuf + pos);
            if (hasRT && stride > 0U && vtxBuf && count > 0U && i0 < numVerts) {
                IGFX_D3D_VERT a;
                igfx_decode_vert(vtxBuf, stride, fvf, i0, &a);
                for (i = 0U; i < count; i++) {
                    uint32_t i1 = baseV + rast_rd_u16(cmdBuf + pos + (i + 1U) * 2U);
                    uint32_t i2 = baseV + rast_rd_u16(cmdBuf + pos + (i + 2U) * 2U);
                    if (i1 < numVerts && i2 < numVerts) {
                        IGFX_D3D_VERT b, c;
                        igfx_decode_vert(vtxBuf, stride, fvf, i1, &b);
                        igfx_decode_vert(vtxBuf, stride, fvf, i2, &c);
                        igfx_d3d_raster_tri(st, &curRT, hasZ ? &curZ : 0,
                                            hasTex0 ? &tex0 : 0, &a, &b, &c);
                    }
                }
            }
            pos += (count + 2U) * 2U;
            break;
        }

        /* Ignored non-T&L / advisory commands */
        case R_DP2OP_SETPALETTE:
        case R_DP2OP_STATESET:
            if (!igfx_avail(pos, count * 12U, cmdLen)) goto unparsed;
            pos += count * 12U;
            break;
        case R_DP2OP_UPDATEPALETTE: {
            uint32_t i;
            for (i = 0U; i < count; i++) {
                uint32_t numEntries;
                if (!igfx_avail(pos, 8U, cmdLen)) goto unparsed;
                numEntries = rast_rd_u16(cmdBuf + pos + 6U);
                pos += 8U;
                if (!igfx_avail(pos, numEntries * 4U, cmdLen)) goto unparsed;
                pos += numEntries * 4U;
            }
            break;
        }
        case R_DP2OP_SETPRIORITY:
        case R_DP2OP_SETTEXLOD:
            if (!igfx_avail(pos, count * 8U, cmdLen)) goto unparsed;
            pos += count * 8U;
            break;
        case R_DP2OP_SETMATERIAL:
            if (!igfx_avail(pos, count * 68U, cmdLen)) goto unparsed;
            pos += count * 68U;
            break;
        case R_DP2OP_CREATELIGHT:
            if (!igfx_avail(pos, count * 4U, cmdLen)) goto unparsed;
            pos += count * 4U;
            break;
        case R_DP2OP_SETLIGHT: {
            uint32_t i;
            for (i = 0U; i < count; i++) {
                uint32_t dt;
                if (!igfx_avail(pos, 8U, cmdLen)) goto unparsed;
                dt = rast_rd_u32(cmdBuf + pos + 4U);
                pos += 8U;
                if (dt == 2U) { /* D3DHAL_SETLIGHT_DATA: sizeof(D3DLIGHT7) = 104 */
                    if (!igfx_avail(pos, 104U, cmdLen)) goto unparsed;
                    pos += 104U;
                }
            }
            break;
        }
        case R_DP2OP_SETTRANSFORM:
            if (!igfx_avail(pos, count * 68U, cmdLen)) goto unparsed;
            pos += count * 68U;
            break;
        case R_DP2OP_SETCLIPPLANE:
            if (!igfx_avail(pos, count * 20U, cmdLen)) goto unparsed;
            pos += count * 20U;
            break;

        default: {
            if (ops && ops->parse_unknown) {
                void *retCmd = 0;
                int32_t hr = ops->parse_unknown(user, (void *)(uintptr_t)(cmdBuf + cmdOff), &retCmd);
                if (hr == R_D3D_OK && retCmd != 0) {
                    uintptr_t base = (uintptr_t)cmdBuf;
                    uintptr_t next = (uintptr_t)retCmd;
                    if (next > base + cmdOff && next <= base + cmdLen) {
                        pos = (uint32_t)(next - base);
                        break;
                    }
                }
                if (outErrorOffset) *outErrorOffset = cmdOff;
                return hr;
            }
            goto unparsed;
        }
        }
    }

    return R_D3D_OK;

unparsed:
    if (outErrorOffset) {
        *outErrorOffset = (pos >= 4U) ? (pos - 4U) : 0U;
    }
    return R_D3DERR_COMMAND_UNPARSED;
}
