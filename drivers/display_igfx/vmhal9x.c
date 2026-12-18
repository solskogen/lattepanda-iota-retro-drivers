/* SPDX-License-Identifier: MIT */
/*
 * vmhal9x.c - Windows 98 / 98SE DirectDraw 2D HAL (vmhal9x.dll) for igfx98
 *
 * Pairs with 16-bit igfx98.drv (dddrv.c) and 32-bit igfx98.vxd (FBHDA interface)
 * to enable hardware-accelerated 2D DirectDraw surfaces, Blt (fill, copy, stretch,
 * mirror, color-key), Lock/Unlock, Flip, and VBlank sync.
 *
 * Compiled as a freestanding Win32 DLL with i686-w64-mingw32-gcc (no CRT,
 * imports strictly from kernel32.dll).
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <ddraw.h>
#include <ddrawi.h>
#include <stddef.h>
#include <stdint.h>

#ifndef DDHAL_PLEASEALLOC_BLOCKSIZE
#define DDHAL_PLEASEALLOC_BLOCKSIZE 0x00000002L
#endif
#ifndef DDWAITVB_I_TESTVB
#define DDWAITVB_I_TESTVB 0x80000000L
#endif
#ifndef DDBLT_ALPHA
#define DDBLT_ALPHA 0x00000001L
#endif

/* MinGW <ddrawi.h> forward-declares these DirectDraw HAL structs without bodies */
struct _DDHAL_WAITFORVERTICALBLANKDATA {
    LPDDRAWI_DIRECTDRAW_GBL      lpDD;
    DWORD                        dwFlags;
    DWORD                        bIsInVB;
    ULONG_PTR                    hEvent;
    HRESULT                      ddRVal;
    LPDDHAL_WAITFORVERTICALBLANK WaitForVerticalBlank;
};

struct _DDHAL_GETBLTSTATUSDATA {
    LPDDRAWI_DIRECTDRAW_GBL      lpDD;
    LPDDRAWI_DDRAWSURFACE_LCL    lpDDSurface;
    DWORD                        dwFlags;
    HRESULT                      ddRVal;
    LPDDHALSURFCB_GETBLTSTATUS   GetBltStatus;
};

struct _DDHAL_GETFLIPSTATUSDATA {
    LPDDRAWI_DIRECTDRAW_GBL      lpDD;
    LPDDRAWI_DDRAWSURFACE_LCL    lpDDSurface;
    DWORD                        dwFlags;
    HRESULT                      ddRVal;
    LPDDHALSURFCB_GETFLIPSTATUS  GetFlipStatus;
};

struct _DDHAL_FLIPTOGDISURFACEDATA {
    LPDDRAWI_DIRECTDRAW_GBL      lpDD;
    DWORD                        dwToGDI;
    DWORD                        dwReserved;
    HRESULT                      ddRVal;
    LPDDHAL_FLIPTOGDISURFACE     FlipToGDISurface;
};

struct _DDHAL_SETCOLORKEYDATA {
    LPDDRAWI_DIRECTDRAW_GBL      lpDD;
    LPDDRAWI_DDRAWSURFACE_LCL    lpDDSurface;
    DWORD                        dwFlags;
    DDCOLORKEY                   ckNew;
    HRESULT                      ddRVal;
    LPDDHALSURFCB_SETCOLORKEY    SetColorKey;
};

#include "3d_accel.h"

/* Win98 kernel32.dll has no CRT here; common/win98_crt.o supplies memcpy/memset/memmove. */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
void *memmove(void *dst, const void *src, size_t n);

#define DISP_MODES_MAX 512

#pragma pack(push, 1)
typedef struct _DDHALMODEINFO2 {
    DWORD dwWidth;
    DWORD dwHeight;
    LONG  lPitch;
    DWORD dwBPP;
    WORD  wFlags;
    WORD  wRefreshRate;
    DWORD dwRBitMask;
    DWORD dwGBitMask;
    DWORD dwBBitMask;
    DWORD dwAlphaBitMask;
} DDHALMODEINFO2_t;

typedef struct _VMDAHALCB32 {
    LPDDHAL_DESTROYDRIVER            DestroyDriver;
    LPDDHAL_CREATESURFACE            CreateSurface;
    LPDDHAL_CANCREATESURFACE         CanCreateSurface;
    LPDDHALSURFCB_DESTROYSURFACE     DestroySurface;
    LPDDHALSURFCB_FLIP               Flip;
    LPDDHALSURFCB_SETCLIPLIST        SetClipList;
    LPDDHALSURFCB_LOCK               Lock;
    LPDDHALSURFCB_UNLOCK             Unlock;
    LPDDHALSURFCB_BLT                Blt;
    LPDDHALSURFCB_SETCOLORKEY        SetColorKey;
    LPDDHALSURFCB_ADDATTACHEDSURFACE AddAttachedSurface;
    LPDDHALSURFCB_GETBLTSTATUS       GetBltStatus;
    LPDDHALSURFCB_GETFLIPSTATUS      GetFlipStatus;
    LPDDHALSURFCB_UPDATEOVERLAY      UpdateOverlay;
    LPDDHALSURFCB_SETOVERLAYPOSITION SetOverlayPosition;
    LPDDHAL_GETDRIVERINFO            GetDriverInfo;
    LPDDHAL_WAITFORVERTICALBLANK     WaitForVerticalBlank;
    LPDDHAL_SETMODE                  SetMode;
    LPDDHAL_SETEXCLUSIVEMODE         SetExclusiveMode;
    LPDDHAL_FLIPTOGDISURFACE         FlipToGDISurface;
    DWORD                            flags;
} VMDAHALCB32_t;

typedef struct _VMDAHAL_D3DCAPS {
    DWORD ddscaps;
    DWORD zcaps;
    DWORD caps2;
    DWORD alpha_const;
    DWORD alpha_pixel;
    DWORD alpha_surface;
} VMDAHAL_D3DCAPS_t;

typedef struct _VMDAHAL {
    DWORD                     dwSize;
    DWORD                     vramLinear;
    DWORD                     vramSize;
    DWORD                     dwWidth;
    DWORD                     dwHeight;
    DWORD                     dwBpp;
    DWORD                     dwPitch;
    DDPIXELFORMAT             ddpf;
    DDHALINFO                 ddHALInfo;
    VIDMEM                    vidMem[4];
    VMDAHALCB32_t             cb32;
    DWORD                     hInstance;
    DWORD                     pFBHDA32;
    DWORD                     pFBHDA16;
    DWORD                     FBHDA_version;
    DWORD                     hDC;
    DDHALMODEINFO2_t          modes[DISP_MODES_MAX];
    DWORD                     modes_count;
    DWORD                     custom_mode_id;
    DWORD                     d3dhal_global;
    DWORD                     d3dhal_callbacks;
    VMDAHAL_D3DCAPS_t         d3dhal_flags;
    DDHAL_DDEXEBUFCALLBACKS   d3dhal_exebuffcallbacks;
    WORD                      invalid; /* 16-bit BOOL in Open Watcom vmdahal.h */
} VMDAHAL_t;
#pragma pack(pop)

/* Exact byte-layout verification against 16-bit Open Watcom igfx98.drv */
_Static_assert(sizeof(FBHDA_t) == 0x0118, "FBHDA_t size mismatch with 16-bit driver");
_Static_assert(offsetof(FBHDA_t, vram_pm32) == 0x0028, "FBHDA_t.vram_pm32 offset mismatch");
_Static_assert(offsetof(FBHDA_t, vram_size_virt) == 0x003C, "FBHDA_t.vram_size_virt offset mismatch");
_Static_assert(offsetof(FBHDA_t, vxdname) == 0x0040, "FBHDA_t.vxdname offset mismatch");
_Static_assert(offsetof(FBHDA_t, dd_fifo) == 0x00F0, "FBHDA_t.dd_fifo offset mismatch");

_Static_assert(sizeof(VMDAHAL_t) == 0x4B16, "VMDAHAL_t size mismatch with 16-bit driver");
_Static_assert(offsetof(VMDAHAL_t, ddpf) == 0x001C, "VMDAHAL_t.ddpf offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, ddHALInfo) == 0x003C, "VMDAHAL_t.ddHALInfo offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, vidMem) == 0x0208, "VMDAHAL_t.vidMem offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, cb32) == 0x0268, "VMDAHAL_t.cb32 offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, hInstance) == 0x02BC, "VMDAHAL_t.hInstance offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, pFBHDA32) == 0x02C0, "VMDAHAL_t.pFBHDA32 offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, FBHDA_version) == 0x02C8, "VMDAHAL_t.FBHDA_version offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, modes) == 0x02D0, "VMDAHAL_t.modes offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, modes_count) == 0x4AD0, "VMDAHAL_t.modes_count offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, d3dhal_global) == 0x4AD8, "VMDAHAL_t.d3dhal_global offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, d3dhal_exebuffcallbacks) == 0x4AF8, "VMDAHAL_t.d3dhal_exebuffcallbacks offset mismatch");
_Static_assert(offsetof(VMDAHAL_t, invalid) == 0x4B14, "VMDAHAL_t.invalid offset mismatch");

#ifndef DDMODEINFO_PALETTIZED
#define DDMODEINFO_PALETTIZED 0x0001
#endif
#ifndef DDHALINFO_ISPRIMARYDISPLAY
#define DDHALINFO_ISPRIMARYDISPLAY 0x00000001L
#endif
#ifndef DDHALINFO_MODEXILLEGAL
#define DDHALINFO_MODEXILLEGAL 0x00000002L
#endif
#ifndef DDBLT_DEPTHFILL
#define DDBLT_DEPTHFILL 0x02000000L
#endif
#ifndef DDBLT_KEYDEST
#define DDBLT_KEYDEST 0x00002000L
#endif
#ifndef DDBLT_KEYDESTOVERRIDE
#define DDBLT_KEYDESTOVERRIDE 0x00004000L
#endif
#ifndef DDBLT_KEYSRC
#define DDBLT_KEYSRC 0x00008000L
#endif
#ifndef DDBLT_KEYSRCOVERRIDE
#define DDBLT_KEYSRCOVERRIDE 0x00010000L
#endif

static HINSTANCE  g_hInst = NULL;
static HANDLE     g_hVxd  = INVALID_HANDLE_VALUE;
static VMDAHAL_t *g_hal   = NULL;
static FBHDA_t   *g_hda   = NULL;
static BOOL       g_exclusive = FALSE;

/* =========================================================================
 * VxD Control Channel Helpers (igfx98.vxd)
 * ========================================================================= */

static void vxd_open(const char *vxdname) {
    char path[32];
    const char *p;
    int i;

    if (g_hVxd != INVALID_HANDLE_VALUE)
        return;

    path[0] = '\\';
    path[1] = '\\';
    path[2] = '.';
    path[3] = '\\';
    i = 4;
    p = (vxdname && vxdname[0]) ? vxdname : "igfx98.vxd";
    while (*p && i < (int)sizeof(path) - 1) {
        path[i++] = *p++;
    }
    path[i] = '\0';

    /* Open without FILE_FLAG_DELETE_ON_CLOSE so closing does not unload active MiniVDD */
    g_hVxd = CreateFileA(path, 0, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (g_hVxd == INVALID_HANDLE_VALUE) {
        g_hVxd = CreateFileA(path, 0, 0, NULL, 0, 0, NULL);
    }
    if (g_hVxd == INVALID_HANDLE_VALUE) {
        g_hVxd = CreateFileA("\\\\.\\IGFX98", 0, 0, NULL, 0, 0, NULL);
    }
}

static void vxd_close(void) {
    if (g_hVxd != INVALID_HANDLE_VALUE) {
        CloseHandle(g_hVxd);
        g_hVxd = INVALID_HANDLE_VALUE;
    }
}

static BOOL ensure_hda(void) {
    if (g_hVxd == INVALID_HANDLE_VALUE) {
        vxd_open(g_hda ? g_hda->vxdname : "igfx98.vxd");
    }
    if (!g_hda && g_hVxd != INVALID_HANDLE_VALUE) {
        DWORD hdaPtr = 0;
        DWORD ret = 0;
        if (DeviceIoControl(g_hVxd, OP_FBHDA_SETUP, NULL, 0, &hdaPtr, sizeof(hdaPtr), &ret, NULL) &&
            hdaPtr != 0) {
            g_hda = (FBHDA_t *)hdaPtr;
        }
    }
    return (g_hda != NULL && g_hVxd != INVALID_HANDLE_VALUE);
}

static void vxd_access_begin(DWORD flags) {
    DWORD ret = 0;
    if (g_hVxd != INVALID_HANDLE_VALUE) {
        DeviceIoControl(g_hVxd, OP_FBHDA_ACCESS_BEGIN, &flags, sizeof(flags), NULL, 0, &ret, NULL);
    }
}

static void vxd_access_end(DWORD flags) {
    DWORD ret = 0;
    if (g_hVxd != INVALID_HANDLE_VALUE) {
        DeviceIoControl(g_hVxd, OP_FBHDA_ACCESS_END, &flags, sizeof(flags), NULL, 0, &ret, NULL);
    }
}

static void vxd_access_rect(DWORD left, DWORD top, DWORD right, DWORD bottom) {
    DWORD rect[4];
    DWORD ret = 0;
    if (g_hVxd != INVALID_HANDLE_VALUE) {
        rect[0] = left;
        rect[1] = top;
        rect[2] = right;
        rect[3] = bottom;
        DeviceIoControl(g_hVxd, OP_FBHDA_ACCESS_RECT, rect, sizeof(rect), NULL, 0, &ret, NULL);
    }
}

static BOOL vxd_swap(DWORD offset, DWORD flags) {
    DWORD in[2];
    DWORD out = 0;
    DWORD ret = 0;
    if (g_hVxd == INVALID_HANDLE_VALUE)
        return FALSE;
    in[0] = offset;
    in[1] = flags;
    if (DeviceIoControl(g_hVxd, OP_FBHDA_SWAP, in, sizeof(in), &out, sizeof(out), &ret, NULL)) {
        return out != 0;
    }
    return FALSE;
}

typedef struct _VXD_MODE_OUT {
    DWORD        ok;
    FBHDA_mode_t mode;
} VXD_MODE_OUT;

static BOOL vxd_mode_query(DWORD idx, FBHDA_mode_t *outMode) {
    VXD_MODE_OUT out;
    DWORD ret = 0;
    if (g_hVxd == INVALID_HANDLE_VALUE)
        return FALSE;
    memset(&out, 0, sizeof(out));
    if (DeviceIoControl(g_hVxd, OP_FBHDA_MODE_QUERY, &idx, sizeof(idx), &out, sizeof(out), &ret, NULL)) {
        if (out.ok) {
            *outMode = out.mode;
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL is_visible_surface(FLATPTR fpVidMem) {
    if (!g_hda || fpVidMem == 0)
        return FALSE;
    return (fpVidMem == (FLATPTR)((BYTE *)g_hda->vram_pm32 + g_hda->surface));
}

static DWORD get_surface_bytes_per_pixel(LPDDRAWI_DDRAWSURFACE_LCL lcl, DWORD *bitsOut) {
    DWORD bpp = 0;
    if (lcl && (lcl->dwFlags & DDRAWISURF_HASPIXELFORMAT) && lcl->lpGbl &&
        (lcl->lpGbl->ddpfSurface.dwFlags & DDPF_RGB)) {
        bpp = lcl->lpGbl->ddpfSurface.dwRGBBitCount;
    } else if (g_hda) {
        bpp = g_hda->bpp;
    }
    if (bpp == 15) bpp = 16;
    if (bitsOut) *bitsOut = bpp;
    return (bpp + 7u) / 8u;
}

static void get_surface_pixel_format(
    LPDDRAWI_DDRAWSURFACE_LCL lcl,
    DWORD *flagsOut,
    DWORD *bitsOut,
    DWORD *rOut,
    DWORD *gOut,
    DWORD *bOut,
    DWORD *aOut)
{
    if (lcl && (lcl->dwFlags & DDRAWISURF_HASPIXELFORMAT) && lcl->lpGbl) {
        const DDPIXELFORMAT *pf = &lcl->lpGbl->ddpfSurface;
        *flagsOut = pf->dwFlags & (DDPF_RGB | DDPF_PALETTEINDEXED8 | DDPF_ALPHAPIXELS);
        *bitsOut  = (pf->dwRGBBitCount == 15u) ? 16u : pf->dwRGBBitCount;
        *rOut     = pf->dwRBitMask;
        *gOut     = pf->dwGBitMask;
        *bOut     = pf->dwBBitMask;
        *aOut     = (pf->dwFlags & DDPF_ALPHAPIXELS) ? pf->dwRGBAlphaBitMask : 0u;
        return;
    }

    if (g_hda) {
        DWORD bpp = g_hda->bpp;
        *bitsOut = (bpp == 15u) ? 16u : bpp;
        *aOut    = 0u;
        if (bpp == 8u) {
            *flagsOut = DDPF_RGB | DDPF_PALETTEINDEXED8;
            *rOut = *gOut = *bOut = 0u;
        } else if (bpp == 15u) {
            *flagsOut = DDPF_RGB;
            *rOut = 0x7C00u; *gOut = 0x03E0u; *bOut = 0x001Fu;
        } else if (bpp == 16u) {
            *flagsOut = DDPF_RGB;
            *rOut = 0xF800u; *gOut = 0x07E0u; *bOut = 0x001Fu;
        } else {
            *flagsOut = DDPF_RGB;
            *rOut = 0x00FF0000u; *gOut = 0x0000FF00u; *bOut = 0x000000FFu;
        }
        return;
    }

    *flagsOut = *bitsOut = *rOut = *gOut = *bOut = *aOut = 0u;
}

static BOOL same_pixel_format(LPDDRAWI_DDRAWSURFACE_LCL a, LPDDRAWI_DDRAWSURFACE_LCL b) {
    DWORD f1, bpp1, r1, g1, b1, a1;
    DWORD f2, bpp2, r2, g2, b2, a2;
    get_surface_pixel_format(a, &f1, &bpp1, &r1, &g1, &b1, &a1);
    get_surface_pixel_format(b, &f2, &bpp2, &r2, &g2, &b2, &a2);
    return (f1 == f2 && bpp1 == bpp2 && r1 == r2 && g1 == g2 && b1 == b2 && a1 == a2);
}

/* =========================================================================
 * Mode List Builder
 * ========================================================================= */

static void fill_mode_entry(DDHALMODEINFO2_t *m, DWORD w, DWORD h, DWORD bpp, LONG pitch, WORD refresh) {
    DWORD calcPitch = pitch > 0 ? (DWORD)pitch : (((w * ((bpp + 7u) / 8u)) + 3u) & ~3u);
    memset(m, 0, sizeof(*m));
    m->dwWidth  = w;
    m->dwHeight = h;
    m->lPitch   = (LONG)calcPitch;
    m->dwBPP    = bpp;
    m->wRefreshRate = refresh;

    switch (bpp) {
    case 8:
        m->wFlags = DDMODEINFO_PALETTIZED;
        break;
    case 15:
        m->dwBPP  = 16;
        m->wFlags = 0; /* 555 vs 565 conveyed strictly via bitmasks; 0x0002 is DDMODEINFO_MODEX */
        m->dwRBitMask = 0x7C00u;
        m->dwGBitMask = 0x03E0u;
        m->dwBBitMask = 0x001Fu;
        break;
    case 16:
        m->dwRBitMask = 0xF800u;
        m->dwGBitMask = 0x07E0u;
        m->dwBBitMask = 0x001Fu;
        break;
    case 24:
    case 32:
        m->dwRBitMask = 0x00FF0000u;
        m->dwGBitMask = 0x0000FF00u;
        m->dwBBitMask = 0x000000FFu;
        break;
    default:
        break;
    }
}

static BOOL mode_in_list(const VMDAHAL_t *hal, DWORD w, DWORD h, DWORD bpp) {
    DWORD i;
    DWORD normBpp = (bpp == 15u) ? 16u : bpp;
    for (i = 0; i < hal->modes_count; i++) {
        if (hal->modes[i].dwWidth == w && hal->modes[i].dwHeight == h &&
            hal->modes[i].dwBPP == normBpp) {
            if (normBpp != 16u)
                return TRUE;
            if ((bpp == 15u && hal->modes[i].dwRBitMask == 0x7C00u) ||
                (bpp == 16u && hal->modes[i].dwRBitMask == 0xF800u)) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

static void populate_modes(VMDAHAL_t *hal, FBHDA_t *hda) {
    static const WORD kStdRes[][2] = {
        { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 },
        { 1280, 1024 }, { 1600, 900 }, { 1920, 1080 }
    };
    static const BYTE kStdBpps[] = { 8, 16, 32 };
    DWORD idx, queried = 0;
    BOOL curFound = FALSE;

    hal->modes_count = 0;
    for (idx = 0; idx < DISP_MODES_MAX && hal->modes_count < DISP_MODES_MAX; idx++) {
        FBHDA_mode_t m;
        WORD refresh = 60;
        if (!vxd_mode_query(idx, &m))
            break;
        queried++;
        if (m.bpp < 8)
            continue;
        if (m.refresh[0] > 0)
            refresh = (WORD)m.refresh[0];
        fill_mode_entry(&hal->modes[hal->modes_count++], m.width, m.height, m.bpp, 0, refresh);
        if (m.width == hda->width && m.height == hda->height && m.bpp == hda->bpp) {
            curFound = TRUE;
        }
    }

    /* Single-mode UEFI GOP exposes only 1 native mode; also list standard scaled modes */
    if (queried <= 1u) {
        DWORD ri, bi;
        for (ri = 0; ri < (sizeof(kStdRes) / sizeof(kStdRes[0])); ri++) {
            for (bi = 0; bi < (sizeof(kStdBpps) / sizeof(kStdBpps[0])); bi++) {
                DWORD w = kStdRes[ri][0], h = kStdRes[ri][1], b = kStdBpps[bi];
                DWORD pitch = (((w * ((b + 7u) / 8u)) + 3u) & ~3u);
                if (hal->modes_count >= DISP_MODES_MAX)
                    break;
                if (hda->vram_size_virt > 0 && h > (hda->vram_size_virt / pitch))
                    continue;
                if (!mode_in_list(hal, w, h, b)) {
                    fill_mode_entry(&hal->modes[hal->modes_count++], w, h, b, 0, 60);
                    if (w == hda->width && h == hda->height && b == hda->bpp)
                        curFound = TRUE;
                }
            }
        }
    }

    /* Always guarantee the current UEFI GOP / VESA mode is present for DDCreateDriverObject */
    if (!curFound && hal->modes_count < DISP_MODES_MAX && hda->width > 0 && hda->height > 0 && hda->bpp >= 8) {
        fill_mode_entry(&hal->modes[hal->modes_count++],
                        hda->width, hda->height, hda->bpp, (LONG)hda->pitch, 60);
    }
}

/* =========================================================================
 * DirectDraw 2D HAL Callbacks (__stdcall)
 * ========================================================================= */

static DWORD WINAPI HalCanCreateSurface(LPDDHAL_CANCREATESURFACEDATA pd) {
    LPDDSURFACEDESC desc = pd->lpDDSurfaceDesc;
    DWORD caps;

    if (!desc) {
        pd->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }

    caps = desc->ddsCaps.dwCaps;
    /* Reject 3D/overlay/hardware-texture/z-buffer surfaces (handled by HEL or SoftGPU) */
    if (caps & (DDSCAPS_3DDEVICE | DDSCAPS_ZBUFFER | DDSCAPS_TEXTURE |
                DDSCAPS_OVERLAY | DDSCAPS_EXECUTEBUFFER | DDSCAPS_MIPMAP)) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }

    if (pd->bIsDifferentPixelFormat && (desc->dwFlags & DDSD_PIXELFORMAT)) {
        /* Support RGB surfaces matching standard 8/16/24/32 formats; reject FOURCC */
        if (!(desc->ddpfPixelFormat.dwFlags & DDPF_RGB)) {
            pd->ddRVal = DDERR_UNSUPPORTED;
            return DDHAL_DRIVER_HANDLED;
        }
        if (desc->ddpfPixelFormat.dwRGBBitCount < 8) {
            pd->ddRVal = DDERR_UNSUPPORTED;
            return DDHAL_DRIVER_HANDLED;
        }
    }

    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalCreateSurface(LPDDHAL_CREATESURFACEDATA pd) {
    DWORD i;
    BOOL needHeapAlloc = FALSE;

    if (!ensure_hda() || !pd->lplpSList || pd->dwSCnt == 0) {
        pd->ddRVal = DDERR_GENERIC;
        return DDHAL_DRIVER_HANDLED;
    }

    for (i = 0; i < pd->dwSCnt; i++) {
        LPDDRAWI_DDRAWSURFACE_LCL lcl = pd->lplpSList[i];
        LPDDRAWI_DDRAWSURFACE_GBL gbl;
        DWORD caps, bpp = 0, bytesPerPx, pitch, size, height;

        if (!lcl || !lcl->lpGbl)
            continue;
        gbl = lcl->lpGbl;
        caps = lcl->ddsCaps.dwCaps;

        if (caps & DDSCAPS_SYSTEMMEMORY) {
            needHeapAlloc = TRUE;
            continue;
        }

        if (caps & DDSCAPS_PRIMARYSURFACE) {
            gbl->fpVidMem = (FLATPTR)((BYTE *)g_hda->vram_pm32 + g_hda->system_surface);
            gbl->lPitch   = (LONG)g_hda->pitch;
            continue;
        }

        bytesPerPx = get_surface_bytes_per_pixel(lcl, &bpp);
        if (bytesPerPx == 0)
            bytesPerPx = 4;
        height = (DWORD)gbl->wHeight;

        if ((caps & (DDSCAPS_FLIP | DDSCAPS_BACKBUFFER)) &&
            (DWORD)gbl->wWidth == g_hda->width &&
            height == g_hda->height &&
            bytesPerPx == ((g_hda->bpp + 7u) / 8u)) {
            pitch = g_hda->pitch;
            if (height > 0u && pitch > (0xFFFFFFFFu / height)) {
                pd->ddRVal = DDERR_OUTOFVIDEOMEMORY;
                return DDHAL_DRIVER_HANDLED;
            }
            size = pitch * height;
            if (g_hda->stride > size)
                size = g_hda->stride;
        } else {
            DWORD w = (DWORD)gbl->wWidth;
            if (w > (0xFFFFFFFFu - 3u) / bytesPerPx) {
                pd->ddRVal = DDERR_OUTOFVIDEOMEMORY;
                return DDHAL_DRIVER_HANDLED;
            }
            pitch = ((w * bytesPerPx) + 3u) & ~3u;
            if (height > 0u && pitch > (0xFFFFFFFFu / height)) {
                pd->ddRVal = DDERR_OUTOFVIDEOMEMORY;
                return DDHAL_DRIVER_HANDLED;
            }
            size = pitch * height;
        }

        if (size == 0)
            size = pitch ? pitch : 64u;

        gbl->lPitch       = (LONG)pitch;
        gbl->fpVidMem     = DDHAL_PLEASEALLOC_BLOCKSIZE;
        gbl->dwBlockSizeX = size;
        gbl->dwBlockSizeY = 1u;
        needHeapAlloc     = TRUE;
    }

    pd->ddRVal = DD_OK;
    return needHeapAlloc ? DDHAL_DRIVER_NOTHANDLED : DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalDestroySurface(LPDDHAL_DESTROYSURFACEDATA pd) {
    if (ensure_hda() && pd->lpDDSurface && pd->lpDDSurface->lpGbl) {
        if (is_visible_surface(pd->lpDDSurface->lpGbl->fpVidMem) &&
            g_hda->surface != g_hda->system_surface) {
            vxd_swap(g_hda->system_surface, 0);
        }
    }
    /* Let DirectDraw free any heap-allocated VRAM block */
    return DDHAL_DRIVER_NOTHANDLED;
}

static DWORD WINAPI HalLock(LPDDHAL_LOCKDATA pd) {
    LPDDRAWI_DDRAWSURFACE_GBL gbl;
    BYTE *base;
    DWORD bpp = 0, bytesPerPx;
    BOOL vis;

    if (!ensure_hda() || !pd->lpDDSurface || !pd->lpDDSurface->lpGbl) {
        pd->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }

    gbl = pd->lpDDSurface->lpGbl;
    if (gbl->fpVidMem == 0) {
        pd->ddRVal = DDERR_SURFACELOST;
        return DDHAL_DRIVER_HANDLED;
    }

    bytesPerPx = get_surface_bytes_per_pixel(pd->lpDDSurface, &bpp);
    if (bytesPerPx == 0)
        bytesPerPx = 4;

    base = (BYTE *)gbl->fpVidMem;
    vis  = is_visible_surface(gbl->fpVidMem);
    if (pd->bHasRect) {
        if (pd->rArea.left < 0 || pd->rArea.top < 0 ||
            pd->rArea.right <= pd->rArea.left || pd->rArea.bottom <= pd->rArea.top ||
            pd->rArea.right > (LONG)gbl->wWidth || pd->rArea.bottom > (LONG)gbl->wHeight) {
            pd->ddRVal = DDERR_INVALIDRECT;
            return DDHAL_DRIVER_HANDLED;
        }
        if (vis) {
            /* Balance HalUnlock()'s vxd_access_end(0) so async_thread_main doesn't flush early */
            vxd_access_begin(0);
            vxd_access_rect((DWORD)pd->rArea.left, (DWORD)pd->rArea.top,
                            (DWORD)pd->rArea.right, (DWORD)pd->rArea.bottom);
        }
        pd->lpSurfData = (LPVOID)(base +
                         (DWORD)pd->rArea.top * (DWORD)gbl->lPitch +
                         (DWORD)pd->rArea.left * bytesPerPx);
    } else {
        if (vis) {
            vxd_access_begin(0);
        }
        pd->lpSurfData = (LPVOID)base;
    }

    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalUnlock(LPDDHAL_UNLOCKDATA pd) {
    if (ensure_hda() && pd->lpDDSurface && pd->lpDDSurface->lpGbl) {
        if (is_visible_surface(pd->lpDDSurface->lpGbl->fpVidMem)) {
            vxd_access_end(0);
        }
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static void write_pixel(BYTE *p, DWORD bppBytes, DWORD val) {
    switch (bppBytes) {
    case 1:
        *p = (BYTE)val;
        break;
    case 2:
        *(WORD *)p = (WORD)val;
        break;
    case 3:
        p[0] = (BYTE)(val & 0xFFu);
        p[1] = (BYTE)((val >> 8) & 0xFFu);
        p[2] = (BYTE)((val >> 16) & 0xFFu);
        break;
    case 4:
        *(DWORD *)p = val;
        break;
    default:
        break;
    }
}

static DWORD read_pixel(const BYTE *p, DWORD bppBytes) {
    switch (bppBytes) {
    case 1:  return (DWORD)(*p);
    case 2:  return (DWORD)(*(const WORD *)p);
    case 3:  return (DWORD)p[0] | ((DWORD)p[1] << 8) | ((DWORD)p[2] << 16);
    case 4:  return *(const DWORD *)p;
    default: return 0;
    }
}

static DWORD WINAPI HalBlt(LPDDHAL_BLTDATA pd) {
    LPDDRAWI_DDRAWSURFACE_LCL dstLcl = pd->lpDDDestSurface;
    LPDDRAWI_DDRAWSURFACE_LCL srcLcl = pd->lpDDSrcSurface;
    LPDDRAWI_DDRAWSURFACE_GBL dstGbl, srcGbl;
    DWORD flags = pd->dwFlags;
    DWORD fxFlags = (flags & DDBLT_DDFX) ? pd->bltFX.dwDDFX : 0;
    DWORD dstW, dstH, dstBpp = 0, dstBytes;
    LONG dstX, dstY, dstRight, dstBottom;
    BYTE *dstBase;
    BOOL flushVis = FALSE;
    DWORD visL = 0, visT = 0, visR = 0, visB = 0;

    if (!ensure_hda() || !dstLcl || !dstLcl->lpGbl || !dstLcl->lpGbl->fpVidMem) {
        pd->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }

    /* Defer async or alpha blts or non-SRCCOPY ROPs to HEL */
    if (flags & (DDBLT_ASYNC | DDBLT_ALPHA)) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (flags & DDBLT_ROP) {
        if (pd->bltFX.dwROP != SRCCOPY)
            return DDHAL_DRIVER_NOTHANDLED;
    }

    dstGbl = dstLcl->lpGbl;
    dstBytes = get_surface_bytes_per_pixel(dstLcl, &dstBpp);
    if (dstBytes == 0 || dstBytes > 4)
        return DDHAL_DRIVER_NOTHANDLED;

    dstX      = pd->rDest.left;
    dstY      = pd->rDest.top;
    dstRight  = pd->rDest.right;
    dstBottom = pd->rDest.bottom;
    if (dstX < 0 || dstY < 0 || dstRight > (LONG)dstGbl->wWidth || dstBottom > (LONG)dstGbl->wHeight) {
        pd->ddRVal = DDERR_INVALIDRECT;
        return DDHAL_DRIVER_HANDLED;
    }
    if (dstRight <= dstX || dstBottom <= dstY) {
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    dstW = (DWORD)(dstRight - dstX);
    dstH = (DWORD)(dstBottom - dstY);
    dstBase = (BYTE *)dstGbl->fpVidMem;

    if (is_visible_surface(dstGbl->fpVidMem)) {
        visL = (DWORD)dstX;
        visT = (DWORD)dstY;
        visR = (dstRight > (LONG)g_hda->width) ? g_hda->width : (DWORD)dstRight;
        visB = (dstBottom > (LONG)g_hda->height) ? g_hda->height : (DWORD)dstBottom;
        flushVis = (visR > visL && visB > visT);
    }

    /* 1. Solid color / depth fill */
    if (flags & (DDBLT_COLORFILL | DDBLT_DEPTHFILL)) {
        DWORD color, y, x;
        if (flags & (DDBLT_KEYDEST | DDBLT_KEYDESTOVERRIDE)) {
            return DDHAL_DRIVER_NOTHANDLED;
        }
        color = (flags & DDBLT_DEPTHFILL) ? pd->bltFX.dwFillDepth : pd->bltFX.dwFillColor;
        if (flushVis)
            vxd_access_begin(0);
        for (y = 0; y < dstH; y++) {
            BYTE *row = dstBase + ((DWORD)dstY + y) * (DWORD)dstGbl->lPitch + (DWORD)dstX * dstBytes;
            if (dstBytes == 1) {
                memset(row, (int)(color & 0xFFu), dstW);
            } else if (dstBytes == 2) {
                WORD *wrow = (WORD *)row;
                WORD c16 = (WORD)color;
                for (x = 0; x < dstW; x++) wrow[x] = c16;
            } else if (dstBytes == 4) {
                DWORD *drow = (DWORD *)row;
                for (x = 0; x < dstW; x++) drow[x] = color;
            } else {
                BYTE *p = row;
                for (x = 0; x < dstW; x++, p += 3) write_pixel(p, 3, color);
            }
        }
        goto flush_and_done;
    }

    /* 2. Source-to-dest Blt (copy, overlap-safe, stretch, mirror, color key) */
    if (!srcLcl || !srcLcl->lpGbl || !srcLcl->lpGbl->fpVidMem)
        return DDHAL_DRIVER_NOTHANDLED;

    {
        DWORD srcW, srcH, srcBpp = 0, srcBytes;
        LONG srcX, srcY, srcRight, srcBottom;
        const BYTE *srcBase;
        BOOL hasSrcCK = FALSE, hasDstCK = FALSE;
        DWORD srcLo = 0, srcHi = 0, dstLo = 0, dstHi = 0;
        BOOL mirrorX = (fxFlags & DDBLTFX_MIRRORLEFTRIGHT) != 0;
        BOOL mirrorY = (fxFlags & DDBLTFX_MIRRORUPDOWN) != 0;

        srcGbl = srcLcl->lpGbl;
        srcBytes = get_surface_bytes_per_pixel(srcLcl, &srcBpp);
        if (srcBytes != dstBytes || srcBpp != dstBpp || !same_pixel_format(srcLcl, dstLcl))
            return DDHAL_DRIVER_NOTHANDLED;

        srcX      = pd->rSrc.left;
        srcY      = pd->rSrc.top;
        srcRight  = pd->rSrc.right;
        srcBottom = pd->rSrc.bottom;
        if (srcX < 0 || srcY < 0 || srcRight > (LONG)srcGbl->wWidth || srcBottom > (LONG)srcGbl->wHeight) {
            pd->ddRVal = DDERR_INVALIDRECT;
            return DDHAL_DRIVER_HANDLED;
        }
        if (srcRight <= srcX || srcBottom <= srcY) {
            pd->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        srcW = (DWORD)(srcRight - srcX);
        srcH = (DWORD)(srcBottom - srcY);
        srcBase = (const BYTE *)srcGbl->fpVidMem;

        if (flags & DDBLT_KEYSRCOVERRIDE) {
            hasSrcCK = TRUE;
            srcLo = pd->bltFX.ddckSrcColorkey.dwColorSpaceLowValue;
            srcHi = pd->bltFX.ddckSrcColorkey.dwColorSpaceHighValue;
        } else if (flags & DDBLT_KEYSRC) {
            hasSrcCK = TRUE;
            srcLo = srcLcl->ddckCKSrcBlt.dwColorSpaceLowValue;
            srcHi = srcLcl->ddckCKSrcBlt.dwColorSpaceHighValue;
        }

        if (flags & DDBLT_KEYDESTOVERRIDE) {
            hasDstCK = TRUE;
            dstLo = pd->bltFX.ddckDestColorkey.dwColorSpaceLowValue;
            dstHi = pd->bltFX.ddckDestColorkey.dwColorSpaceHighValue;
        } else if (flags & DDBLT_KEYDEST) {
            hasDstCK = TRUE;
            dstLo = dstLcl->ddckCKDestBlt.dwColorSpaceLowValue;
            dstHi = dstLcl->ddckCKDestBlt.dwColorSpaceHighValue;
        }

        /* Fast 1:1 non-mirrored, non-colorkey copy (overlap-safe) */
        if (srcW == dstW && srcH == dstH && !mirrorX && !mirrorY && !hasSrcCK && !hasDstCK) {
            DWORD rowBytes = dstW * dstBytes;
            DWORD y;
            if (flushVis)
                vxd_access_begin(0);
            if (srcBase == dstBase && dstY > srcY) {
                for (y = dstH; y > 0; y--) {
                    DWORD yy = y - 1u;
                    BYTE *drow = dstBase + ((DWORD)dstY + yy) * (DWORD)dstGbl->lPitch + (DWORD)dstX * dstBytes;
                    const BYTE *srow = srcBase + ((DWORD)srcY + yy) * (DWORD)srcGbl->lPitch + (DWORD)srcX * srcBytes;
                    memmove(drow, srow, rowBytes);
                }
            } else {
                for (y = 0; y < dstH; y++) {
                    BYTE *drow = dstBase + ((DWORD)dstY + y) * (DWORD)dstGbl->lPitch + (DWORD)dstX * dstBytes;
                    const BYTE *srow = srcBase + ((DWORD)srcY + y) * (DWORD)srcGbl->lPitch + (DWORD)srcX * srcBytes;
                    memmove(drow, srow, rowBytes);
                }
            }
            goto flush_and_done;
        }

        /* Any overlapping same-surface color-key, stretch, or mirror blit defers to HEL */
        if (srcBase == dstBase && !(srcRight <= dstX || dstRight <= srcX || srcBottom <= dstY || dstBottom <= srcY)) {
            return DDHAL_DRIVER_NOTHANDLED;
        }

        /* General nearest-neighbor DDA Blt (stretch/shrink + mirror + src/dst color key, no 64-bit div) */
        if (flushVis)
            vxd_access_begin(0);
        {
            DWORD dy, accY = 0, sy = 0;
            for (dy = 0; dy < dstH; dy++) {
                DWORD useSy = mirrorY ? (srcH - 1u - sy) : sy;
                const BYTE *srow = srcBase + ((DWORD)srcY + useSy) * (DWORD)srcGbl->lPitch + (DWORD)srcX * srcBytes;
                BYTE *drow = dstBase + ((DWORD)dstY + dy) * (DWORD)dstGbl->lPitch + (DWORD)dstX * dstBytes;
                DWORD dx, accX = 0, sx = 0;

                for (dx = 0; dx < dstW; dx++) {
                    DWORD useSx = mirrorX ? (srcW - 1u - sx) : sx;
                    DWORD px = read_pixel(srow + useSx * srcBytes, srcBytes);
                    BOOL draw = TRUE;

                    if (hasSrcCK && px >= srcLo && px <= srcHi)
                        draw = FALSE;
                    if (draw && hasDstCK) {
                        DWORD dpx = read_pixel(drow + dx * dstBytes, dstBytes);
                        if (dpx < dstLo || dpx > dstHi)
                            draw = FALSE;
                    }
                    if (draw) {
                        write_pixel(drow + dx * dstBytes, dstBytes, px);
                    }

                    accX += srcW;
                    while (accX >= dstW) {
                        accX -= dstW;
                        sx++;
                    }
                }

                accY += srcH;
                while (accY >= dstH) {
                    accY -= dstH;
                    sy++;
                }
            }
        }
    }

flush_and_done:
    if (flushVis) {
        vxd_access_rect(visL, visT, visR, visB);
        vxd_access_end(0);
    }

    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalFlip(LPDDHAL_FLIPDATA pd) {
    FLATPTR targPtr;
    DWORD offset, flags;

    if (!ensure_hda() || !pd->lpSurfTarg || !pd->lpSurfTarg->lpGbl) {
        pd->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }

    targPtr = pd->lpSurfTarg->lpGbl->fpVidMem;
    if (targPtr < (FLATPTR)g_hda->vram_pm32) {
        pd->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }

    offset = (DWORD)(targPtr - (FLATPTR)g_hda->vram_pm32);
    if (g_hda->stride > g_hda->vram_size_virt || offset > (g_hda->vram_size_virt - g_hda->stride)) {
        pd->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }

    flags = (pd->dwFlags & DDFLIP_DONOTWAIT) ? FBHDA_SWAP_NOWAIT : 0u;
    pd->ddRVal = vxd_swap(offset, flags) ? DD_OK : DDERR_GENERIC;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalFlipToGDISurface(LPDDHAL_FLIPTOGDISURFACEDATA pd) {
    if (ensure_hda() && pd->dwToGDI && g_hda->surface != g_hda->system_surface) {
        vxd_swap(g_hda->system_surface, 0);
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalGetBltStatus(LPDDHAL_GETBLTSTATUSDATA pd) {
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalGetFlipStatus(LPDDHAL_GETFLIPSTATUSDATA pd) {
    if (ensure_hda() && g_hda->onflip != 0) {
        pd->ddRVal = DDERR_WASSTILLDRAWING;
    } else {
        pd->ddRVal = DD_OK;
    }
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalWaitForVerticalBlank(LPDDHAL_WAITFORVERTICALBLANKDATA pd) {
    DWORD now = GetTickCount();
    DWORD mod = now % 16u;

    if (pd->dwFlags & DDWAITVB_BLOCKBEGINEVENT) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    } else if (pd->dwFlags & DDWAITVB_I_TESTVB) {
        pd->bIsInVB = (mod < 2u) ? TRUE : FALSE;
    } else if (pd->dwFlags & (DDWAITVB_BLOCKBEGIN | DDWAITVB_BLOCKEND)) {
        DWORD waitMs = 16u - mod;
        if (waitMs > 0 && waitMs <= 16u) {
            Sleep(waitMs);
        }
    }

    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalSetExclusiveMode(LPDDHAL_SETEXCLUSIVEMODEDATA pd) {
    g_exclusive = (pd->dwEnterExcl != 0) ? TRUE : FALSE;
    if (ensure_hda() && !g_exclusive && g_hda->surface != g_hda->system_surface) {
        vxd_swap(g_hda->system_surface, 0);
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalSetColorKey(LPDDHAL_SETCOLORKEYDATA pd) {
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI HalGetDriverInfo(LPDDHAL_GETDRIVERINFODATA pd) {
    pd->ddRVal = DDERR_CURRENTLYNOTAVAIL;
    return DDHAL_DRIVER_NOTHANDLED;
}

/* =========================================================================
 * DLL Entrypoints (Called by ddraw.dll via DD32BITDRIVERDATA.szEntryPoint)
 * ========================================================================= */

BOOL WINAPI DriverInit(DWORD dwContext) {
    VMDAHAL_t *hal = (VMDAHAL_t *)dwContext;
    FBHDA_t *hda;

    if (!hal || hal->dwSize != sizeof(VMDAHAL_t) || hal->pFBHDA32 == 0)
        return FALSE;

    hda = (FBHDA_t *)hal->pFBHDA32;
    g_hal = hal;
    g_hda = hda;

    vxd_open(hda->vxdname);

    hal->hInstance     = (DWORD)g_hInst;
    hal->FBHDA_version = hda->version;

    populate_modes(hal, hda);

    hal->cb32.DestroyDriver        = NULL; /* Let 16-bit HALDestroyDriver clear lpDDHAL_SetInfo */
    hal->cb32.CanCreateSurface     = HalCanCreateSurface;
    hal->cb32.CreateSurface        = HalCreateSurface;
    hal->cb32.DestroySurface       = HalDestroySurface;
    hal->cb32.Flip                 = HalFlip;
    hal->cb32.Lock                 = HalLock;
    hal->cb32.Unlock               = HalUnlock;
    hal->cb32.Blt                  = HalBlt;
    hal->cb32.SetColorKey          = HalSetColorKey;
    hal->cb32.GetBltStatus         = HalGetBltStatus;
    hal->cb32.GetFlipStatus        = HalGetFlipStatus;
    hal->cb32.GetDriverInfo        = HalGetDriverInfo;
    hal->cb32.WaitForVerticalBlank = HalWaitForVerticalBlank;
    hal->cb32.SetExclusiveMode     = HalSetExclusiveMode;
    hal->cb32.FlipToGDISurface     = HalFlipToGDISurface;
    hal->cb32.SetMode              = NULL; /* Display mode switches use igfx98.drv!ReEnable */
    hal->cb32.flags                = DDHALINFO_ISPRIMARYDISPLAY | DDHALINFO_MODEXILLEGAL;

    return TRUE;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_hInst = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        vxd_close();
    }
    return TRUE;
}
