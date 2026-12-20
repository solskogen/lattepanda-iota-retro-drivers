/*
 * igfx_d3d_rast.h - OS-independent, integer-only DX7-class fixed-function
 *                   software rasterizer for igfx2kd.dll and host unit tests.
 *
 * Strictly NO float/double types anywhere so ring-0 Win2k/XP/XP x64 builds
 * never touch x87 or SSE floating-point registers.
 */
#ifndef _IGFX_D3D_RAST_H_
#define _IGFX_D3D_RAST_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Pixel formats ------------------------------------------------------ */

typedef enum _IGFX_PF {
    IGFX_PF_UNKNOWN   = 0,
    IGFX_PF_X8R8G8B8  = 1,
    IGFX_PF_A8R8G8B8  = 2,
    IGFX_PF_R5G6B5    = 3,
    IGFX_PF_X1R5G5B5  = 4,
    IGFX_PF_A1R5G5B5  = 5,
    IGFX_PF_A4R4G4B4  = 6,
    IGFX_PF_D16       = 7,
    IGFX_PF_D24X8     = 8,
    IGFX_PF_D32       = 9
} IGFX_PF;

/* ---- Surface descriptor (always WB RAM when passed to rasterizer) ------- */

typedef struct _IGFX_D3D_SURF_DESC {
    uint8_t  *pvBits;
    uint32_t  width;
    uint32_t  height;
    uint32_t  pitch;
    uint32_t  bpp;
    uint32_t  pf;       /* IGFX_PF */
    uint32_t  zBitMask;
} IGFX_D3D_SURF_DESC;

/* ---- Host callbacks (implemented by igfx2kd.c or host test harness) ----- */

typedef struct _IGFX_D3D_HOST_OPS {
    int (*resolve_surface)(void *user, uint32_t handle, IGFX_D3D_SURF_DESC *out);
    int (*set_render_target)(void *user, uint32_t hRT, uint32_t hZ);
    int (*tex_blt)(void *user, uint32_t hDst, uint32_t hSrc,
                   int32_t dstX, int32_t dstY,
                   int32_t srcL, int32_t srcT, int32_t srcR, int32_t srcB);
    int32_t (*parse_unknown)(void *user, void *lpCmd, void **lplpRetCmd);
} IGFX_D3D_HOST_OPS;

/* ---- Decoded screen-space vertex (integer fixed-point) ------------------ */

typedef struct _IGFX_D3D_VERT {
    int32_t  sx4;       /* screen X in 28.4 fixed-point */
    int32_t  sy4;       /* screen Y in 28.4 fixed-point */
    uint32_t sz24;      /* depth Z in [0, 0xFFFFFF] */
    int32_t  rhw16;     /* 1/W in 16.16 fixed-point (positive, clamped) */
    uint32_t rhwBits;   /* raw IEEE-754 float32 bits for 1/W */
    uint32_t diffuse;   /* ARGB8888 */
    uint32_t specular;  /* ARGB8888 */
    int32_t  u16;       /* texcoord U in 16.16 fixed-point */
    int32_t  v16;       /* texcoord V in 16.16 fixed-point */
    int32_t  valid;     /* non-zero if coordinates finite & in range */
} IGFX_D3D_VERT;

/* ---- Per-context rasterizer state --------------------------------------- */

typedef struct _IGFX_D3D_STATE {
    uint32_t rs[256];
    uint32_t tss0[32];
    uint32_t vpX;
    uint32_t vpY;
    uint32_t vpW;
    uint32_t vpH;
    uint32_t zMin24;
    uint32_t zMax24;

    /* Dirty bounding box on active RT (half-open [L,R) x [T,B)) */
    uint32_t dirtyValid;
    int32_t  dirtyL;
    int32_t  dirtyT;
    int32_t  dirtyR;
    int32_t  dirtyB;
} IGFX_D3D_STATE;

/* ---- Public API --------------------------------------------------------- */

void igfx_d3d_state_init(IGFX_D3D_STATE *st, uint32_t rtW, uint32_t rtH, int hasZ);
void igfx_d3d_dirty_reset(IGFX_D3D_STATE *st);
void igfx_d3d_dirty_add(IGFX_D3D_STATE *st, int32_t l, int32_t t, int32_t r, int32_t b);

/* Integer-only IEEE-754 float32 conversion helpers */
int32_t  igfx_f32_to_fx(uint32_t bits, int fracBits, int32_t clampAbs);
uint32_t igfx_f32_to_z24(uint32_t bits);
uint32_t igfx_f32_to_z16(uint32_t bits);

/* FVF vertex stride (0 if unsupported/invalid) */
uint32_t igfx_d3d_fvf_stride(uint32_t fvf);

/* Clear color and/or depth buffer */
void igfx_d3d_clear(
    IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    const IGFX_D3D_SURF_DESC *zb,
    uint32_t flags,
    uint32_t fillColor,
    uint32_t fillDepthBits,
    const int32_t *rects4, /* array of count*4: L, T, R, B */
    uint32_t rectCount);

/* Direct primitive entry points (also called by DP2 interpreter) */
void igfx_d3d_raster_point(
    IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    const IGFX_D3D_SURF_DESC *zb,
    const IGFX_D3D_VERT *v);

void igfx_d3d_raster_line(
    IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    const IGFX_D3D_SURF_DESC *zb,
    const IGFX_D3D_VERT *v0,
    const IGFX_D3D_VERT *v1);

void igfx_d3d_raster_tri(
    IGFX_D3D_STATE *st,
    const IGFX_D3D_SURF_DESC *rt,
    const IGFX_D3D_SURF_DESC *zb,
    const IGFX_D3D_SURF_DESC *tex0,
    const IGFX_D3D_VERT *v0,
    const IGFX_D3D_VERT *v1,
    const IGFX_D3D_VERT *v2);

/* DP2 command stream interpreter.
 * Returns D3D_OK (0), D3DERR_COMMAND_UNPARSED (0x88760384), or D3DERR_INVALIDCALL.
 */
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
    uint32_t *outErrorOffset);

/* Texture stage validation helper (shared with ValidateTextureStageState) */
int32_t igfx_d3d_validate_tss(const IGFX_D3D_STATE *st, uint32_t *outNumPasses);

#ifdef __cplusplus
}
#endif

#endif /* _IGFX_D3D_RAST_H_ */
