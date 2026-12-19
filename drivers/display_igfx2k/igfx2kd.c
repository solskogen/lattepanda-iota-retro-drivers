/*
 * igfx2kd.c - Windows 2000 SP4 Shadow-Buffered GDI Display Driver
 *             for LattePanda Iota (paired with igfx2k.sys video miniport)
 *
 * Key design:
 *   - Exposes a GDI-managed primary surface (STYPE_BITMAP) allocated by
 *     win32k.sys via EngCreateBitmap(..., NULL) in Write-Back (WB) cached
 *     system memory (avoids exhausting Win2k's small Session Paged Pool).
 *   - Hooks all 14 Win2k GDI drawing entry points and delegates them directly
 *     to win32k.sys Eng* helpers on the original SURFOBJ* (zero surface
 *     swapping, valid hdev/dhpdev/pvScan0 at all times):
 *       -> ZERO reads from Write-Combining (WC) VRAM (eliminates the ~10 MB/s
 *          WC-read penalty on scrolling, alpha blending, ROPs, text, cursors).
 *   - Flushes ONLY clipped dirty bounding rectangles from pso->pvScan0 to WC
 *     VRAM using write-only inline `rep movsl` (fast WC burst writes).
 *   - Omits hardware pointer hooks (DrvSetPointerShape/DrvMovePointer) and
 *     GCAPS_ASYNCMOVE so GDI renders the cursor cleanly in shadow RAM and
 *     flushes only the cursor rectangle to VRAM.
 *   - Pure freestanding kernel-mode native PE32 DLL: zero CRT, zero x87 FPU,
 *     imports strictly from win32k.sys.
 */

#define WIN32_LEAN_AND_MEAN
#include <stddef.h>
#include <windows.h>
#include <winioctl.h>
#include <winddi.h>
#include <ntddvdeo.h>

#ifndef DDI_DRIVER_VERSION_NT5
#define DDI_DRIVER_VERSION_NT5 0x00030000UL
#endif

#ifndef VIDEO_MODE_GRAPHICS
#define VIDEO_MODE_GRAPHICS       0x0002UL
#endif
#ifndef VIDEO_MODE_COLOR
#define VIDEO_MODE_COLOR          0x0001UL
#endif
#ifndef VIDEO_MODE_PALETTE_DRIVEN
#define VIDEO_MODE_PALETTE_DRIVEN 0x0004UL
#endif

#ifndef LA_GEOMETRIC
#define LA_GEOMETRIC 0x00000001UL
#endif

#ifndef FL_ZERO_MEMORY
#define FL_ZERO_MEMORY 0x00000001UL
#endif

#define IGFX2KD_TAG 0x32474649UL /* 'IFG2' */

#define IGFX2KD_HOOKS ( \
    HOOK_BITBLT | \
    HOOK_STRETCHBLT | \
    HOOK_PLGBLT | \
    HOOK_TEXTOUT | \
    HOOK_PAINT | \
    HOOK_STROKEPATH | \
    HOOK_FILLPATH | \
    HOOK_STROKEANDFILLPATH | \
    HOOK_LINETO | \
    HOOK_COPYBITS | \
    HOOK_STRETCHBLTROP | \
    HOOK_TRANSPARENTBLT | \
    HOOK_ALPHABLEND | \
    HOOK_GRADIENTFILL )

typedef struct _IGFX_PDEV {
    HANDLE   hDriver;
    HDEV     hdevEng;
    HSURF    hsurfEng;
    HPALETTE hpalDefault;

    ULONG    ulMode;
    ULONG    cxScreen;
    ULONG    cyScreen;
    ULONG    ulBitCount;
    ULONG    bytesPerPixel;
    LONG     lDeltaScreen;
    ULONG    iBitmapFormat;
    ULONG    flRed;
    ULONG    flGreen;
    ULONG    flBlue;
    ULONG    ulFrequency;

    PBYTE    pjVideoRamBase;
    PBYTE    pjScreen;
    ULONG    cjShadow;
    BOOLEAN  bShadowActive;
} IGFX_PDEV;

typedef struct _IGFX_ENUMRECTS {
    ULONG c;
    RECTL arcl[16];
} IGFX_ENUMRECTS;

/* ---- Minimal freestanding helpers (no CRT, no x87 FPU) ------------------ */

static __inline VOID igfx_zero(VOID *dst, ULONG len) {
    ULONG i;
    volatile UCHAR *p = (volatile UCHAR *)dst;
    for (i = 0; i < len; i++) {
        p[i] = 0;
    }
}

static __inline VOID igfx_copy(VOID *dst, const VOID *src, ULONG len) {
    ULONG i;
    UCHAR *d = (UCHAR *)dst;
    const UCHAR *s = (const UCHAR *)src;
    for (i = 0; i < len; i++) {
        d[i] = s[i];
    }
}

static __inline VOID igfx_copy_wstr(WCHAR *dst, ULONG maxChars, const WCHAR *src) {
    ULONG i = 0;
    while (src[i] != 0 && i + 1u < maxChars) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static __inline VOID igfx_rep_movsd(VOID *dst, const VOID *src, ULONG dwords) {
    if (dwords == 0UL) {
        return;
    }
    __asm__ __volatile__(
        "cld\n\t"
        "rep movsl"
        : "+D"(dst), "+S"(src), "+c"(dwords)
        :
        : "memory", "cc");
}

static ULONG igfx_count_bits(ULONG mask) {
    ULONG n = 0;
    while (mask != 0UL) {
        n += (mask & 1UL);
        mask >>= 1;
    }
    return n;
}

static ULONG igfx_primary_order(ULONG r, ULONG g, ULONG b) {
    if (r > g && g > b) return PRIMARY_ORDER_CBA; /* BGRX / RGB (LSB=B) */
    if (r < g && g < b) return PRIMARY_ORDER_ABC;
    if (r > b && b > g) return PRIMARY_ORDER_CAB;
    if (b > r && r > g) return PRIMARY_ORDER_BAC;
    if (g > r && r > b) return PRIMARY_ORDER_BCA;
    return PRIMARY_ORDER_CBA;
}

/* Integer-only conservative ceil(fabsf(bits)) for IEEE-754 float32 width.
 * Avoids emitting any x87 floating-point instructions in kernel mode. */
static LONG igfx_float_width_ceil(FLOATL fl) {
    ULONG bits = (ULONG)fl;
    ULONG exp_raw = (bits >> 23) & 0xFFUL;
    ULONG mant = bits & 0x007FFFFFUL;
    LONG exp_unbiased;
    ULONG val;

    if (exp_raw == 0UL) {
        return 1;
    }
    if (exp_raw == 0xFFUL) {
        return -1; /* Inf/NaN: caller should fall back to clip/screen bounds */
    }
    exp_unbiased = (LONG)exp_raw - 127;
    if (exp_unbiased < 0) {
        return 1;
    }
    if (exp_unbiased >= 11) {
        return 2048;
    }
    val = (0x00800000UL | mant) >> (23 - exp_unbiased);
    return (LONG)val + 1;
}

/* ---- Write-only dirty-rectangle flush (WB RAM shadow -> WC VRAM) -------- */

static __inline BOOLEAN igfx_normalize_clip_rect(
    LONG cx,
    LONG cy,
    const RECTL *in,
    RECTL *out)
{
    LONG l = in->left;
    LONG t = in->top;
    LONG r = in->right;
    LONG b = in->bottom;

    if (l > r) { LONG tmp = l; l = r; r = tmp; }
    if (t > b) { LONG tmp = t; t = b; b = tmp; }

    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > cx) r = cx;
    if (b > cy) b = cy;

    if (l >= r || t >= b) {
        return FALSE;
    }
    out->left = l;
    out->top = t;
    out->right = r;
    out->bottom = b;
    return TRUE;
}

static __inline BOOLEAN igfx_intersect_rect(
    const RECTL *a,
    const RECTL *b,
    RECTL *out)
{
    LONG l = (a->left > b->left) ? a->left : b->left;
    LONG t = (a->top > b->top) ? a->top : b->top;
    LONG r = (a->right < b->right) ? a->right : b->right;
    LONG bt = (a->bottom < b->bottom) ? a->bottom : b->bottom;
    if (l >= r || t >= bt) {
        return FALSE;
    }
    out->left = l;
    out->top = t;
    out->right = r;
    out->bottom = bt;
    return TRUE;
}

static VOID igfx_rect_union(RECTL *acc, BOOLEAN *have, const RECTL *r) {
    LONG l, t, ri, b;
    if (!r) return;
    l = r->left; t = r->top; ri = r->right; b = r->bottom;
    if (l > ri) { LONG tmp = l; l = ri; ri = tmp; }
    if (t > b) { LONG tmp = t; t = b; b = tmp; }
    if (l == ri || t == b) return;
    if (!*have) {
        acc->left = l; acc->top = t; acc->right = ri; acc->bottom = b;
        *have = TRUE;
    } else {
        if (l < acc->left) acc->left = l;
        if (t < acc->top) acc->top = t;
        if (ri > acc->right) acc->right = ri;
        if (b > acc->bottom) acc->bottom = b;
    }
}

static VOID igfx_flush_single_rect(IGFX_PDEV *ppdev, SURFOBJ *pso, const RECTL *prcl) {
    RECTL r;
    ULONG srcStride, dstStride, minStride;
    ULONG xByteOff, xByteEnd, dwords;
    LONG y, rows;
    const BYTE *src;
    BYTE *dst;

    if (!ppdev || !ppdev->bShadowActive || !ppdev->pjScreen ||
        !pso || !pso->pvScan0 || pso->lDelta <= 0) {
        return;
    }
    if (!igfx_normalize_clip_rect((LONG)ppdev->cxScreen, (LONG)ppdev->cyScreen, prcl, &r)) {
        return;
    }
    srcStride = (ULONG)pso->lDelta;
    dstStride = (ULONG)ppdev->lDeltaScreen;
    minStride = (srcStride < dstStride) ? srcStride : dstStride;
    xByteOff = ((ULONG)r.left * ppdev->bytesPerPixel) & ~3UL;
    xByteEnd = (((ULONG)r.right * ppdev->bytesPerPixel) + 3UL) & ~3UL;
    if (xByteEnd > minStride) {
        xByteEnd = minStride;
    }
    if (xByteEnd <= xByteOff) {
        return;
    }
    dwords = (xByteEnd - xByteOff) >> 2;
    rows = r.bottom - r.top;

    src = (const BYTE *)pso->pvScan0 + (ULONG)r.top * srcStride + xByteOff;
    dst = ppdev->pjScreen + (ULONG)r.top * dstStride + xByteOff;

    if (xByteOff == 0UL && xByteEnd == dstStride && srcStride == dstStride) {
        igfx_rep_movsd(dst, src, dwords * (ULONG)rows);
    } else {
        for (y = 0; y < rows; y++) {
            igfx_rep_movsd(dst, src, dwords);
            src += srcStride;
            dst += dstStride;
        }
    }
}

static VOID igfx_flush_rect(IGFX_PDEV *ppdev, SURFOBJ *pso, CLIPOBJ *pco, const RECTL *prcl) {
    RECTL base, inter;

    if (!ppdev || !ppdev->bShadowActive || !pso || !pso->pvScan0 || pso->lDelta <= 0) {
        return;
    }
    if (prcl) {
        if (!igfx_normalize_clip_rect((LONG)ppdev->cxScreen, (LONG)ppdev->cyScreen, prcl, &base)) {
            return;
        }
    } else {
        base.left = 0;
        base.top = 0;
        base.right = (LONG)ppdev->cxScreen;
        base.bottom = (LONG)ppdev->cyScreen;
    }

    if (!pco || pco->iDComplexity == DC_TRIVIAL) {
        igfx_flush_single_rect(ppdev, pso, &base);
        return;
    }

    if (!igfx_intersect_rect(&base, &pco->rclBounds, &inter)) {
        return;
    }

    if (pco->iDComplexity == DC_RECT) {
        igfx_flush_single_rect(ppdev, pso, &inter);
        return;
    }

    {
        IGFX_ENUMRECTS er;
        BOOL more;
        ULONG i;
        CLIPOBJ_cEnumStart(pco, FALSE, CT_RECTANGLES, CD_ANY, 0);
        do {
            RECTL sub;
            more = CLIPOBJ_bEnum(pco, sizeof(er), (ULONG *)&er);
            if (er.c > 16UL) er.c = 16UL;
            for (i = 0; i < er.c; i++) {
                if (igfx_intersect_rect(&inter, &er.arcl[i], &sub)) {
                    igfx_flush_single_rect(ppdev, pso, &sub);
                }
            }
        } while (more);
    }
}

static VOID igfx_flush_full(IGFX_PDEV *ppdev, SURFOBJ *pso) {
    RECTL full;
    if (!ppdev || !ppdev->bShadowActive || !pso) return;
    full.left = 0;
    full.top = 0;
    full.right = (LONG)ppdev->cxScreen;
    full.bottom = (LONG)ppdev->cyScreen;
    igfx_flush_single_rect(ppdev, pso, &full);
}

static __inline IGFX_PDEV *igfx_target_pdev(SURFOBJ *pso) {
    if (pso && pso->dhpdev) {
        IGFX_PDEV *ppdev = (IGFX_PDEV *)pso->dhpdev;
        if (ppdev->bShadowActive && pso->hsurf == ppdev->hsurfEng && pso->pvScan0) {
            return ppdev;
        }
    }
    return NULL;
}

static VOID igfx_path_bounds(PATHOBJ *ppo, LONG pad, RECTL *out) {
    RECTFX fx;
    PATHOBJ_vGetBounds(ppo, &fx);
    out->left   = (fx.xLeft >> 4) - pad;
    out->top    = (fx.yTop >> 4) - pad;
    out->right  = ((fx.xRight + 15) >> 4) + pad;
    out->bottom = ((fx.yBottom + 15) >> 4) + pad;
}

/* ---- Miniport mode query helper ----------------------------------------- */

static ULONG igfx_query_modes(HANDLE hDriver, VIDEO_MODE_INFORMATION **ppModes, ULONG *pStride) {
    VIDEO_NUM_MODES nm;
    DWORD returned = 0;
    ULONG bufSize;
    VIDEO_MODE_INFORMATION *modes;

    *ppModes = NULL;
    if (pStride) *pStride = sizeof(VIDEO_MODE_INFORMATION);

    igfx_zero(&nm, sizeof(nm));
    if (EngDeviceIoControl(hDriver,
                           IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES,
                           NULL, 0,
                           &nm, sizeof(nm),
                           &returned) != 0) {
        return 0;
    }
    if (nm.NumModes == 0UL || nm.ModeInformationLength < sizeof(VIDEO_MODE_INFORMATION)) {
        return 0;
    }
    bufSize = nm.NumModes * nm.ModeInformationLength;
    modes = (VIDEO_MODE_INFORMATION *)EngAllocMem(FL_ZERO_MEMORY, bufSize, IGFX2KD_TAG);
    if (!modes) {
        return 0;
    }
    if (EngDeviceIoControl(hDriver,
                           IOCTL_VIDEO_QUERY_AVAIL_MODES,
                           NULL, 0,
                           modes, bufSize,
                           &returned) != 0) {
        EngFreeMem(modes);
        return 0;
    }
    *ppModes = modes;
    if (pStride) *pStride = nm.ModeInformationLength;
    return nm.NumModes;
}

static BOOLEAN igfx_mode_valid(const VIDEO_MODE_INFORMATION *vm) {
    if ((vm->AttributeFlags & (VIDEO_MODE_GRAPHICS | VIDEO_MODE_COLOR)) !=
        (VIDEO_MODE_GRAPHICS | VIDEO_MODE_COLOR)) {
        return FALSE;
    }
    if (vm->NumberOfPlanes != 1u) {
        return FALSE;
    }
    if (vm->BitsPerPlane != 8u && vm->BitsPerPlane != 16u &&
        vm->BitsPerPlane != 24u && vm->BitsPerPlane != 32u) {
        return FALSE;
    }
    if (vm->VisScreenWidth == 0UL || vm->VisScreenHeight == 0UL || vm->ScreenStride == 0UL) {
        return FALSE;
    }
    return TRUE;
}

static ULONG igfx_bpp_to_bmf(ULONG bpp) {
    switch (bpp) {
    case 8u:  return BMF_8BPP;
    case 16u: return BMF_16BPP;
    case 24u: return BMF_24BPP;
    case 32u: return BMF_32BPP;
    default:  return 0UL;
    }
}

static ULONG igfx_bpp_to_htfmt(ULONG bpp) {
    switch (bpp) {
    case 8u:  return HT_FORMAT_8BPP;
    case 16u: return HT_FORMAT_16BPP;
    case 24u: return HT_FORMAT_24BPP;
    case 32u: return HT_FORMAT_32BPP;
    default:  return HT_FORMAT_32BPP;
    }
}

/* ---- Default 8bpp palette helper ---------------------------------------- */

static HPALETTE igfx_create_palette(const IGFX_PDEV *ppdev) {
    if (ppdev->ulBitCount != 8u) {
        return EngCreatePalette(PAL_BITFIELDS, 0, NULL,
                                ppdev->flRed, ppdev->flGreen, ppdev->flBlue);
    }
    {
        ULONG *entries = (ULONG *)EngAllocMem(FL_ZERO_MEMORY, 256u * sizeof(ULONG), IGFX2KD_TAG);
        HPALETTE hpal;
        ULONG i;
        if (!entries) {
            return NULL;
        }
        /* Build a simple 6x6x6 RGB cube + grayscale fallback */
        for (i = 0; i < 256u; i++) {
            ULONG r, g, b;
            if (i < 216u) {
                r = ((i / 36u) * 255u) / 5u;
                g = (((i / 6u) % 6u) * 255u) / 5u;
                b = ((i % 6u) * 255u) / 5u;
            } else {
                ULONG gray = ((i - 216u) * 255u) / 39u;
                r = gray; g = gray; b = gray;
            }
            entries[i] = r | (g << 8) | (b << 16);
        }
        hpal = EngCreatePalette(PAL_INDEXED, 256u, entries, 0, 0, 0);
        EngFreeMem(entries);
        return hpal;
    }
}

/* ---- Core DDI entry points ---------------------------------------------- */

static ULONG APIENTRY Igfx2kdGetModes(HANDLE hDriver, ULONG cjSize, DEVMODEW *pdm) {
    VIDEO_MODE_INFORMATION *modes = NULL;
    ULONG stride = 0;
    ULONG count;
    ULONG validCount = 0;
    ULONG i;

    count = igfx_query_modes(hDriver, &modes, &stride);
    if (count == 0UL || !modes) {
        return 0UL;
    }

    for (i = 0; i < count; i++) {
        const VIDEO_MODE_INFORMATION *vm =
            (const VIDEO_MODE_INFORMATION *)((const BYTE *)modes + i * stride);
        if (igfx_mode_valid(vm)) {
            validCount++;
        }
    }

    if (!pdm) {
        EngFreeMem(modes);
        return validCount * (ULONG)sizeof(DEVMODEW);
    }

    {
        ULONG outMax = cjSize / (ULONG)sizeof(DEVMODEW);
        ULONG outIdx = 0;
        for (i = 0; i < count && outIdx < outMax; i++) {
            const VIDEO_MODE_INFORMATION *vm =
                (const VIDEO_MODE_INFORMATION *)((const BYTE *)modes + i * stride);
            DEVMODEW *dm;
            if (!igfx_mode_valid(vm)) {
                continue;
            }
            dm = &pdm[outIdx++];
            igfx_zero(dm, sizeof(*dm));
            igfx_copy_wstr(dm->dmDeviceName, CCHDEVICENAME, L"igfx2kd");
            dm->dmSpecVersion = DM_SPECVERSION;
            dm->dmDriverVersion = DM_SPECVERSION;
            dm->dmSize = sizeof(DEVMODEW);
            dm->dmDriverExtra = 0;
            dm->dmBitsPerPel = vm->BitsPerPlane;
            dm->dmPelsWidth = vm->VisScreenWidth;
            dm->dmPelsHeight = vm->VisScreenHeight;
            dm->dmDisplayFrequency = vm->Frequency ? vm->Frequency : 60UL;
            dm->dmDisplayFlags = 0;
            dm->dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT |
                           DM_DISPLAYFREQUENCY | DM_DISPLAYFLAGS;
        }
        EngFreeMem(modes);
        return outIdx * (ULONG)sizeof(DEVMODEW);
    }
}

static DHPDEV APIENTRY Igfx2kdEnablePDEV(
    DEVMODEW *pdm,
    LPWSTR pwszLogAddress,
    ULONG cPat,
    HSURF *phsurfPatterns,
    ULONG cjCaps,
    ULONG *pdevcaps,
    ULONG cjDevInfo,
    DEVINFO *pdi,
    HDEV hdev,
    LPWSTR pwszDeviceName,
    HANDLE hDriver)
{
    VIDEO_MODE_INFORMATION *modes = NULL;
    const VIDEO_MODE_INFORMATION *chosen = NULL;
    ULONG stride = 0, count, i;
    IGFX_PDEV *ppdev;
    GDIINFO gdi;
    DEVINFO dev;

    (void)pwszLogAddress;
    (void)cPat;
    (void)phsurfPatterns;
    (void)hdev;
    (void)pwszDeviceName;

    ppdev = (IGFX_PDEV *)EngAllocMem(FL_ZERO_MEMORY, sizeof(IGFX_PDEV), IGFX2KD_TAG);
    if (!ppdev) {
        return NULL;
    }
    ppdev->hDriver = hDriver;

    count = igfx_query_modes(hDriver, &modes, &stride);
    if (count == 0UL || !modes) {
        EngFreeMem(ppdev);
        return NULL;
    }

    if (pdm && pdm->dmPelsWidth != 0UL && pdm->dmPelsHeight != 0UL && pdm->dmBitsPerPel != 0UL) {
        for (i = 0; i < count; i++) {
            const VIDEO_MODE_INFORMATION *vm =
                (const VIDEO_MODE_INFORMATION *)((const BYTE *)modes + i * stride);
            if (!igfx_mode_valid(vm)) continue;
            if (vm->VisScreenWidth == pdm->dmPelsWidth &&
                vm->VisScreenHeight == pdm->dmPelsHeight &&
                vm->BitsPerPlane == pdm->dmBitsPerPel) {
                if (!chosen || (pdm->dmDisplayFrequency != 0UL &&
                                vm->Frequency == pdm->dmDisplayFrequency)) {
                    chosen = vm;
                    if (pdm->dmDisplayFrequency != 0UL &&
                        vm->Frequency == pdm->dmDisplayFrequency) {
                        break;
                    }
                }
            }
        }
    }
    if (!chosen) {
        for (i = 0; i < count; i++) {
            const VIDEO_MODE_INFORMATION *vm =
                (const VIDEO_MODE_INFORMATION *)((const BYTE *)modes + i * stride);
            if (igfx_mode_valid(vm)) {
                chosen = vm;
                break;
            }
        }
    }
    if (!chosen) {
        EngFreeMem(modes);
        EngFreeMem(ppdev);
        return NULL;
    }

    ppdev->ulMode = chosen->ModeIndex;
    ppdev->cxScreen = chosen->VisScreenWidth;
    ppdev->cyScreen = chosen->VisScreenHeight;
    ppdev->ulBitCount = chosen->BitsPerPlane;
    ppdev->bytesPerPixel = chosen->BitsPerPlane >> 3;
    ppdev->lDeltaScreen = (LONG)chosen->ScreenStride;
    ppdev->iBitmapFormat = igfx_bpp_to_bmf(chosen->BitsPerPlane);
    ppdev->flRed = chosen->RedMask;
    ppdev->flGreen = chosen->GreenMask;
    ppdev->flBlue = chosen->BlueMask;
    ppdev->ulFrequency = chosen->Frequency ? chosen->Frequency : 60UL;
    ppdev->cjShadow = (ULONG)ppdev->lDeltaScreen * ppdev->cyScreen;

    /* Fill GDIINFO */
    igfx_zero(&gdi, sizeof(gdi));
    gdi.ulVersion = GDI_DRIVER_VERSION;
    gdi.ulTechnology = DT_RASDISPLAY;
    gdi.ulHorzSize = chosen->XMillimeter ? chosen->XMillimeter : 320UL;
    gdi.ulVertSize = chosen->YMillimeter ? chosen->YMillimeter : 240UL;
    gdi.ulHorzRes = ppdev->cxScreen;
    gdi.ulVertRes = ppdev->cyScreen;
    gdi.cBitsPixel = ppdev->ulBitCount;
    gdi.cPlanes = 1UL;
    gdi.ulNumColors = (ppdev->ulBitCount == 8u) ? 20UL : (ULONG)-1L;
    gdi.flRaster = 0UL;
    gdi.ulLogPixelsX = (pdm && pdm->dmLogPixels) ? (ULONG)pdm->dmLogPixels : 96UL;
    gdi.ulLogPixelsY = gdi.ulLogPixelsX;
    gdi.flTextCaps = TC_RA_ABLE;
    gdi.ulDACRed = (ppdev->ulBitCount == 8u) ? 6UL : igfx_count_bits(ppdev->flRed);
    gdi.ulDACGreen = (ppdev->ulBitCount == 8u) ? 6UL : igfx_count_bits(ppdev->flGreen);
    gdi.ulDACBlue = (ppdev->ulBitCount == 8u) ? 6UL : igfx_count_bits(ppdev->flBlue);
    if (gdi.ulDACRed == 0UL) gdi.ulDACRed = 8UL;
    if (gdi.ulDACGreen == 0UL) gdi.ulDACGreen = 8UL;
    if (gdi.ulDACBlue == 0UL) gdi.ulDACBlue = 8UL;
    gdi.ulAspectX = 36UL;
    gdi.ulAspectY = 36UL;
    gdi.ulAspectXY = 51UL;
    gdi.xStyleStep = 1L;
    gdi.yStyleStep = 1L;
    gdi.denStyleStep = 3L;
    gdi.ptlPhysOffset.x = 0L;
    gdi.ptlPhysOffset.y = 0L;
    gdi.szlPhysSize.cx = 0L;
    gdi.szlPhysSize.cy = 0L;
    gdi.ulNumPalReg = (ppdev->ulBitCount == 8u) ? 256UL : 0UL;
    /* Standard sRGB CIE coordinates (28.4 fixed? No, 10000-scaled integers) */
    gdi.ciDevice.Red.x = 6700;
    gdi.ciDevice.Red.y = 3300;
    gdi.ciDevice.Red.Y = 0;
    gdi.ciDevice.Green.x = 2100;
    gdi.ciDevice.Green.y = 7100;
    gdi.ciDevice.Green.Y = 0;
    gdi.ciDevice.Blue.x = 1400;
    gdi.ciDevice.Blue.y = 800;
    gdi.ciDevice.Blue.Y = 0;
    gdi.ciDevice.Cyan.x = 1750;
    gdi.ciDevice.Cyan.y = 3950;
    gdi.ciDevice.Cyan.Y = 0;
    gdi.ciDevice.Magenta.x = 4050;
    gdi.ciDevice.Magenta.y = 2050;
    gdi.ciDevice.Magenta.Y = 0;
    gdi.ciDevice.Yellow.x = 4400;
    gdi.ciDevice.Yellow.y = 5200;
    gdi.ciDevice.Yellow.Y = 0;
    gdi.ciDevice.AlignmentWhite.x = 3127;
    gdi.ciDevice.AlignmentWhite.y = 3290;
    gdi.ciDevice.AlignmentWhite.Y = 0;
    gdi.ciDevice.RedGamma = 20000;
    gdi.ciDevice.GreenGamma = 20000;
    gdi.ciDevice.BlueGamma = 20000;
    gdi.ulDevicePelsDPI = 0UL;
    gdi.ulPrimaryOrder = igfx_primary_order(ppdev->flRed, ppdev->flGreen, ppdev->flBlue);
    gdi.ulHTPatternSize = HT_PATSIZE_4x4_M;
    gdi.ulHTOutputFormat = igfx_bpp_to_htfmt(ppdev->ulBitCount);
    gdi.flHTFlags = HT_FLAG_ADDITIVE_PRIMS;
    gdi.ulVRefresh = ppdev->ulFrequency;
    gdi.ulBltAlignment = 1UL;
    gdi.ulPanningHorzRes = ppdev->cxScreen;
    gdi.ulPanningVertRes = ppdev->cyScreen;
    gdi.xPanningAlignment = 0UL;
    gdi.yPanningAlignment = 0UL;
    gdi.flShadeBlend = SB_CONST_ALPHA | SB_PIXEL_ALPHA | SB_PREMULT_ALPHA |
                       SB_GRAD_RECT | SB_GRAD_TRI;

    /* Fill DEVINFO */
    igfx_zero(&dev, sizeof(dev));
    dev.flGraphicsCaps = GCAPS_OPAQUERECT |
                         ((ppdev->ulBitCount == 8u) ? GCAPS_PALMANAGED : 0UL);
    dev.lfDefaultFont.lfHeight = 16;
    dev.lfDefaultFont.lfWidth = 7;
    dev.lfDefaultFont.lfWeight = 700;
    dev.lfDefaultFont.lfCharSet = DEFAULT_CHARSET;
    dev.lfDefaultFont.lfOutPrecision = OUT_DEFAULT_PRECIS;
    dev.lfDefaultFont.lfClipPrecision = CLIP_DEFAULT_PRECIS;
    dev.lfDefaultFont.lfQuality = DEFAULT_QUALITY;
    dev.lfDefaultFont.lfPitchAndFamily = VARIABLE_PITCH | FF_SWISS;
    igfx_copy_wstr(dev.lfDefaultFont.lfFaceName, LF_FACESIZE, L"System");

    dev.lfAnsiVarFont.lfHeight = 12;
    dev.lfAnsiVarFont.lfWeight = 400;
    dev.lfAnsiVarFont.lfCharSet = ANSI_CHARSET;
    dev.lfAnsiVarFont.lfPitchAndFamily = VARIABLE_PITCH | FF_SWISS;
    igfx_copy_wstr(dev.lfAnsiVarFont.lfFaceName, LF_FACESIZE, L"MS Sans Serif");

    dev.lfAnsiFixFont.lfHeight = 12;
    dev.lfAnsiFixFont.lfWidth = 9;
    dev.lfAnsiFixFont.lfWeight = 400;
    dev.lfAnsiFixFont.lfCharSet = ANSI_CHARSET;
    dev.lfAnsiFixFont.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    igfx_copy_wstr(dev.lfAnsiFixFont.lfFaceName, LF_FACESIZE, L"Courier");

    dev.cFonts = 0UL;
    dev.iDitherFormat = ppdev->iBitmapFormat;
    dev.cxDither = 0u;
    dev.cyDither = 0u;
    dev.hpalDefault = igfx_create_palette(ppdev);
    ppdev->hpalDefault = dev.hpalDefault;

    EngFreeMem(modes);

    if (!dev.hpalDefault) {
        EngFreeMem(ppdev);
        return NULL;
    }

    if (pdevcaps && cjCaps > 0UL) {
        ULONG n = (cjCaps < sizeof(gdi)) ? cjCaps : (ULONG)sizeof(gdi);
        igfx_copy(pdevcaps, &gdi, n);
    }
    if (pdi && cjDevInfo > 0UL) {
        ULONG n = (cjDevInfo < sizeof(dev)) ? cjDevInfo : (ULONG)sizeof(dev);
        igfx_copy(pdi, &dev, n);
    }

    return (DHPDEV)ppdev;
}

static VOID APIENTRY Igfx2kdCompletePDEV(DHPDEV dhpdev, HDEV hdev) {
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    if (ppdev) {
        ppdev->hdevEng = hdev;
    }
}

static VOID APIENTRY Igfx2kdDisablePDEV(DHPDEV dhpdev) {
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    if (!ppdev) {
        return;
    }
    if (ppdev->hpalDefault) {
        EngDeletePalette(ppdev->hpalDefault);
        ppdev->hpalDefault = NULL;
    }
    EngFreeMem(ppdev);
}

static HSURF APIENTRY Igfx2kdEnableSurface(DHPDEV dhpdev) {
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    VIDEO_MODE vmode;
    VIDEO_MEMORY vm;
    VIDEO_MEMORY_INFORMATION vmi;
    DWORD returned = 0;
    SIZEL sizl;

    if (!ppdev) {
        return NULL;
    }

    igfx_zero(&vmode, sizeof(vmode));
    vmode.RequestedMode = ppdev->ulMode;
    if (EngDeviceIoControl(ppdev->hDriver,
                           IOCTL_VIDEO_SET_CURRENT_MODE,
                           &vmode, sizeof(vmode),
                           NULL, 0,
                           &returned) != 0) {
        return NULL;
    }

    igfx_zero(&vm, sizeof(vm));
    igfx_zero(&vmi, sizeof(vmi));
    if (EngDeviceIoControl(ppdev->hDriver,
                           IOCTL_VIDEO_MAP_VIDEO_MEMORY,
                           &vm, sizeof(vm),
                           &vmi, sizeof(vmi),
                           &returned) != 0) {
        return NULL;
    }

    ppdev->pjVideoRamBase = (PBYTE)vmi.VideoRamBase;
    ppdev->pjScreen = (PBYTE)vmi.FrameBufferBase;
    if (!ppdev->pjScreen || vmi.FrameBufferLength < ppdev->cjShadow) {
        goto fail_unmap;
    }

    sizl.cx = (LONG)ppdev->cxScreen;
    sizl.cy = (LONG)ppdev->cyScreen;

    /* Primary path: GDI-managed WB RAM shadow bitmap (pvBits == NULL uses
     * win32k.sys large-bitmap allocator, preserving Session Paged Pool). */
    ppdev->hsurfEng = (HSURF)EngCreateBitmap(sizl,
                                             ppdev->lDeltaScreen,
                                             ppdev->iBitmapFormat,
                                             BMF_TOPDOWN,
                                             NULL);
    if (ppdev->hsurfEng) {
        if (EngAssociateSurface(ppdev->hsurfEng, ppdev->hdevEng, IGFX2KD_HOOKS)) {
            SURFOBJ *pso = EngLockSurface(ppdev->hsurfEng);
            if (pso && pso->pvScan0 && pso->lDelta > 0) {
                ppdev->bShadowActive = TRUE;
                igfx_flush_full(ppdev, pso);
                EngUnlockSurface(pso);
                return ppdev->hsurfEng;
            }
            if (pso) {
                EngUnlockSurface(pso);
            }
        }
        EngDeleteSurface(ppdev->hsurfEng);
        ppdev->hsurfEng = NULL;
    }

    /* Graceful fallback if GDI shadow allocation failed: direct unhooked LFB */
    ppdev->bShadowActive = FALSE;
    ppdev->hsurfEng = (HSURF)EngCreateBitmap(sizl,
                                             ppdev->lDeltaScreen,
                                             ppdev->iBitmapFormat,
                                             BMF_TOPDOWN,
                                             ppdev->pjScreen);
    if (ppdev->hsurfEng) {
        if (EngAssociateSurface(ppdev->hsurfEng, ppdev->hdevEng, 0UL)) {
            return ppdev->hsurfEng;
        }
        EngDeleteSurface(ppdev->hsurfEng);
        ppdev->hsurfEng = NULL;
    }

fail_unmap:
    vm.RequestedVirtualAddress = ppdev->pjVideoRamBase;
    EngDeviceIoControl(ppdev->hDriver,
                       IOCTL_VIDEO_UNMAP_VIDEO_MEMORY,
                       &vm, sizeof(vm),
                       NULL, 0,
                       &returned);
    ppdev->pjVideoRamBase = NULL;
    ppdev->pjScreen = NULL;
    return NULL;
}

static VOID APIENTRY Igfx2kdDisableSurface(DHPDEV dhpdev) {
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    VIDEO_MEMORY vm;
    DWORD returned = 0;

    if (!ppdev) {
        return;
    }
    ppdev->bShadowActive = FALSE;

    if (ppdev->hsurfEng) {
        EngDeleteSurface(ppdev->hsurfEng);
        ppdev->hsurfEng = NULL;
    }
    if (ppdev->pjVideoRamBase) {
        vm.RequestedVirtualAddress = ppdev->pjVideoRamBase;
        EngDeviceIoControl(ppdev->hDriver,
                           IOCTL_VIDEO_UNMAP_VIDEO_MEMORY,
                           &vm, sizeof(vm),
                           NULL, 0,
                           &returned);
        ppdev->pjVideoRamBase = NULL;
        ppdev->pjScreen = NULL;
    }
}

static BOOL APIENTRY Igfx2kdAssertMode(DHPDEV dhpdev, BOOL bEnable) {
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    DWORD returned = 0;

    if (!ppdev) {
        return FALSE;
    }
    if (!bEnable) {
        EngDeviceIoControl(ppdev->hDriver,
                           IOCTL_VIDEO_RESET_DEVICE,
                           NULL, 0,
                           NULL, 0,
                           &returned);
        return TRUE;
    }
    {
        VIDEO_MODE vmode;
        igfx_zero(&vmode, sizeof(vmode));
        vmode.RequestedMode = ppdev->ulMode;
        if (EngDeviceIoControl(ppdev->hDriver,
                               IOCTL_VIDEO_SET_CURRENT_MODE,
                               &vmode, sizeof(vmode),
                               NULL, 0,
                               &returned) != 0) {
            return FALSE;
        }
        if (ppdev->bShadowActive && ppdev->hsurfEng) {
            SURFOBJ *pso = EngLockSurface(ppdev->hsurfEng);
            if (pso) {
                igfx_flush_full(ppdev, pso);
                EngUnlockSurface(pso);
            }
        }
        return TRUE;
    }
}

static BOOL APIENTRY Igfx2kdResetPDEV(DHPDEV dhpdevOld, DHPDEV dhpdevNew) {
    (void)dhpdevOld;
    (void)dhpdevNew;
    return TRUE;
}

static VOID APIENTRY Igfx2kdDisableDriver(VOID) {
}

static BOOL APIENTRY Igfx2kdSetPalette(
    DHPDEV dhpdev,
    PALOBJ *ppalo,
    FLONG fl,
    ULONG iStart,
    ULONG cColors)
{
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    ULONG bufSize;
    VIDEO_CLUT *clut;
    DWORD returned = 0;
    BOOL ok = FALSE;

    (void)fl;
    if (!ppdev || !ppalo || cColors == 0UL || cColors > 256UL || iStart + cColors > 256UL) {
        return FALSE;
    }
    if (ppdev->ulBitCount != 8u) {
        return TRUE;
    }
    bufSize = (ULONG)FIELD_OFFSET(VIDEO_CLUT, LookupTable) + cColors * (ULONG)sizeof(VIDEO_CLUTDATA);
    clut = (VIDEO_CLUT *)EngAllocMem(FL_ZERO_MEMORY, bufSize, IGFX2KD_TAG);
    if (!clut) {
        return FALSE;
    }
    clut->NumEntries = (USHORT)cColors;
    clut->FirstEntry = (USHORT)iStart;
    if (PALOBJ_cGetColors(ppalo, iStart, cColors, (ULONG *)clut->LookupTable) == cColors) {
        if (EngDeviceIoControl(ppdev->hDriver,
                               IOCTL_VIDEO_SET_COLOR_REGISTERS,
                               clut, bufSize,
                               NULL, 0,
                               &returned) == 0) {
            ok = TRUE;
        }
    }
    EngFreeMem(clut);
    return ok;
}

/* ---- 14 GDI Drawing Hooks (all render to WB RAM shadow, flush WC) ------- */

static BOOL APIENTRY Igfx2kdBitBlt(
    SURFOBJ *psoTrg,
    SURFOBJ *psoSrc,
    SURFOBJ *psoMask,
    CLIPOBJ *pco,
    XLATEOBJ *pxlo,
    RECTL *prclTrg,
    POINTL *pptlSrc,
    POINTL *pptlMask,
    BRUSHOBJ *pbo,
    POINTL *pptlBrush,
    ROP4 rop4)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(psoTrg);
    BOOL ok = EngBitBlt(psoTrg, psoSrc, psoMask, pco, pxlo, prclTrg,
                        pptlSrc, pptlMask, pbo, pptlBrush, rop4);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, psoTrg, pco, prclTrg);
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdCopyBits(
    SURFOBJ *psoDest,
    SURFOBJ *psoSrc,
    CLIPOBJ *pco,
    XLATEOBJ *pxlo,
    RECTL *prclDest,
    POINTL *pptlSrc)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(psoDest);
    BOOL ok = EngCopyBits(psoDest, psoSrc, pco, pxlo, prclDest, pptlSrc);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, psoDest, pco, prclDest);
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdTextOut(
    SURFOBJ *pso,
    STROBJ *pstro,
    FONTOBJ *pfo,
    CLIPOBJ *pco,
    RECTL *prclExtra,
    RECTL *prclOpaque,
    BRUSHOBJ *pboFore,
    BRUSHOBJ *pboOpaque,
    POINTL *pptlOrg,
    MIX mix)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(pso);
    BOOL ok = EngTextOut(pso, pstro, pfo, pco, prclExtra, prclOpaque,
                         pboFore, pboOpaque, pptlOrg, mix);
    if (ok && ppdevTrg) {
        RECTL dirty;
        BOOLEAN have = FALSE;
        if (pstro) {
            igfx_rect_union(&dirty, &have, &pstro->rclBkGround);
        }
        if (prclOpaque) {
            igfx_rect_union(&dirty, &have, prclOpaque);
        }
        if (prclExtra) {
            const RECTL *re = prclExtra;
            ULONG guard = 0;
            while ((re->left | re->top | re->right | re->bottom) != 0 && guard < 256UL) {
                igfx_rect_union(&dirty, &have, re);
                re++;
                guard++;
            }
        }
        if (have) {
            igfx_flush_rect(ppdevTrg, pso, pco, &dirty);
        } else {
            igfx_flush_rect(ppdevTrg, pso, pco, pco ? &pco->rclBounds : NULL);
        }
    }
    return ok;
}

static LONG igfx_line_pad(const LINEATTRS *pla, BOOLEAN *useBoundsFallback) {
    *useBoundsFallback = FALSE;
    if (!pla) {
        return 2;
    }
    if (pla->fl & LA_GEOMETRIC) {
        LONG w = igfx_float_width_ceil(pla->elWidth.e);
        if (w < 0 || w > 512) {
            *useBoundsFallback = TRUE;
            return 2;
        }
        return (w / 2) + 4;
    }
    return (pla->elWidth.l > 1 ? pla->elWidth.l : 2) + 2;
}

static BOOL APIENTRY Igfx2kdStrokePath(
    SURFOBJ *pso,
    PATHOBJ *ppo,
    CLIPOBJ *pco,
    XFORMOBJ *pxo,
    BRUSHOBJ *pbo,
    POINTL *pptlBrushOrg,
    LINEATTRS *plineattrs,
    MIX mix)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(pso);
    RECTL dirty;
    BOOLEAN fallback = FALSE;
    BOOL ok;

    if (ppdevTrg && ppo) {
        LONG pad = igfx_line_pad(plineattrs, &fallback);
        if (!fallback) {
            igfx_path_bounds(ppo, pad, &dirty);
        }
    } else {
        fallback = TRUE;
    }

    ok = EngStrokePath(pso, ppo, pco, pxo, pbo, pptlBrushOrg, plineattrs, mix);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, pso, pco, fallback ? (pco ? &pco->rclBounds : NULL) : &dirty);
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdFillPath(
    SURFOBJ *pso,
    PATHOBJ *ppo,
    CLIPOBJ *pco,
    BRUSHOBJ *pbo,
    POINTL *pptlBrushOrg,
    MIX mix,
    FLONG flOptions)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(pso);
    RECTL dirty;
    BOOL haveBounds = FALSE;
    BOOL ok;

    if (ppdevTrg && ppo) {
        igfx_path_bounds(ppo, 1, &dirty);
        haveBounds = TRUE;
    }

    ok = EngFillPath(pso, ppo, pco, pbo, pptlBrushOrg, mix, flOptions);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, pso, pco, haveBounds ? &dirty : (pco ? &pco->rclBounds : NULL));
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdStrokeAndFillPath(
    SURFOBJ *pso,
    PATHOBJ *ppo,
    CLIPOBJ *pco,
    XFORMOBJ *pxo,
    BRUSHOBJ *pboStroke,
    LINEATTRS *plineattrs,
    BRUSHOBJ *pboFill,
    POINTL *pptlBrushOrg,
    MIX mixFill,
    FLONG flOptions)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(pso);
    RECTL dirty;
    BOOLEAN fallback = FALSE;
    BOOL ok;

    if (ppdevTrg && ppo) {
        LONG pad = igfx_line_pad(plineattrs, &fallback);
        if (!fallback) {
            igfx_path_bounds(ppo, pad, &dirty);
        }
    } else {
        fallback = TRUE;
    }

    ok = EngStrokeAndFillPath(pso, ppo, pco, pxo, pboStroke, plineattrs,
                              pboFill, pptlBrushOrg, mixFill, flOptions);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, pso, pco, fallback ? (pco ? &pco->rclBounds : NULL) : &dirty);
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdPaint(
    SURFOBJ *pso,
    CLIPOBJ *pco,
    BRUSHOBJ *pbo,
    POINTL *pptlBrushOrg,
    MIX mix)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(pso);
    BOOL ok = EngPaint(pso, pco, pbo, pptlBrushOrg, mix);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, pso, pco, pco ? &pco->rclBounds : NULL);
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdLineTo(
    SURFOBJ *pso,
    CLIPOBJ *pco,
    BRUSHOBJ *pbo,
    LONG x1,
    LONG y1,
    LONG x2,
    LONG y2,
    RECTL *prclBounds,
    MIX mix)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(pso);
    BOOL ok = EngLineTo(pso, pco, pbo, x1, y1, x2, y2, prclBounds, mix);
    if (ok && ppdevTrg) {
        RECTL dirty;
        if (prclBounds) {
            dirty = *prclBounds;
        } else {
            dirty.left   = (x1 < x2) ? x1 : x2;
            dirty.top    = (y1 < y2) ? y1 : y2;
            dirty.right  = ((x1 > x2) ? x1 : x2) + 1;
            dirty.bottom = ((y1 > y2) ? y1 : y2) + 1;
        }
        igfx_flush_rect(ppdevTrg, pso, pco, &dirty);
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdStretchBlt(
    SURFOBJ *psoDest,
    SURFOBJ *psoSrc,
    SURFOBJ *psoMask,
    CLIPOBJ *pco,
    XLATEOBJ *pxlo,
    COLORADJUSTMENT *pca,
    POINTL *pptlHTOrg,
    RECTL *prclDest,
    RECTL *prclSrc,
    POINTL *pptlMask,
    ULONG iMode)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(psoDest);
    BOOL ok = EngStretchBlt(psoDest, psoSrc, psoMask, pco, pxlo, pca,
                            pptlHTOrg, prclDest, prclSrc, pptlMask, iMode);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, psoDest, pco, prclDest);
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdStretchBltROP(
    SURFOBJ *psoDest,
    SURFOBJ *psoSrc,
    SURFOBJ *psoMask,
    CLIPOBJ *pco,
    XLATEOBJ *pxlo,
    COLORADJUSTMENT *pca,
    POINTL *pptlHTOrg,
    RECTL *prclDest,
    RECTL *prclSrc,
    POINTL *pptlMask,
    ULONG iMode,
    BRUSHOBJ *pbo,
    DWORD rop4)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(psoDest);
    BOOL ok = EngStretchBltROP(psoDest, psoSrc, psoMask, pco, pxlo, pca,
                               pptlHTOrg, prclDest, prclSrc, pptlMask, iMode, pbo, rop4);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, psoDest, pco, prclDest);
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdPlgBlt(
    SURFOBJ *psoTrg,
    SURFOBJ *psoSrc,
    SURFOBJ *psoMsk,
    CLIPOBJ *pco,
    XLATEOBJ *pxlo,
    COLORADJUSTMENT *pca,
    POINTL *pptlBrushOrg,
    POINTFIX *pptfx,
    RECTL *prcl,
    POINTL *pptl,
    ULONG iMode)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(psoTrg);
    BOOL ok = EngPlgBlt(psoTrg, psoSrc, psoMsk, pco, pxlo, pca,
                        pptlBrushOrg, pptfx, prcl, pptl, iMode);
    if (ok && ppdevTrg) {
        if (pptfx) {
            FIX x3 = pptfx[1].x + pptfx[2].x - pptfx[0].x;
            FIX y3 = pptfx[1].y + pptfx[2].y - pptfx[0].y;
            FIX minx = pptfx[0].x, maxx = pptfx[0].x;
            FIX miny = pptfx[0].y, maxy = pptfx[0].y;
            RECTL dirty;
            if (pptfx[1].x < minx) minx = pptfx[1].x;
            if (pptfx[2].x < minx) minx = pptfx[2].x;
            if (x3 < minx) minx = x3;
            if (pptfx[1].x > maxx) maxx = pptfx[1].x;
            if (pptfx[2].x > maxx) maxx = pptfx[2].x;
            if (x3 > maxx) maxx = x3;
            if (pptfx[1].y < miny) miny = pptfx[1].y;
            if (pptfx[2].y < miny) miny = pptfx[2].y;
            if (y3 < miny) miny = y3;
            if (pptfx[1].y > maxy) maxy = pptfx[1].y;
            if (pptfx[2].y > maxy) maxy = pptfx[2].y;
            if (y3 > maxy) maxy = y3;
            dirty.left   = (minx >> 4) - 1;
            dirty.top    = (miny >> 4) - 1;
            dirty.right  = ((maxx + 15) >> 4) + 1;
            dirty.bottom = ((maxy + 15) >> 4) + 1;
            igfx_flush_rect(ppdevTrg, psoTrg, pco, &dirty);
        } else {
            igfx_flush_rect(ppdevTrg, psoTrg, pco, pco ? &pco->rclBounds : NULL);
        }
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdAlphaBlend(
    SURFOBJ *psoDest,
    SURFOBJ *psoSrc,
    CLIPOBJ *pco,
    XLATEOBJ *pxlo,
    RECTL *prclDest,
    RECTL *prclSrc,
    BLENDOBJ *pBlendObj)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(psoDest);
    BOOL ok = EngAlphaBlend(psoDest, psoSrc, pco, pxlo, prclDest, prclSrc, pBlendObj);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, psoDest, pco, prclDest);
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdTransparentBlt(
    SURFOBJ *psoDst,
    SURFOBJ *psoSrc,
    CLIPOBJ *pco,
    XLATEOBJ *pxlo,
    RECTL *prclDst,
    RECTL *prclSrc,
    ULONG iTransColor,
    ULONG ulReserved)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(psoDst);
    BOOL ok = EngTransparentBlt(psoDst, psoSrc, pco, pxlo, prclDst, prclSrc, iTransColor, ulReserved);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, psoDst, pco, prclDst);
    }
    return ok;
}

static BOOL APIENTRY Igfx2kdGradientFill(
    SURFOBJ *psoDest,
    CLIPOBJ *pco,
    XLATEOBJ *pxlo,
    TRIVERTEX *pVertex,
    ULONG nVertex,
    PVOID pMesh,
    ULONG nMesh,
    RECTL *prclExtents,
    POINTL *pptlDitherOrg,
    ULONG ulMode)
{
    IGFX_PDEV *ppdevTrg = igfx_target_pdev(psoDest);
    BOOL ok = EngGradientFill(psoDest, pco, pxlo, pVertex, nVertex, pMesh,
                              nMesh, prclExtents, pptlDitherOrg, ulMode);
    if (ok && ppdevTrg) {
        igfx_flush_rect(ppdevTrg, psoDest, pco, prclExtents);
    }
    return ok;
}

/* ---- Dispatch Table & Driver Entry Point -------------------------------- */

static DRVFN g_DrvFn[] = {
    { INDEX_DrvEnablePDEV,         (PFN)(ULONG_PTR)Igfx2kdEnablePDEV         },
    { INDEX_DrvCompletePDEV,       (PFN)(ULONG_PTR)Igfx2kdCompletePDEV       },
    { INDEX_DrvDisablePDEV,        (PFN)(ULONG_PTR)Igfx2kdDisablePDEV        },
    { INDEX_DrvEnableSurface,      (PFN)(ULONG_PTR)Igfx2kdEnableSurface      },
    { INDEX_DrvDisableSurface,     (PFN)(ULONG_PTR)Igfx2kdDisableSurface     },
    { INDEX_DrvAssertMode,         (PFN)(ULONG_PTR)Igfx2kdAssertMode         },
    { INDEX_DrvResetPDEV,          (PFN)(ULONG_PTR)Igfx2kdResetPDEV          },
    { INDEX_DrvDisableDriver,      (PFN)(ULONG_PTR)Igfx2kdDisableDriver      },
    { INDEX_DrvGetModes,           (PFN)(ULONG_PTR)Igfx2kdGetModes           },
    { INDEX_DrvSetPalette,         (PFN)(ULONG_PTR)Igfx2kdSetPalette         },
    { INDEX_DrvBitBlt,             (PFN)(ULONG_PTR)Igfx2kdBitBlt             },
    { INDEX_DrvCopyBits,           (PFN)(ULONG_PTR)Igfx2kdCopyBits           },
    { INDEX_DrvTextOut,            (PFN)(ULONG_PTR)Igfx2kdTextOut            },
    { INDEX_DrvStrokePath,         (PFN)(ULONG_PTR)Igfx2kdStrokePath         },
    { INDEX_DrvFillPath,           (PFN)(ULONG_PTR)Igfx2kdFillPath           },
    { INDEX_DrvStrokeAndFillPath,  (PFN)(ULONG_PTR)Igfx2kdStrokeAndFillPath  },
    { INDEX_DrvPaint,              (PFN)(ULONG_PTR)Igfx2kdPaint              },
    { INDEX_DrvLineTo,             (PFN)(ULONG_PTR)Igfx2kdLineTo             },
    { INDEX_DrvStretchBlt,         (PFN)(ULONG_PTR)Igfx2kdStretchBlt         },
    { INDEX_DrvStretchBltROP,      (PFN)(ULONG_PTR)Igfx2kdStretchBltROP      },
    { INDEX_DrvPlgBlt,             (PFN)(ULONG_PTR)Igfx2kdPlgBlt             },
    { INDEX_DrvAlphaBlend,         (PFN)(ULONG_PTR)Igfx2kdAlphaBlend         },
    { INDEX_DrvTransparentBlt,     (PFN)(ULONG_PTR)Igfx2kdTransparentBlt     },
    { INDEX_DrvGradientFill,       (PFN)(ULONG_PTR)Igfx2kdGradientFill       },
};

BOOL APIENTRY DrvEnableDriver(ULONG iEngineVersion, ULONG cj, DRVENABLEDATA *pded) {
    (void)iEngineVersion;
    if (!pded) {
        return FALSE;
    }
    if (cj >= (ULONG)FIELD_OFFSET(DRVENABLEDATA, iDriverVersion) + sizeof(ULONG)) {
        pded->iDriverVersion = DDI_DRIVER_VERSION_NT5;
    }
    if (cj >= (ULONG)FIELD_OFFSET(DRVENABLEDATA, c) + sizeof(ULONG)) {
        pded->c = (ULONG)(sizeof(g_DrvFn) / sizeof(g_DrvFn[0]));
    }
    if (cj >= (ULONG)FIELD_OFFSET(DRVENABLEDATA, pdrvfn) + sizeof(DRVFN *)) {
        pded->pdrvfn = g_DrvFn;
    }
    return TRUE;
}
