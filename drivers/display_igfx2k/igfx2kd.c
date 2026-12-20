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
#include "d3dnthal.h"
#include "igfx_d3d_rast.h"

#ifndef DDI_DRIVER_VERSION_NT5
#define DDI_DRIVER_VERSION_NT5 0x00030000UL
#endif
#ifndef DDI_DRIVER_VERSION_NT5_01
#define DDI_DRIVER_VERSION_NT5_01 0x00030100UL
#endif
#ifndef GCAPS2_SYNCFLUSH
#define GCAPS2_SYNCFLUSH 0x00000040UL
#endif
#ifndef GCAPS2_SYNCTIMER
#define GCAPS2_SYNCTIMER 0x00000080UL
#endif
#ifndef HOOK_SYNCHRONIZE
#define HOOK_SYNCHRONIZE 0x00001000UL
#endif
#ifndef DSS_TIMER_EVENT
#define DSS_TIMER_EVENT 0x00000001UL
#endif
#ifndef DSS_FLUSH_EVENT
#define DSS_FLUSH_EVENT 0x00000002UL
#endif
#ifndef XO_TRIVIAL
#define XO_TRIVIAL 0x00000001UL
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

#define IGFX2KD_TAG              0x32474649UL /* 'IFG2' */
#define IOCTL_IGFX_RECORD_SHADOW     0x00232004UL /* CTL_CODE(FILE_DEVICE_VIDEO, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS) */
#define IOCTL_IGFX_RECORD_SYNC       0x00232008UL /* CTL_CODE(FILE_DEVICE_VIDEO, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS) */
#define IOCTL_IGFX_QUERY_NATIVE_MODE 0x0023200CUL /* CTL_CODE(FILE_DEVICE_VIDEO, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS) */

typedef struct _IGFX_NATIVE_MODE_INFO {
    ULONG Width;
    ULONG Height;
    ULONG Pitch;
    ULONG Bpp;
    ULONG FrameBytes;
    ULONG IsVirtual;
    ULONG HasVirtual16;
} IGFX_NATIVE_MODE_INFO;
#define IGFX_MAX_DIRTY           16u
#define IGFX_D3D_MAX_SURFS       512u
#define IGFX_D3D_MAX_CTXS        32u

typedef struct _IGFX_D3D_SURF_ENTRY {
    BOOLEAN              inUse;
    PDD_DIRECTDRAW_LOCAL lpDDLcl;
    DWORD                dwHandle;
    FLATPTR              fpVidMem;
    LONG                 lPitch;
    ULONG                wWidth;
    ULONG                wHeight;
    ULONG                bpp;
    ULONG                pf;
    ULONG                zBitMask;
    ULONG                ddsCaps;
    BOOLEAN              bIsSysMem;
    PBYTE                pvTexCache;
    ULONG                cjTexCache;
    BOOLEAN              bTexCacheDirty;
} IGFX_D3D_SURF_ENTRY;

typedef struct _IGFX_D3D_CTX {
    BOOLEAN              inUse;
    PDD_DIRECTDRAW_LOCAL lpDDLcl;
    DWORD                hRenderTarget;
    DWORD                hZBuffer;
    IGFX_D3D_STATE       state;

    PBYTE                pvColorWork;
    ULONG                cjColorWork;
    BOOLEAN              bColorWorkValid;
    FLATPTR              rtFpVidMem;
    ULONG                rtW;
    ULONG                rtH;
    ULONG                rtPitch;
    ULONG                rtBpp;
    ULONG                rtPf;
    BOOLEAN              rtIsSysMem;

    PBYTE                pvZWork;
    ULONG                cjZWork;
    BOOLEAN              bZWorkValid;
    FLATPTR              zFpVidMem;
    ULONG                zW;
    ULONG                zH;
    ULONG                zPitch;
    ULONG                zBpp;
    ULONG                zPf;
    ULONG                zBitMask;
    BOOLEAN              zIsSysMem;
} IGFX_D3D_CTX;

static ULONG g_EngineVersion = 0UL;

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
    ULONG    cjVideoRam;
    ULONG    cjFrameBuffer;
    ULONG    ulFrameOffset;
    BOOLEAN  bHasSse41;
    PBYTE    pjShadow;
    ULONG    cjShadow;
    BOOLEAN  bShadowActive;
    BOOLEAN  bPrimaryDirtyFromLock;

    BOOLEAN  bVirtualMode;
    BOOLEAN  bHasVirtual16;
    ULONG    natWidth;
    ULONG    natHeight;
    ULONG    natPitch;
    ULONG    natFrameBytes;
    ULONG    virtOffX;
    ULONG    virtOffY;
    ULONG    virtScale;
    ULONG    virtPrimaryOff;
    ULONG   *pulVirtRow;
    BYTE    *pbVirtSrcRow;

    RECTL    arclDirty[IGFX_MAX_DIRTY];
    ULONG    cDirty;
    ULONG    flSyncSeen;
    BOOLEAN  bBatchReady;

    PFN_D3DPARSEUNKNOWNCOMMAND pfnParseUnknownCommand;
    IGFX_D3D_SURF_ENTRY       *d3dSurfs;
    IGFX_D3D_CTX              *d3dCtxs;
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

static __inline VOID igfx_sfence(VOID) {
#ifdef _WIN64
    __asm__ __volatile__("sfence" ::: "memory");
#endif
}

#ifdef _WIN64
static BOOLEAN igfx_detect_sse41(VOID) {
    ULONG eax, ebx, ecx, edx;
    __asm__ __volatile__(
        "cpuid"
        : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
        : "a"(1UL), "c"(0UL));
    return (ecx & (1UL << 19)) ? TRUE : FALSE;
}
#endif

static __inline VOID igfx_copy_wc_row(VOID *dst, const VOID *src, ULONG dwords) {
#ifdef _WIN64
    BYTE *d = (BYTE *)dst;
    const BYTE *s = (const BYTE *)src;
    if (dwords == 0UL) {
        return;
    }
    if ((((ULONG_PTR)d) & 3u) != 0u) {
        SIZE_T count = (SIZE_T)dwords;
        __asm__ __volatile__(
            "cld\n\t"
            "rep movsl"
            : "+D"(d), "+S"(s), "+c"(count)
            :
            : "memory", "cc");
        return;
    }
    /* Align destination to 16 bytes for movntdq */
    while (dwords > 0UL && (((ULONG_PTR)d) & 15u) != 0u) {
        *(ULONG *)d = *(const ULONG *)s;
        d += 4;
        s += 4;
        dwords--;
    }
    {
        SIZE_T blocks64 = (SIZE_T)(dwords >> 4);
        if (blocks64 != 0u) {
            __asm__ __volatile__(
                "1:\n\t"
                "movdqu (%1), %%xmm0\n\t"
                "movdqu 16(%1), %%xmm1\n\t"
                "movdqu 32(%1), %%xmm2\n\t"
                "movdqu 48(%1), %%xmm3\n\t"
                "movntdq %%xmm0, (%0)\n\t"
                "movntdq %%xmm1, 16(%0)\n\t"
                "movntdq %%xmm2, 32(%0)\n\t"
                "movntdq %%xmm3, 48(%0)\n\t"
                "add $64, %0\n\t"
                "add $64, %1\n\t"
                "dec %2\n\t"
                "jnz 1b"
                : "+r"(d), "+r"(s), "+r"(blocks64)
                :
                : "xmm0", "xmm1", "xmm2", "xmm3", "memory", "cc");
            dwords &= 15UL;
        }
    }
    {
        SIZE_T blocks16 = (SIZE_T)(dwords >> 2);
        if (blocks16 != 0u) {
            __asm__ __volatile__(
                "1:\n\t"
                "movdqu (%1), %%xmm0\n\t"
                "movntdq %%xmm0, (%0)\n\t"
                "add $16, %0\n\t"
                "add $16, %1\n\t"
                "dec %2\n\t"
                "jnz 1b"
                : "+r"(d), "+r"(s), "+r"(blocks16)
                :
                : "xmm0", "memory", "cc");
            dwords &= 3UL;
        }
    }
    while (dwords > 0UL) {
        *(ULONG *)d = *(const ULONG *)s;
        d += 4;
        s += 4;
        dwords--;
    }
#else
    SIZE_T count = (SIZE_T)dwords;
    if (count == 0u) {
        return;
    }
    __asm__ __volatile__(
        "cld\n\t"
        "rep movsl"
        : "+D"(dst), "+S"(src), "+c"(count)
        :
        : "memory", "cc");
#endif
}

static __inline VOID igfx_ram_copy_dwords(VOID *dst, const VOID *src, ULONG dwords) {
#ifdef _WIN64
    BYTE *d = (BYTE *)dst;
    const BYTE *s = (const BYTE *)src;
    if (dwords == 0UL) {
        return;
    }
    {
        SIZE_T blocks64 = (SIZE_T)(dwords >> 4);
        if (blocks64 != 0u) {
            __asm__ __volatile__(
                "1:\n\t"
                "movdqu (%1), %%xmm0\n\t"
                "movdqu 16(%1), %%xmm1\n\t"
                "movdqu 32(%1), %%xmm2\n\t"
                "movdqu 48(%1), %%xmm3\n\t"
                "movdqu %%xmm0, (%0)\n\t"
                "movdqu %%xmm1, 16(%0)\n\t"
                "movdqu %%xmm2, 32(%0)\n\t"
                "movdqu %%xmm3, 48(%0)\n\t"
                "add $64, %0\n\t"
                "add $64, %1\n\t"
                "dec %2\n\t"
                "jnz 1b"
                : "+r"(d), "+r"(s), "+r"(blocks64)
                :
                : "xmm0", "xmm1", "xmm2", "xmm3", "memory", "cc");
            dwords &= 15UL;
        }
    }
    {
        SIZE_T blocks16 = (SIZE_T)(dwords >> 2);
        if (blocks16 != 0u) {
            __asm__ __volatile__(
                "1:\n\t"
                "movdqu (%1), %%xmm0\n\t"
                "movdqu %%xmm0, (%0)\n\t"
                "add $16, %0\n\t"
                "add $16, %1\n\t"
                "dec %2\n\t"
                "jnz 1b"
                : "+r"(d), "+r"(s), "+r"(blocks16)
                :
                : "xmm0", "memory", "cc");
            dwords &= 3UL;
        }
    }
    while (dwords > 0UL) {
        *(ULONG *)d = *(const ULONG *)s;
        d += 4;
        s += 4;
        dwords--;
    }
#else
    SIZE_T count = (SIZE_T)dwords;
    if (count == 0u) {
        return;
    }
    __asm__ __volatile__(
        "cld\n\t"
        "rep movsl"
        : "+D"(dst), "+S"(src), "+c"(count)
        :
        : "memory", "cc");
#endif
}

static __inline VOID igfx_ram_fill_dwords(VOID *dst, ULONG color, ULONG dwords) {
#ifdef _WIN64
    BYTE *d = (BYTE *)dst;
    if (dwords == 0UL) {
        return;
    }
    if (dwords >= 4UL) {
        SIZE_T blocks64 = (SIZE_T)(dwords >> 4);
        SIZE_T blocks16;
        __asm__ __volatile__(
            "movd %0, %%xmm0\n\t"
            "pshufd $0, %%xmm0, %%xmm0"
            :
            : "r"(color)
            : "xmm0");
        if (blocks64 != 0u) {
            __asm__ __volatile__(
                "1:\n\t"
                "movdqu %%xmm0, (%0)\n\t"
                "movdqu %%xmm0, 16(%0)\n\t"
                "movdqu %%xmm0, 32(%0)\n\t"
                "movdqu %%xmm0, 48(%0)\n\t"
                "add $64, %0\n\t"
                "dec %1\n\t"
                "jnz 1b"
                : "+r"(d), "+r"(blocks64)
                :
                : "xmm0", "memory", "cc");
            dwords &= 15UL;
        }
        blocks16 = (SIZE_T)(dwords >> 2);
        if (blocks16 != 0u) {
            __asm__ __volatile__(
                "1:\n\t"
                "movdqu %%xmm0, (%0)\n\t"
                "add $16, %0\n\t"
                "dec %1\n\t"
                "jnz 1b"
                : "+r"(d), "+r"(blocks16)
                :
                : "xmm0", "memory", "cc");
            dwords &= 3UL;
        }
    }
    while (dwords > 0UL) {
        *(ULONG *)d = color;
        d += 4;
        dwords--;
    }
#else
    SIZE_T count = (SIZE_T)dwords;
    if (count == 0u) {
        return;
    }
    __asm__ __volatile__(
        "cld\n\t"
        "rep stosl"
        : "+D"(dst), "+c"(count)
        : "a"(color)
        : "memory", "cc");
#endif
}

static __inline VOID igfx_fill_wc_dwords(VOID *dst, ULONG color, ULONG dwords) {
#ifdef _WIN64
    BYTE *d = (BYTE *)dst;
    if (dwords == 0UL) {
        return;
    }
    if ((((ULONG_PTR)d) & 3u) != 0u) {
        SIZE_T count = (SIZE_T)dwords;
        __asm__ __volatile__(
            "cld\n\t"
            "rep stosl"
            : "+D"(d), "+c"(count)
            : "a"(color)
            : "memory", "cc");
        return;
    }
    while (dwords > 0UL && (((ULONG_PTR)d) & 15u) != 0u) {
        *(ULONG *)d = color;
        d += 4;
        dwords--;
    }
    if (dwords >= 4UL) {
        SIZE_T blocks64 = (SIZE_T)(dwords >> 4);
        SIZE_T blocks16;
        __asm__ __volatile__(
            "movd %0, %%xmm0\n\t"
            "pshufd $0, %%xmm0, %%xmm0"
            :
            : "r"(color)
            : "xmm0");
        if (blocks64 != 0u) {
            __asm__ __volatile__(
                "1:\n\t"
                "movntdq %%xmm0, (%0)\n\t"
                "movntdq %%xmm0, 16(%0)\n\t"
                "movntdq %%xmm0, 32(%0)\n\t"
                "movntdq %%xmm0, 48(%0)\n\t"
                "add $64, %0\n\t"
                "dec %1\n\t"
                "jnz 1b"
                : "+r"(d), "+r"(blocks64)
                :
                : "xmm0", "memory", "cc");
            dwords &= 15UL;
        }
        blocks16 = (SIZE_T)(dwords >> 2);
        if (blocks16 != 0u) {
            __asm__ __volatile__(
                "1:\n\t"
                "movntdq %%xmm0, (%0)\n\t"
                "add $16, %0\n\t"
                "dec %1\n\t"
                "jnz 1b"
                : "+r"(d), "+r"(blocks16)
                :
                : "xmm0", "memory", "cc");
            dwords &= 3UL;
        }
    }
    while (dwords > 0UL) {
        *(ULONG *)d = color;
        d += 4;
        dwords--;
    }
#else
    SIZE_T count = (SIZE_T)dwords;
    if (count == 0u) {
        return;
    }
    __asm__ __volatile__(
        "cld\n\t"
        "rep stosl"
        : "+D"(dst), "+c"(count)
        : "a"(color)
        : "memory", "cc");
#endif
}

static __inline VOID igfx_fill_bytes_row(
    VOID *dst,
    ULONG color,
    ULONG bpp,
    ULONG pixels,
    BOOLEAN isWc)
{
    BYTE *d = (BYTE *)dst;
    if (pixels == 0UL) {
        return;
    }
    if (bpp == 32u) {
        if (isWc) {
            igfx_fill_wc_dwords(d, color, pixels);
        } else {
            igfx_ram_fill_dwords(d, color, pixels);
        }
        return;
    }
    if (bpp == 16u) {
        USHORT c16 = (USHORT)(color & 0xFFFFUL);
        ULONG c32 = (ULONG)c16 | ((ULONG)c16 << 16);
        ULONG dwords;
        if (pixels > 0UL && (((ULONG_PTR)d) & 2u) != 0u) {
            *(USHORT *)d = c16;
            d += 2;
            pixels--;
        }
        dwords = pixels >> 1;
        if (dwords > 0UL) {
            if (isWc) {
                igfx_fill_wc_dwords(d, c32, dwords);
            } else {
                igfx_ram_fill_dwords(d, c32, dwords);
            }
            d += dwords * 4UL;
            pixels &= 1UL;
        }
        if (pixels > 0UL) {
            *(USHORT *)d = c16;
        }
        return;
    }
    if (bpp == 8u) {
        BYTE c8 = (BYTE)(color & 0xFFUL);
        ULONG c32 = (ULONG)c8 * 0x01010101UL;
        ULONG dwords;
        while (pixels > 0UL && (((ULONG_PTR)d) & 3u) != 0u) {
            *d++ = c8;
            pixels--;
        }
        dwords = pixels >> 2;
        if (dwords > 0UL) {
            if (isWc) {
                igfx_fill_wc_dwords(d, c32, dwords);
            } else {
                igfx_ram_fill_dwords(d, c32, dwords);
            }
            d += dwords * 4UL;
            pixels &= 3UL;
        }
        while (pixels > 0UL) {
            *d++ = c8;
            pixels--;
        }
        return;
    }
    if (bpp == 24u) {
        BYTE b0 = (BYTE)(color & 0xFFUL);
        BYTE b1 = (BYTE)((color >> 8) & 0xFFUL);
        BYTE b2 = (BYTE)((color >> 16) & 0xFFUL);
        ULONG i;
        for (i = 0; i < pixels; i++) {
            d[0] = b0;
            d[1] = b1;
            d[2] = b2;
            d += 3;
        }
    }
}

static __inline VOID igfx_copy_wc_row_ex(
    VOID *dst,
    const VOID *src,
    ULONG bytes,
    BOOLEAN useSse41,
    BOOLEAN dstIsWc)
{
    BYTE *d = (BYTE *)dst;
    const BYTE *s = (const BYTE *)src;
    if (bytes == 0UL) {
        return;
    }
#ifdef _WIN64
    if (useSse41 && bytes >= 64UL) {
        while (bytes > 0UL && (((ULONG_PTR)s) & 15u) != 0u) {
            *d++ = *s++;
            bytes--;
        }
        if (dstIsWc && (((ULONG_PTR)d) & 15u) == 0u) {
            SIZE_T blocks64 = (SIZE_T)(bytes >> 6);
            if (blocks64 != 0u) {
                __asm__ __volatile__(
                    "1:\n\t"
                    "movntdqa (%1), %%xmm0\n\t"
                    "movntdqa 16(%1), %%xmm1\n\t"
                    "movntdqa 32(%1), %%xmm2\n\t"
                    "movntdqa 48(%1), %%xmm3\n\t"
                    "movntdq %%xmm0, (%0)\n\t"
                    "movntdq %%xmm1, 16(%0)\n\t"
                    "movntdq %%xmm2, 32(%0)\n\t"
                    "movntdq %%xmm3, 48(%0)\n\t"
                    "add $64, %0\n\t"
                    "add $64, %1\n\t"
                    "dec %2\n\t"
                    "jnz 1b"
                    : "+r"(d), "+r"(s), "+r"(blocks64)
                    :
                    : "xmm0", "xmm1", "xmm2", "xmm3", "memory", "cc");
                bytes &= 63UL;
            }
            {
                SIZE_T blocks16 = (SIZE_T)(bytes >> 4);
                if (blocks16 != 0u) {
                    __asm__ __volatile__(
                        "1:\n\t"
                        "movntdqa (%1), %%xmm0\n\t"
                        "movntdq %%xmm0, (%0)\n\t"
                        "add $16, %0\n\t"
                        "add $16, %1\n\t"
                        "dec %2\n\t"
                        "jnz 1b"
                        : "+r"(d), "+r"(s), "+r"(blocks16)
                        :
                        : "xmm0", "memory", "cc");
                    bytes &= 15UL;
                }
            }
        } else {
            SIZE_T blocks64 = (SIZE_T)(bytes >> 6);
            if (blocks64 != 0u) {
                __asm__ __volatile__(
                    "1:\n\t"
                    "movntdqa (%1), %%xmm0\n\t"
                    "movntdqa 16(%1), %%xmm1\n\t"
                    "movntdqa 32(%1), %%xmm2\n\t"
                    "movntdqa 48(%1), %%xmm3\n\t"
                    "movdqu %%xmm0, (%0)\n\t"
                    "movdqu %%xmm1, 16(%0)\n\t"
                    "movdqu %%xmm2, 32(%0)\n\t"
                    "movdqu %%xmm3, 48(%0)\n\t"
                    "add $64, %0\n\t"
                    "add $64, %1\n\t"
                    "dec %2\n\t"
                    "jnz 1b"
                    : "+r"(d), "+r"(s), "+r"(blocks64)
                    :
                    : "xmm0", "xmm1", "xmm2", "xmm3", "memory", "cc");
                bytes &= 63UL;
            }
            {
                SIZE_T blocks16 = (SIZE_T)(bytes >> 4);
                if (blocks16 != 0u) {
                    __asm__ __volatile__(
                        "1:\n\t"
                        "movntdqa (%1), %%xmm0\n\t"
                        "movdqu %%xmm0, (%0)\n\t"
                        "add $16, %0\n\t"
                        "add $16, %1\n\t"
                        "dec %2\n\t"
                        "jnz 1b"
                        : "+r"(d), "+r"(s), "+r"(blocks16)
                        :
                        : "xmm0", "memory", "cc");
                    bytes &= 15UL;
                }
            }
        }
    }
    while (bytes >= 4UL) {
        *(ULONG *)d = *(const ULONG *)s;
        d += 4;
        s += 4;
        bytes -= 4UL;
    }
    while (bytes > 0UL) {
        *d++ = *s++;
        bytes--;
    }
#else
    (void)useSse41;
    (void)dstIsWc;
    {
        SIZE_T dwords = (SIZE_T)(bytes >> 2);
        SIZE_T tail = (SIZE_T)(bytes & 3UL);
        if (dwords != 0u) {
            __asm__ __volatile__(
                "cld\n\t"
                "rep movsl"
                : "+D"(d), "+S"(s), "+c"(dwords)
                :
                : "memory", "cc");
        }
        if (tail != 0u) {
            __asm__ __volatile__(
                "cld\n\t"
                "rep movsb"
                : "+D"(d), "+S"(s), "+c"(tail)
                :
                : "memory", "cc");
        }
    }
#endif
}

static __inline VOID igfx_copy_bytes_row_rev(VOID *dst, const VOID *src, ULONG bytes) {
    BYTE *d = (BYTE *)dst + bytes;
    const BYTE *s = (const BYTE *)src + bytes;
    while (bytes > 0UL) {
        *--d = *--s;
        bytes--;
    }
}

static __inline VOID igfx_copy_ram_bytes_row(VOID *dst, const VOID *src, ULONG bytes) {
    BYTE *d = (BYTE *)dst;
    const BYTE *s = (const BYTE *)src;
    if (bytes >= 4UL && ((((ULONG_PTR)d) | ((ULONG_PTR)s)) & 3u) == 0u) {
        ULONG dwords = bytes >> 2;
        igfx_ram_copy_dwords(d, s, dwords);
        d += dwords * 4UL;
        s += dwords * 4UL;
        bytes &= 3UL;
    }
    while (bytes > 0UL) {
        *d++ = *s++;
        bytes--;
    }
}

static __inline VOID igfx_copy_wc_bytes_row(VOID *dst, const VOID *src, ULONG bytes) {
    BYTE *d = (BYTE *)dst;
    const BYTE *s = (const BYTE *)src;
    if (bytes >= 4UL && (((ULONG_PTR)d) & 3u) == 0u) {
        ULONG dwords = bytes >> 2;
        igfx_copy_wc_row(d, s, dwords);
        d += dwords * 4UL;
        s += dwords * 4UL;
        bytes &= 3UL;
    }
    while (bytes > 0UL) {
        *d++ = *s++;
        bytes--;
    }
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
 * Avoids emitting any x87/SSE floating-point instructions in kernel mode. */
static LONG igfx_float_width_ceil(FLOATL fl) {
    union {
        FLOATL f;
        ULONG  u;
    } conv;
    ULONG bits;
    ULONG exp_raw;
    ULONG mant;
    LONG exp_unbiased;
    ULONG val;

    conv.f = fl;
    bits = conv.u;
    exp_raw = (bits >> 23) & 0xFFUL;
    mant = bits & 0x007FFFFFUL;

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

static VOID igfx_present_virt_rect(
    IGFX_PDEV *ppdev,
    const BYTE *srcBase,
    ULONG srcPitch,
    ULONG srcBpp,
    BOOLEAN srcIsWc,
    const RECTL *prcl)
{
    RECTL r;
    ULONG Bpp, scale, w, outCount, x, dstStride;
    LONG y;

    if (!ppdev || !ppdev->bVirtualMode || !ppdev->pjScreen ||
        !ppdev->pulVirtRow || !ppdev->pbVirtSrcRow || !srcBase || !prcl) {
        return;
    }
    if (srcBpp != 16u && srcBpp != 32u) {
        return;
    }
    if (!igfx_normalize_clip_rect((LONG)ppdev->cxScreen, (LONG)ppdev->cyScreen, prcl, &r)) {
        return;
    }
    Bpp = srcBpp >> 3;
    scale = (ppdev->virtScale == 2UL) ? 2UL : 1UL;
    w = (ULONG)(r.right - r.left);
    outCount = w * scale;
    dstStride = ppdev->natPitch;
    if (outCount == 0UL || ppdev->virtOffX + outCount > ppdev->natWidth) {
        return;
    }
    if ((ULONG)r.bottom * scale + ppdev->virtOffY > ppdev->natHeight) {
        return;
    }

    for (y = r.top; y < r.bottom; y++) {
        const BYTE *srcRow = srcBase + (SIZE_T)(ULONG)y * (SIZE_T)srcPitch +
                             (SIZE_T)(ULONG)r.left * (SIZE_T)Bpp;
        ULONG *out = ppdev->pulVirtRow;
        ULONG dstY = ppdev->virtOffY + (ULONG)y * scale;
        BYTE *wcDst = ppdev->pjScreen + (SIZE_T)dstY * (SIZE_T)dstStride +
                      (SIZE_T)(ppdev->virtOffX + (ULONG)r.left * scale) * 4u;

        if (srcIsWc) {
            ULONG rowBytes = w * Bpp;
            igfx_copy_wc_row_ex(ppdev->pbVirtSrcRow, srcRow, rowBytes, ppdev->bHasSse41, FALSE);
            srcRow = ppdev->pbVirtSrcRow;
        }

        if (srcBpp == 16u) {
            const USHORT *s16 = (const USHORT *)srcRow;
            if (scale == 2UL) {
                for (x = 0; x < w; x++) {
                    ULONG p = (ULONG)s16[x];
                    ULONG r8 = (p >> 11) & 0x1FUL;
                    ULONG g8 = (p >> 5)  & 0x3FUL;
                    ULONG b8 = p & 0x1FUL;
                    ULONG px;
                    r8 = (r8 << 3) | (r8 >> 2);
                    g8 = (g8 << 2) | (g8 >> 4);
                    b8 = (b8 << 3) | (b8 >> 2);
                    px = (r8 << 16) | (g8 << 8) | b8;
                    out[x * 2UL] = px;
                    out[x * 2UL + 1UL] = px;
                }
            } else {
                for (x = 0; x < w; x++) {
                    ULONG p = (ULONG)s16[x];
                    ULONG r8 = (p >> 11) & 0x1FUL;
                    ULONG g8 = (p >> 5)  & 0x3FUL;
                    ULONG b8 = p & 0x1FUL;
                    r8 = (r8 << 3) | (r8 >> 2);
                    g8 = (g8 << 2) | (g8 >> 4);
                    b8 = (b8 << 3) | (b8 >> 2);
                    out[x] = (r8 << 16) | (g8 << 8) | b8;
                }
            }
        } else {
            const ULONG *s32 = (const ULONG *)srcRow;
            if (scale == 2UL) {
                for (x = 0; x < w; x++) {
                    ULONG px = s32[x];
                    out[x * 2UL] = px;
                    out[x * 2UL + 1UL] = px;
                }
            } else {
                for (x = 0; x < w; x++) {
                    out[x] = s32[x];
                }
            }
        }

        igfx_copy_wc_row(wcDst, out, outCount);
        if (scale == 2UL) {
            igfx_copy_wc_row(wcDst + dstStride, out, outCount);
        }
    }
}

static VOID igfx_flush_single_rect_nofence(IGFX_PDEV *ppdev, SURFOBJ *pso, const RECTL *prcl) {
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

    src = (const BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)r.top * (SIZE_T)srcStride + xByteOff;
    dst = ppdev->pjScreen + ppdev->virtPrimaryOff + (SIZE_T)(ULONG)r.top * (SIZE_T)dstStride + xByteOff;

    if (xByteOff == 0UL && xByteEnd == dstStride && srcStride == dstStride) {
        igfx_copy_wc_row(dst, src, dwords * (ULONG)rows);
    } else {
        for (y = 0; y < rows; y++) {
            igfx_copy_wc_row(dst, src, dwords);
            src += srcStride;
            dst += dstStride;
        }
    }

    if (ppdev->bVirtualMode) {
        igfx_present_virt_rect(ppdev, (const BYTE *)pso->pvScan0, srcStride,
                               ppdev->ulBitCount, FALSE, &r);
    }
}

static VOID igfx_queue_dirty_rect(IGFX_PDEV *ppdev, const RECTL *r) {
    ULONG i;
    if (!ppdev || !r || r->left >= r->right || r->top >= r->bottom) {
        return;
    }
    for (i = 0; i < ppdev->cDirty; i++) {
        RECTL *d = &ppdev->arclDirty[i];
        if (r->left <= d->right + 16 && r->right + 16 >= d->left &&
            r->top <= d->bottom + 16 && r->bottom + 16 >= d->top) {
            if (r->left < d->left) d->left = r->left;
            if (r->top < d->top) d->top = r->top;
            if (r->right > d->right) d->right = r->right;
            if (r->bottom > d->bottom) d->bottom = r->bottom;
            return;
        }
    }
    if (ppdev->cDirty < IGFX_MAX_DIRTY) {
        ppdev->arclDirty[ppdev->cDirty++] = *r;
        return;
    }
    {
        RECTL u = *r;
        for (i = 0; i < ppdev->cDirty; i++) {
            const RECTL *d = &ppdev->arclDirty[i];
            if (d->left < u.left) u.left = d->left;
            if (d->top < u.top) u.top = d->top;
            if (d->right > u.right) u.right = d->right;
            if (d->bottom > u.bottom) u.bottom = d->bottom;
        }
        ppdev->arclDirty[0] = u;
        ppdev->cDirty = 1u;
    }
}

static VOID igfx_flush_pending(IGFX_PDEV *ppdev, SURFOBJ *pso) {
    ULONG i;
    if (!ppdev || !ppdev->bShadowActive || ppdev->cDirty == 0u ||
        !pso || !pso->pvScan0 || pso->lDelta <= 0) {
        return;
    }
    for (i = 0; i < ppdev->cDirty; i++) {
        igfx_flush_single_rect_nofence(ppdev, pso, &ppdev->arclDirty[i]);
    }
    igfx_sfence();
    ppdev->cDirty = 0u;
}

static VOID igfx_flush_rect(IGFX_PDEV *ppdev, SURFOBJ *pso, CLIPOBJ *pco, const RECTL *prcl) {
    RECTL base, inter;
    BOOLEAN flushed = FALSE;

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
        if (ppdev->bBatchReady) {
            igfx_queue_dirty_rect(ppdev, &base);
        } else {
            igfx_flush_single_rect_nofence(ppdev, pso, &base);
            igfx_sfence();
        }
        return;
    }

    if (!igfx_intersect_rect(&base, &pco->rclBounds, &inter)) {
        return;
    }

    if (pco->iDComplexity == DC_RECT) {
        if (ppdev->bBatchReady) {
            igfx_queue_dirty_rect(ppdev, &inter);
        } else {
            igfx_flush_single_rect_nofence(ppdev, pso, &inter);
            igfx_sfence();
        }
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
                    if (ppdev->bBatchReady) {
                        igfx_queue_dirty_rect(ppdev, &sub);
                    } else {
                        igfx_flush_single_rect_nofence(ppdev, pso, &sub);
                        flushed = TRUE;
                    }
                }
            }
        } while (more);
    }
    if (flushed) {
        igfx_sfence();
    }
}

static VOID igfx_flush_full(IGFX_PDEV *ppdev, SURFOBJ *pso) {
    RECTL full;
    if (!ppdev || !ppdev->bShadowActive || !pso) return;
    ppdev->cDirty = 0u;
    full.left = 0;
    full.top = 0;
    full.right = (LONG)ppdev->cxScreen;
    full.bottom = (LONG)ppdev->cyScreen;
    igfx_flush_single_rect_nofence(ppdev, pso, &full);
    igfx_sfence();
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
    if (g_EngineVersion >= DDI_DRIVER_VERSION_NT5_01) {
        dev.flGraphicsCaps2 = GCAPS2_SYNCFLUSH | GCAPS2_SYNCTIMER;
    }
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

static IGFX_PDEV *g_IgfxActivePdev = NULL;
static VOID igfx_d3d_free_all(IGFX_PDEV *ppdev);

static VOID APIENTRY Igfx2kdDisablePDEV(DHPDEV dhpdev) {
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    if (!ppdev) {
        return;
    }
    igfx_d3d_free_all(ppdev);
    if (g_IgfxActivePdev == ppdev) {
        g_IgfxActivePdev = NULL;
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
    ppdev->cjVideoRam = vmi.VideoRamLength;
    ppdev->cjFrameBuffer = vmi.FrameBufferLength;
    ppdev->ulFrameOffset = (ULONG)((ULONG_PTR)ppdev->pjScreen - (ULONG_PTR)ppdev->pjVideoRamBase);
#ifdef _WIN64
    ppdev->bHasSse41 = igfx_detect_sse41();
#else
    ppdev->bHasSse41 = FALSE;
#endif
    ppdev->bPrimaryDirtyFromLock = FALSE;
    ppdev->bVirtualMode = FALSE;
    ppdev->bHasVirtual16 = FALSE;
    ppdev->natWidth = 0UL;
    ppdev->natHeight = 0UL;
    ppdev->natPitch = 0UL;
    ppdev->natFrameBytes = 0UL;
    ppdev->virtOffX = 0UL;
    ppdev->virtOffY = 0UL;
    ppdev->virtScale = 1UL;
    ppdev->virtPrimaryOff = 0UL;
    ppdev->pulVirtRow = NULL;
    ppdev->pbVirtSrcRow = NULL;
    if (!ppdev->pjScreen || vmi.FrameBufferLength < ppdev->cjShadow) {
        goto fail_unmap;
    }

    {
        IGFX_NATIVE_MODE_INFO natInfo;
        DWORD natRet = 0;
        igfx_zero(&natInfo, sizeof(natInfo));
        if (EngDeviceIoControl(ppdev->hDriver,
                               IOCTL_IGFX_QUERY_NATIVE_MODE,
                               NULL, 0,
                               &natInfo, sizeof(natInfo),
                               &natRet) == 0) {
            ppdev->bHasVirtual16 = (natInfo.HasVirtual16 != 0UL) ? TRUE : FALSE;
            if (natInfo.IsVirtual != 0UL && natInfo.Bpp == 32u &&
                natInfo.Width >= ppdev->cxScreen && natInfo.Height >= ppdev->cyScreen &&
                natInfo.FrameBytes >= natInfo.Pitch * natInfo.Height &&
                natInfo.Width > 0UL && ppdev->lDeltaScreen > 0) {
                ULONG vOff = (natInfo.FrameBytes + 0xFFFUL) & ~0xFFFUL;
                if (vOff >= natInfo.FrameBytes &&
                    vOff + ppdev->cjShadow <= ppdev->cjFrameBuffer &&
                    vOff + ppdev->cjShadow >= vOff) {
                    ppdev->bVirtualMode = TRUE;
                    ppdev->natWidth = natInfo.Width;
                    ppdev->natHeight = natInfo.Height;
                    ppdev->natPitch = natInfo.Pitch;
                    ppdev->natFrameBytes = natInfo.FrameBytes;
                    ppdev->virtPrimaryOff = vOff;
                    ppdev->virtScale = (natInfo.Width >= ppdev->cxScreen * 2UL &&
                                        natInfo.Height >= ppdev->cyScreen * 2UL) ? 2UL : 1UL;
                    ppdev->virtOffX = (natInfo.Width - ppdev->cxScreen * ppdev->virtScale) >> 1;
                    ppdev->virtOffY = (natInfo.Height - ppdev->cyScreen * ppdev->virtScale) >> 1;
                    ppdev->pulVirtRow = (ULONG *)EngAllocMem(FL_ZERO_MEMORY,
                                                             natInfo.Width * sizeof(ULONG),
                                                             IGFX2KD_TAG);
                    ppdev->pbVirtSrcRow = (BYTE *)EngAllocMem(FL_ZERO_MEMORY,
                                                              (ULONG)ppdev->lDeltaScreen,
                                                              IGFX2KD_TAG);
                    if (!ppdev->pulVirtRow || !ppdev->pbVirtSrcRow) {
                        goto fail_unmap;
                    }
                    igfx_fill_wc_dwords(ppdev->pjScreen, 0UL, natInfo.FrameBytes >> 2);
                    igfx_fill_wc_dwords(ppdev->pjScreen + ppdev->virtPrimaryOff, 0UL, ppdev->cjShadow >> 2);
                    igfx_sfence();
                } else {
                    goto fail_unmap;
                }
            }
        }
    }

    sizl.cx = (LONG)ppdev->cxScreen;
    sizl.cy = (LONG)ppdev->cyScreen;

    /* Strategy 1: GDI-managed WB RAM shadow bitmap (pvBits == NULL uses
     * win32k.sys large-bitmap allocator, preserving Session Paged Pool). */
    {
        ULONG shadowDiag = 0UL;
        FLONG flHooks = IGFX2KD_HOOKS |
                        ((g_EngineVersion >= DDI_DRIVER_VERSION_NT5_01) ? HOOK_SYNCHRONIZE : 0UL);

        ppdev->cDirty = 0u;
        ppdev->flSyncSeen = 0UL;
        ppdev->bBatchReady = FALSE;

        ppdev->hsurfEng = (HSURF)EngCreateBitmap(sizl,
                                                 ppdev->lDeltaScreen,
                                                 ppdev->iBitmapFormat,
                                                 BMF_TOPDOWN,
                                                 NULL);
        if (ppdev->hsurfEng) {
            if (EngAssociateSurface(ppdev->hsurfEng, ppdev->hdevEng, flHooks)) {
                SURFOBJ *pso = EngLockSurface(ppdev->hsurfEng);
                if (pso && pso->pvScan0 && pso->lDelta > 0) {
                    shadowDiag = 1UL;
                    ppdev->bShadowActive = TRUE;
                    igfx_flush_full(ppdev, pso);
                    EngUnlockSurface(pso);
                    EngDeviceIoControl(ppdev->hDriver,
                                       IOCTL_IGFX_RECORD_SHADOW,
                                       &shadowDiag, sizeof(shadowDiag),
                                       NULL, 0,
                                       &returned);
                    return ppdev->hsurfEng;
                }
                shadowDiag = 0x30000UL;
                if (pso) {
                    EngUnlockSurface(pso);
                }
            } else {
                shadowDiag = 0x20000UL;
            }
            EngDeleteSurface(ppdev->hsurfEng);
            ppdev->hsurfEng = NULL;
        } else {
            shadowDiag = 0x10000UL;
        }

        /* Strategy 2: EngAllocMem-backed WB RAM shadow bitmap */
        ppdev->pjShadow = (PBYTE)EngAllocMem(FL_ZERO_MEMORY, ppdev->cjShadow, IGFX2KD_TAG);
        if (ppdev->pjShadow) {
            ppdev->hsurfEng = (HSURF)EngCreateBitmap(sizl,
                                                     ppdev->lDeltaScreen,
                                                     ppdev->iBitmapFormat,
                                                     BMF_TOPDOWN,
                                                     ppdev->pjShadow);
            if (ppdev->hsurfEng) {
                if (EngAssociateSurface(ppdev->hsurfEng, ppdev->hdevEng, flHooks)) {
                    SURFOBJ *pso = EngLockSurface(ppdev->hsurfEng);
                    if (pso && pso->pvScan0 && pso->lDelta > 0) {
                        shadowDiag |= 2UL;
                        ppdev->bShadowActive = TRUE;
                        igfx_flush_full(ppdev, pso);
                        EngUnlockSurface(pso);
                        EngDeviceIoControl(ppdev->hDriver,
                                           IOCTL_IGFX_RECORD_SHADOW,
                                           &shadowDiag, sizeof(shadowDiag),
                                           NULL, 0,
                                           &returned);
                        return ppdev->hsurfEng;
                    }
                    if (pso) {
                        EngUnlockSurface(pso);
                    }
                }
                EngDeleteSurface(ppdev->hsurfEng);
                ppdev->hsurfEng = NULL;
            }
            EngFreeMem(ppdev->pjShadow);
            ppdev->pjShadow = NULL;
        }

        /* Strategy 3: Graceful fallback to direct unhooked LFB */
        ppdev->bShadowActive = FALSE;
        ppdev->hsurfEng = (HSURF)EngCreateBitmap(sizl,
                                                 ppdev->lDeltaScreen,
                                                 ppdev->iBitmapFormat,
                                                 BMF_TOPDOWN,
                                                 ppdev->pjScreen + ppdev->virtPrimaryOff);
        if (ppdev->hsurfEng) {
            if (EngAssociateSurface(ppdev->hsurfEng, ppdev->hdevEng, 0UL)) {
                shadowDiag |= 3UL;
                EngDeviceIoControl(ppdev->hDriver,
                                   IOCTL_IGFX_RECORD_SHADOW,
                                   &shadowDiag, sizeof(shadowDiag),
                                   NULL, 0,
                                   &returned);
                return ppdev->hsurfEng;
            }
            EngDeleteSurface(ppdev->hsurfEng);
            ppdev->hsurfEng = NULL;
        }
    }

fail_unmap:
    if (ppdev->pulVirtRow) {
        EngFreeMem(ppdev->pulVirtRow);
        ppdev->pulVirtRow = NULL;
    }
    if (ppdev->pbVirtSrcRow) {
        EngFreeMem(ppdev->pbVirtSrcRow);
        ppdev->pbVirtSrcRow = NULL;
    }
    ppdev->bVirtualMode = FALSE;
    ppdev->virtPrimaryOff = 0UL;
    if (ppdev->pjShadow) {
        EngFreeMem(ppdev->pjShadow);
        ppdev->pjShadow = NULL;
    }
    vm.RequestedVirtualAddress = ppdev->pjVideoRamBase;
    EngDeviceIoControl(ppdev->hDriver,
                       IOCTL_VIDEO_UNMAP_VIDEO_MEMORY,
                       &vm, sizeof(vm),
                       NULL, 0,
                       &returned);
    ppdev->pjVideoRamBase = NULL;
    ppdev->pjScreen = NULL;
    ppdev->cjVideoRam = 0UL;
    ppdev->cjFrameBuffer = 0UL;
    ppdev->ulFrameOffset = 0UL;
    return NULL;
}

static VOID APIENTRY Igfx2kdDisableSurface(DHPDEV dhpdev) {
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    VIDEO_MEMORY vm;
    DWORD returned = 0;

    if (!ppdev) {
        return;
    }
    igfx_d3d_free_all(ppdev);
    if (g_IgfxActivePdev == ppdev) {
        g_IgfxActivePdev = NULL;
    }
    ppdev->bShadowActive = FALSE;
    ppdev->bPrimaryDirtyFromLock = FALSE;
    ppdev->bVirtualMode = FALSE;
    ppdev->virtPrimaryOff = 0UL;
    ppdev->cDirty = 0u;
    ppdev->bBatchReady = FALSE;

    if (ppdev->hsurfEng) {
        EngDeleteSurface(ppdev->hsurfEng);
        ppdev->hsurfEng = NULL;
    }
    if (ppdev->pulVirtRow) {
        EngFreeMem(ppdev->pulVirtRow);
        ppdev->pulVirtRow = NULL;
    }
    if (ppdev->pbVirtSrcRow) {
        EngFreeMem(ppdev->pbVirtSrcRow);
        ppdev->pbVirtSrcRow = NULL;
    }
    if (ppdev->pjShadow) {
        EngFreeMem(ppdev->pjShadow);
        ppdev->pjShadow = NULL;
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
        ppdev->cjVideoRam = 0UL;
        ppdev->cjFrameBuffer = 0UL;
        ppdev->ulFrameOffset = 0UL;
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
        if (ppdev->bVirtualMode && ppdev->pjScreen && ppdev->natFrameBytes > 0UL) {
            igfx_fill_wc_dwords(ppdev->pjScreen, 0UL, ppdev->natFrameBytes >> 2);
            igfx_sfence();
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

/* ---- Sync-batching & 32bpp In-Shadow Fast Blitters ---------------------- */

static VOID APIENTRY Igfx2kdSynchronizeSurface(SURFOBJ *pso, RECTL *prcl, FLONG fl) {
    IGFX_PDEV *ppdev = igfx_target_pdev(pso);
    ULONG seenBit;
    DWORD returned = 0;

    (void)prcl;
    if (!ppdev) {
        return;
    }
    seenBit = fl & (DSS_TIMER_EVENT | DSS_FLUSH_EVENT);
    if ((seenBit & ~ppdev->flSyncSeen) != 0UL) {
        ppdev->flSyncSeen |= seenBit;
        EngDeviceIoControl(ppdev->hDriver,
                           IOCTL_IGFX_RECORD_SYNC,
                           &ppdev->flSyncSeen, sizeof(ULONG),
                           NULL, 0,
                           &returned);
    }
    if ((ppdev->flSyncSeen & DSS_TIMER_EVENT) != 0UL) {
        ppdev->bBatchReady = TRUE;
    }
    igfx_flush_pending(ppdev, pso);
}

static VOID APIENTRY Igfx2kdSynchronize(DHPDEV dhpdev, RECTL *prcl) {
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    (void)prcl;
    if (ppdev && ppdev->bShadowActive && ppdev->cDirty > 0u && ppdev->hsurfEng) {
        SURFOBJ *pso = EngLockSurface(ppdev->hsurfEng);
        if (pso) {
            igfx_flush_pending(ppdev, pso);
            EngUnlockSurface(pso);
        }
    }
}

static BOOLEAN igfx_fast_solid_fill32(
    IGFX_PDEV *ppdev,
    SURFOBJ *pso,
    CLIPOBJ *pco,
    const RECTL *prclTrg,
    ULONG color)
{
    RECTL r;
    LONG y, rows;
    ULONG dwords, stride;
    BYTE *dst;

    if (!ppdev || !pso || !pso->pvScan0 || pso->lDelta <= 0 || !prclTrg ||
        ppdev->ulBitCount != 32u || pso->iBitmapFormat != BMF_32BPP) {
        return FALSE;
    }
    if (pco && pco->iDComplexity > DC_RECT) {
        return FALSE;
    }
    if (prclTrg->left >= prclTrg->right || prclTrg->top >= prclTrg->bottom) {
        return FALSE;
    }
    r = *prclTrg;
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > (LONG)ppdev->cxScreen) r.right = (LONG)ppdev->cxScreen;
    if (r.bottom > (LONG)ppdev->cyScreen) r.bottom = (LONG)ppdev->cyScreen;
    if (pco && pco->iDComplexity == DC_RECT) {
        RECTL inter;
        if (!igfx_intersect_rect(&r, &pco->rclBounds, &inter)) {
            return TRUE;
        }
        r = inter;
    }
    if (r.left >= r.right || r.top >= r.bottom) {
        return TRUE;
    }
    dwords = (ULONG)(r.right - r.left);
    rows = r.bottom - r.top;
    stride = (ULONG)pso->lDelta;
    dst = (BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)r.top * (SIZE_T)stride +
          (SIZE_T)(ULONG)r.left * 4u;
    for (y = 0; y < rows; y++) {
        igfx_ram_fill_dwords(dst, color, dwords);
        dst += stride;
    }
    igfx_flush_rect(ppdev, pso, NULL, &r);
    return TRUE;
}

static BOOLEAN igfx_fast_copy32(
    IGFX_PDEV *ppdev,
    SURFOBJ *psoDest,
    SURFOBJ *psoSrc,
    CLIPOBJ *pco,
    XLATEOBJ *pxlo,
    const RECTL *prclDest,
    const POINTL *pptlSrc)
{
    RECTL r;
    LONG srcX, srcY, w, h, y;
    ULONG dstStride, srcStride;
    BYTE *dst;
    const BYTE *src;

    if (!ppdev || !psoDest || !psoSrc || !psoDest->pvScan0 || !psoSrc->pvScan0 ||
        !prclDest || !pptlSrc || ppdev->ulBitCount != 32u ||
        psoDest->iBitmapFormat != BMF_32BPP || psoSrc->iBitmapFormat != BMF_32BPP ||
        psoDest->lDelta <= 0 || psoSrc->lDelta <= 0) {
        return FALSE;
    }
    if (pxlo && !(pxlo->flXlate & XO_TRIVIAL)) {
        return FALSE;
    }
    if (pco && pco->iDComplexity > DC_RECT) {
        return FALSE;
    }
    if (prclDest->left >= prclDest->right || prclDest->top >= prclDest->bottom) {
        return FALSE;
    }
    r = *prclDest;
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > (LONG)ppdev->cxScreen) r.right = (LONG)ppdev->cxScreen;
    if (r.bottom > (LONG)ppdev->cyScreen) r.bottom = (LONG)ppdev->cyScreen;
    if (pco && pco->iDComplexity == DC_RECT) {
        RECTL inter;
        if (!igfx_intersect_rect(&r, &pco->rclBounds, &inter)) {
            return TRUE;
        }
        r = inter;
    }
    if (r.left >= r.right || r.top >= r.bottom) {
        return TRUE;
    }
    srcX = pptlSrc->x + (r.left - prclDest->left);
    srcY = pptlSrc->y + (r.top - prclDest->top);
    w = r.right - r.left;
    h = r.bottom - r.top;
    if (srcX < 0 || srcY < 0 ||
        (ULONG)srcX > (ULONG)psoSrc->sizlBitmap.cx ||
        (ULONG)w > (ULONG)(psoSrc->sizlBitmap.cx - srcX) ||
        (ULONG)srcY > (ULONG)psoSrc->sizlBitmap.cy ||
        (ULONG)h > (ULONG)(psoSrc->sizlBitmap.cy - srcY)) {
        return FALSE;
    }
    dstStride = (ULONG)psoDest->lDelta;
    srcStride = (ULONG)psoSrc->lDelta;
    if (psoSrc->pvScan0 == psoDest->pvScan0 && r.top == srcY &&
        r.left > srcX && r.left < srcX + w) {
        return FALSE;
    }
    if (psoSrc->pvScan0 == psoDest->pvScan0 && r.top > srcY && r.top < srcY + h) {
        dst = (BYTE *)psoDest->pvScan0 + (SIZE_T)(ULONG)(r.bottom - 1) * (SIZE_T)dstStride +
              (SIZE_T)(ULONG)r.left * 4u;
        src = (const BYTE *)psoSrc->pvScan0 + (SIZE_T)(ULONG)(srcY + h - 1) * (SIZE_T)srcStride +
              (SIZE_T)(ULONG)srcX * 4u;
        for (y = h - 1; y >= 0; y--) {
            igfx_ram_copy_dwords(dst, src, (ULONG)w);
            dst -= dstStride;
            src -= srcStride;
        }
    } else {
        dst = (BYTE *)psoDest->pvScan0 + (SIZE_T)(ULONG)r.top * (SIZE_T)dstStride +
              (SIZE_T)(ULONG)r.left * 4u;
        src = (const BYTE *)psoSrc->pvScan0 + (SIZE_T)(ULONG)srcY * (SIZE_T)srcStride +
              (SIZE_T)(ULONG)srcX * 4u;
        for (y = 0; y < h; y++) {
            igfx_ram_copy_dwords(dst, src, (ULONG)w);
            dst += dstStride;
            src += srcStride;
        }
    }
    igfx_flush_rect(ppdev, psoDest, NULL, &r);
    return TRUE;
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
    if (ppdevTrg && !psoMask) {
        if (rop4 == 0xCCCCUL && psoSrc &&
            igfx_fast_copy32(ppdevTrg, psoTrg, psoSrc, pco, pxlo, prclTrg, pptlSrc)) {
            return TRUE;
        }
        if (rop4 == 0xF0F0UL && pbo && pbo->iSolidColor != 0xFFFFFFFFUL &&
            igfx_fast_solid_fill32(ppdevTrg, psoTrg, pco, prclTrg, pbo->iSolidColor)) {
            return TRUE;
        }
        if (rop4 == 0x0000UL &&
            igfx_fast_solid_fill32(ppdevTrg, psoTrg, pco, prclTrg, 0x00000000UL)) {
            return TRUE;
        }
        if (rop4 == 0xFFFFUL &&
            igfx_fast_solid_fill32(ppdevTrg, psoTrg, pco, prclTrg, 0xFFFFFFFFUL)) {
            return TRUE;
        }
    }
    {
        BOOL ok = EngBitBlt(psoTrg, psoSrc, psoMask, pco, pxlo, prclTrg,
                            pptlSrc, pptlMask, pbo, pptlBrush, rop4);
        if (ok && ppdevTrg) {
            igfx_flush_rect(ppdevTrg, psoTrg, pco, prclTrg);
        }
        return ok;
    }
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
    if (ppdevTrg && igfx_fast_copy32(ppdevTrg, psoDest, psoSrc, pco, pxlo, prclDest, pptlSrc)) {
        return TRUE;
    }
    {
        BOOL ok = EngCopyBits(psoDest, psoSrc, pco, pxlo, prclDest, pptlSrc);
        if (ok && ppdevTrg) {
            igfx_flush_rect(ppdevTrg, psoDest, pco, prclDest);
        }
        return ok;
    }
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

/* ---- 2D DirectDraw HAL -------------------------------------------------- */

#define IGFX_DD_UNSUPPORTED_BLT_FLAGS ( \
    DDBLT_ALPHA | DDBLT_ROTATIONANGLE | DDBLT_KEYDEST | \
    DDBLT_KEYDESTOVERRIDE | DDBLT_KEYSRC | DDBLT_KEYSRCOVERRIDE | \
    DDBLT_ZBUFFER )

#define IGFX_DD_UNSUPPORTED_DDFX ( \
    DDBLTFX_MIRRORLEFTRIGHT | DDBLTFX_MIRRORUPDOWN | \
    DDBLTFX_ROTATE90 | DDBLTFX_ROTATE180 | DDBLTFX_ROTATE270 )

#define IGFX_DD_DISALLOWED_CAPS_NOFLIP ( \
    DDSCAPS_OVERLAY )

#define IGFX_DD_DISALLOWED_CAPS ( \
    DDSCAPS_FLIP | IGFX_DD_DISALLOWED_CAPS_NOFLIP )

static __inline BOOLEAN igfx_dd_can_flip(const IGFX_PDEV *ppdev) {
    ULONG offscreenStart;
    if (!ppdev || ppdev->cjFrameBuffer < ppdev->virtPrimaryOff + ppdev->cjShadow) {
        return FALSE;
    }
    offscreenStart = (ppdev->virtPrimaryOff + ppdev->cjShadow + 0xFFFUL) & ~0xFFFUL;
    return (ppdev->cjFrameBuffer > offscreenStart &&
            (ppdev->cjFrameBuffer - offscreenStart) >= ppdev->cjShadow) ? TRUE : FALSE;
}

static __inline VOID igfx_stretch_copy_row(
    BYTE *dst,
    const BYTE *src,
    ULONG bpp,
    ULONG dstW,
    ULONG srcW)
{
    ULONG x;
    if (bpp == 32u) {
        ULONG *d = (ULONG *)dst;
        const ULONG *s = (const ULONG *)src;
        for (x = 0; x < dstW; x++) {
            d[x] = s[(x * srcW) / dstW];
        }
    } else if (bpp == 16u) {
        USHORT *d = (USHORT *)dst;
        const USHORT *s = (const USHORT *)src;
        for (x = 0; x < dstW; x++) {
            d[x] = s[(x * srcW) / dstW];
        }
    } else if (bpp == 8u) {
        for (x = 0; x < dstW; x++) {
            dst[x] = src[(x * srcW) / dstW];
        }
    } else if (bpp == 24u) {
        for (x = 0; x < dstW; x++) {
            ULONG sx = ((x * srcW) / dstW) * 3UL;
            dst[x * 3UL + 0] = src[sx + 0];
            dst[x * 3UL + 1] = src[sx + 1];
            dst[x * 3UL + 2] = src[sx + 2];
        }
    }
}

static BOOLEAN igfx_dd_bounds_ok(
    const DD_SURFACE_GLOBAL *gbl,
    const RECTL *r,
    ULONG bpp,
    ULONG cjFrameBuffer,
    ULONG *outOff)
{
    ULONG Bpp = bpp >> 3;
    ULONG pitch;
    ULONG lastRowOff;
    ULONGLONG rowBytes;
    ULONGLONG totalEnd;
    ULONGLONG fpOff;

    if (!gbl || !r || (Bpp != 1u && Bpp != 2u && Bpp != 3u && Bpp != 4u)) {
        return FALSE;
    }
    if (gbl->lPitch <= 0) {
        return FALSE;
    }
    if (r->left < 0 || r->top < 0 || r->right <= r->left || r->bottom <= r->top) {
        return FALSE;
    }
    if ((ULONG)r->right > gbl->wWidth || (ULONG)r->bottom > gbl->wHeight) {
        return FALSE;
    }
    pitch = (ULONG)gbl->lPitch;
    rowBytes = (ULONGLONG)(ULONG)r->right * (ULONGLONG)Bpp;
    if (rowBytes > (ULONGLONG)pitch) {
        return FALSE;
    }
    fpOff = (ULONGLONG)gbl->fpVidMem;
    if (fpOff >= (ULONGLONG)cjFrameBuffer) {
        return FALSE;
    }
    lastRowOff = (ULONG)(r->bottom - 1);
    totalEnd = fpOff + (ULONGLONG)lastRowOff * (ULONGLONG)pitch + rowBytes;
    if (totalEnd > (ULONGLONG)cjFrameBuffer) {
        return FALSE;
    }
    if (outOff) {
        *outOff = (ULONG)fpOff;
    }
    return TRUE;
}

static DWORD APIENTRY Igfx2kdDdMapMemory(PDD_MAPMEMORYDATA lpMapMemory) {
    IGFX_PDEV *ppdev;
    VIDEO_SHARE_MEMORY vsm;
    VIDEO_SHARE_MEMORY_INFORMATION vsmi;
    DWORD returned = 0;

    if (!lpMapMemory || !lpMapMemory->lpDD) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    ppdev = (IGFX_PDEV *)lpMapMemory->lpDD->dhpdev;
    if (!ppdev || !ppdev->pjScreen || ppdev->cjFrameBuffer == 0UL) {
        lpMapMemory->ddRVal = DDERR_GENERIC;
        return DDHAL_DRIVER_HANDLED;
    }

    if (lpMapMemory->bMap) {
        igfx_zero(&vsm, sizeof(vsm));
        igfx_zero(&vsmi, sizeof(vsmi));
        vsm.ProcessHandle = lpMapMemory->hProcess;
        vsm.ViewOffset = ppdev->ulFrameOffset;
        vsm.ViewSize = ppdev->cjFrameBuffer;
        vsm.RequestedVirtualAddress = NULL;
        if (EngDeviceIoControl(ppdev->hDriver,
                               IOCTL_VIDEO_SHARE_VIDEO_MEMORY,
                               &vsm, sizeof(vsm),
                               &vsmi, sizeof(vsmi),
                               &returned) == 0 &&
            vsmi.VirtualAddress != NULL) {
            lpMapMemory->fpProcess = (FLATPTR)vsmi.VirtualAddress;
            lpMapMemory->ddRVal = DD_OK;
        } else {
            lpMapMemory->fpProcess = 0;
            lpMapMemory->ddRVal = DDERR_GENERIC;
        }
    } else {
        if (lpMapMemory->fpProcess != 0) {
            igfx_zero(&vsm, sizeof(vsm));
            vsm.ProcessHandle = lpMapMemory->hProcess;
            vsm.RequestedVirtualAddress = (PVOID)lpMapMemory->fpProcess;
            EngDeviceIoControl(ppdev->hDriver,
                               IOCTL_VIDEO_UNSHARE_VIDEO_MEMORY,
                               &vsm, sizeof(vsm),
                               NULL, 0,
                               &returned);
        }
        lpMapMemory->ddRVal = DD_OK;
    }
    return DDHAL_DRIVER_HANDLED;
}

static BOOLEAN igfx_d3d_pf_supported(const DDPIXELFORMAT *pf, ULONG ddsCaps) {
    if (!pf) {
        return FALSE;
    }
    if ((ddsCaps & DDSCAPS_ZBUFFER) != 0UL || (pf->dwFlags & DDPF_ZBUFFER) != 0UL) {
        return (pf->dwZBufferBitDepth == 16UL || pf->dwZBufferBitDepth == 32UL) ? TRUE : FALSE;
    }
    if ((pf->dwFlags & DDPF_RGB) != 0UL) {
        if (pf->dwRGBBitCount == 32UL &&
            pf->dwRBitMask == 0x00FF0000UL && pf->dwGBitMask == 0x0000FF00UL && pf->dwBBitMask == 0x000000FFUL) {
            return TRUE;
        }
        if (pf->dwRGBBitCount == 16UL) {
            if (pf->dwRBitMask == 0xF800UL && pf->dwGBitMask == 0x07E0UL && pf->dwBBitMask == 0x001FUL) {
                return TRUE;
            }
            if (pf->dwRBitMask == 0x7C00UL && pf->dwGBitMask == 0x03E0UL && pf->dwBBitMask == 0x001FUL) {
                return TRUE;
            }
            if (pf->dwRBitMask == 0x0F00UL && pf->dwGBitMask == 0x00F0UL && pf->dwBBitMask == 0x000FUL &&
                pf->dwRGBAlphaBitMask == 0xF000UL) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

static DWORD APIENTRY Igfx2kdDdCanCreateSurface(PDD_CANCREATESURFACEDATA lpCanCreateSurface) {
    IGFX_PDEV *ppdev;
    const DDSURFACEDESC *desc;
    ULONG caps = 0UL;

    if (!lpCanCreateSurface || !lpCanCreateSurface->lpDD) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    ppdev = (IGFX_PDEV *)lpCanCreateSurface->lpDD->dhpdev;
    if (!ppdev || !ppdev->pjScreen) {
        lpCanCreateSurface->ddRVal = DDERR_GENERIC;
        return DDHAL_DRIVER_HANDLED;
    }
    desc = lpCanCreateSurface->lpDDSurfaceDesc;
    if (desc) {
        caps = desc->ddsCaps.dwCaps;
        if ((caps & IGFX_DD_DISALLOWED_CAPS_NOFLIP) != 0UL) {
            lpCanCreateSurface->ddRVal = DDERR_INVALIDCAPS;
            return DDHAL_DRIVER_HANDLED;
        }
        if ((caps & DDSCAPS_FLIP) != 0UL && !igfx_dd_can_flip(ppdev)) {
            lpCanCreateSurface->ddRVal = DDERR_INVALIDCAPS;
            return DDHAL_DRIVER_HANDLED;
        }
    }
    if (lpCanCreateSurface->bIsDifferentPixelFormat) {
        if (!desc || ((caps & (DDSCAPS_TEXTURE | DDSCAPS_ZBUFFER | DDSCAPS_3DDEVICE)) == 0UL) ||
            ((desc->dwFlags & DDSD_PIXELFORMAT) != 0UL && !igfx_d3d_pf_supported(&desc->ddpfPixelFormat, caps))) {
            lpCanCreateSurface->ddRVal = DDERR_UNSUPPORTEDFORMAT;
            return DDHAL_DRIVER_HANDLED;
        }
    }
    lpCanCreateSurface->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY Igfx2kdDdWaitForVerticalBlank(PDD_WAITFORVERTICALBLANKDATA lpWaitForVB) {
    if (!lpWaitForVB) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (lpWaitForVB->dwFlags == DDWAITVB_I_TESTVB) {
        lpWaitForVB->bIsInVB = TRUE;
    }
    lpWaitForVB->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY Igfx2kdDdGetBltStatus(PDD_GETBLTSTATUSDATA lpGetBltStatus) {
    if (!lpGetBltStatus) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    lpGetBltStatus->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY Igfx2kdDdGetFlipStatus(PDD_GETFLIPSTATUSDATA lpGetFlipStatus) {
    if (!lpGetFlipStatus) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    lpGetFlipStatus->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static VOID igfx_d3d_invalidate_fp(IGFX_PDEV *ppdev, FLATPTR fpVidMem, BOOLEAN isWrite);

static DWORD APIENTRY Igfx2kdDdFlip(PDD_FLIPDATA lpFlip) {
    IGFX_PDEV *ppdev;
    PDD_SURFACE_LOCAL targLcl;
    PDD_SURFACE_GLOBAL targGbl;

    if (!lpFlip || !lpFlip->lpDD) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    ppdev = (IGFX_PDEV *)lpFlip->lpDD->dhpdev;
    targLcl = lpFlip->lpSurfTarg;
    targGbl = targLcl ? targLcl->lpGbl : NULL;
    if (!ppdev || !ppdev->pjScreen || !targGbl) {
        lpFlip->ddRVal = DDERR_GENERIC;
        return DDHAL_DRIVER_HANDLED;
    }
    igfx_d3d_invalidate_fp(ppdev, ppdev->virtPrimaryOff, TRUE);
    igfx_d3d_invalidate_fp(ppdev, targGbl->fpVidMem, TRUE);

    if (ppdev->bVirtualMode || targGbl->fpVidMem != ppdev->virtPrimaryOff) {
        ULONG bpp = (targGbl->ddpfSurface.dwRGBBitCount != 0UL)
                    ? targGbl->ddpfSurface.dwRGBBitCount : ppdev->ulBitCount;
        ULONG Bpp = bpp >> 3;
        ULONG w = (targGbl->wWidth < ppdev->cxScreen) ? targGbl->wWidth : ppdev->cxScreen;
        ULONG h = (targGbl->wHeight < ppdev->cyScreen) ? targGbl->wHeight : ppdev->cyScreen;
        ULONG rowBytes = w * Bpp;
        ULONG srcPitch, dstPitch;
        RECTL rSrc, rFull;
        ULONG srcOff;
        LONG y;

        if (w == 0UL || h == 0UL || (Bpp != 1u && Bpp != 2u && Bpp != 3u && Bpp != 4u)) {
            lpFlip->ddRVal = DDERR_GENERIC;
            return DDHAL_DRIVER_HANDLED;
        }
        rSrc.left = 0;
        rSrc.top = 0;
        rSrc.right = (LONG)w;
        rSrc.bottom = (LONG)h;
        if (!igfx_dd_bounds_ok(targGbl, &rSrc, bpp, ppdev->cjFrameBuffer, &srcOff)) {
            lpFlip->ddRVal = DDERR_GENERIC;
            return DDHAL_DRIVER_HANDLED;
        }
        srcPitch = (ULONG)targGbl->lPitch;
        dstPitch = (ULONG)ppdev->lDeltaScreen;

        if (ppdev->bVirtualMode) {
            rFull.left = 0;
            rFull.top = 0;
            rFull.right = (LONG)w;
            rFull.bottom = (LONG)h;
            igfx_present_virt_rect(ppdev, ppdev->pjScreen + srcOff, srcPitch, bpp, TRUE, &rFull);
            igfx_sfence();
            lpFlip->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }

        if ((ULONGLONG)(h - 1UL) * (ULONGLONG)dstPitch + (ULONGLONG)rowBytes >
            (ULONGLONG)ppdev->cjFrameBuffer) {
            lpFlip->ddRVal = DDERR_GENERIC;
            return DDHAL_DRIVER_HANDLED;
        }

        if (ppdev->bShadowActive && ppdev->hsurfEng && bpp == ppdev->ulBitCount) {
            SURFOBJ *pso = EngLockSurface(ppdev->hsurfEng);
            if (pso && pso->pvScan0 && pso->lDelta > 0) {
                ULONG shPitch = (ULONG)pso->lDelta;
                const BYTE *wcSrc = ppdev->pjScreen + srcOff;
                BYTE *shDst = (BYTE *)pso->pvScan0;
                for (y = 0; y < (LONG)h; y++) {
                    igfx_copy_wc_row_ex(shDst, wcSrc, rowBytes, ppdev->bHasSse41, FALSE);
                    wcSrc += srcPitch;
                    shDst += shPitch;
                }
                rFull.left = 0;
                rFull.top = 0;
                rFull.right = (LONG)w;
                rFull.bottom = (LONG)h;
                igfx_flush_single_rect_nofence(ppdev, pso, &rFull);
                igfx_sfence();
                ppdev->cDirty = 0u;
                if (w == ppdev->cxScreen && h == ppdev->cyScreen) {
                    ppdev->bPrimaryDirtyFromLock = FALSE;
                }
                EngUnlockSurface(pso);
                lpFlip->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (pso) {
                EngUnlockSurface(pso);
            }
        }

        {
            const BYTE *wcSrc = ppdev->pjScreen + srcOff;
            BYTE *wcDst = ppdev->pjScreen;
            for (y = 0; y < (LONG)h; y++) {
                igfx_copy_wc_row_ex(wcDst, wcSrc, rowBytes, ppdev->bHasSse41, TRUE);
                wcSrc += srcPitch;
                wcDst += dstPitch;
            }
            igfx_sfence();
        }
    }

    lpFlip->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY Igfx2kdDdLock(PDD_LOCKDATA lpLock) {
    IGFX_PDEV *ppdev;
    PDD_SURFACE_LOCAL surf;

    if (!lpLock || !lpLock->lpDD || !lpLock->lpDDSurface || !lpLock->lpDDSurface->lpGbl) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    ppdev = (IGFX_PDEV *)lpLock->lpDD->dhpdev;
    surf = lpLock->lpDDSurface;
    if (ppdev) {
        igfx_d3d_invalidate_fp(ppdev, surf->lpGbl->fpVidMem, TRUE);
    }
    if (ppdev && surf->lpGbl->fpVidMem == ppdev->virtPrimaryOff) {
        if (ppdev->bShadowActive && ppdev->cDirty > 0u) {
            Igfx2kdSynchronize((DHPDEV)ppdev, NULL);
        }
        ppdev->bPrimaryDirtyFromLock = TRUE;
    }
    return DDHAL_DRIVER_NOTHANDLED;
}

static DWORD APIENTRY Igfx2kdDdUnlock(PDD_UNLOCKDATA lpUnlock) {
    IGFX_PDEV *ppdev;
    PDD_SURFACE_LOCAL surf;

    if (!lpUnlock) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    ppdev = lpUnlock->lpDD ? (IGFX_PDEV *)lpUnlock->lpDD->dhpdev : NULL;
    surf = lpUnlock->lpDDSurface;
    if (ppdev && surf && surf->lpGbl) {
        igfx_d3d_invalidate_fp(ppdev, surf->lpGbl->fpVidMem, TRUE);
    }
    if (ppdev && ppdev->bVirtualMode && surf && surf->lpGbl &&
        ((surf->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE) != 0UL ||
         surf->lpGbl->fpVidMem == ppdev->virtPrimaryOff) &&
        surf->lpGbl->lPitch > 0 && ppdev->cyScreen > 0UL) {
        ULONGLONG fpOff = (ULONGLONG)surf->lpGbl->fpVidMem;
        ULONGLONG pitch = (ULONGLONG)(ULONG)surf->lpGbl->lPitch;
        ULONGLONG rowBytes = (ULONGLONG)ppdev->cxScreen * (ULONGLONG)(ppdev->ulBitCount >> 3);
        if (rowBytes <= pitch &&
            fpOff < (ULONGLONG)ppdev->cjFrameBuffer &&
            fpOff + (ULONGLONG)(ppdev->cyScreen - 1UL) * pitch + rowBytes <= (ULONGLONG)ppdev->cjFrameBuffer) {
            RECTL rFull;
            rFull.left = 0;
            rFull.top = 0;
            rFull.right = (LONG)ppdev->cxScreen;
            rFull.bottom = (LONG)ppdev->cyScreen;
            igfx_present_virt_rect(ppdev,
                                   ppdev->pjScreen + (ULONG)fpOff,
                                   (ULONG)pitch,
                                   ppdev->ulBitCount,
                                   TRUE,
                                   &rFull);
            igfx_sfence();
        }
    }
    lpUnlock->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY Igfx2kdDdBlt(PDD_BLTDATA lpBlt) {
    IGFX_PDEV *ppdev;
    PDD_SURFACE_LOCAL dstLcl;
    PDD_SURFACE_GLOBAL dstGbl;
    ULONG dstBpp, dstBppBytes, dstOff, dstPitch;
    BOOLEAN dstIsScanout0, isColorFill, isRopCopy;
    DWORD flags;
    RECTL rDst;
    LONG w, h;

    if (!lpBlt || !lpBlt->lpDD || lpBlt->IsClipped) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    ppdev = (IGFX_PDEV *)lpBlt->lpDD->dhpdev;
    dstLcl = lpBlt->lpDDDestSurface;
    dstGbl = dstLcl ? dstLcl->lpGbl : NULL;
    if (!ppdev || !ppdev->pjScreen || !dstGbl) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    flags = lpBlt->dwFlags;
    if ((flags & IGFX_DD_UNSUPPORTED_BLT_FLAGS) != 0UL) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if ((flags & DDBLT_DDFX) != 0UL &&
        (lpBlt->bltFX.dwDDFX & IGFX_DD_UNSUPPORTED_DDFX) != 0UL) {
        return DDHAL_DRIVER_NOTHANDLED;
    }

    dstBpp = (dstGbl->ddpfSurface.dwRGBBitCount != 0UL)
             ? dstGbl->ddpfSurface.dwRGBBitCount : ppdev->ulBitCount;
    rDst = lpBlt->rDest;
    if (!igfx_dd_bounds_ok(dstGbl, &rDst, dstBpp, ppdev->cjFrameBuffer, &dstOff)) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    dstBppBytes = dstBpp >> 3;
    dstPitch = (ULONG)dstGbl->lPitch;
    w = rDst.right - rDst.left;
    h = rDst.bottom - rDst.top;
    dstIsScanout0 = (dstGbl->fpVidMem == ppdev->virtPrimaryOff);

    igfx_d3d_invalidate_fp(ppdev, dstGbl->fpVidMem, TRUE);
    if (dstIsScanout0 && ppdev->bShadowActive && ppdev->cDirty > 0u) {
        Igfx2kdSynchronize((DHPDEV)ppdev, NULL);
    }

    isColorFill = ((flags & DDBLT_COLORFILL) != 0UL);
    isRopCopy = (!isColorFill) &&
                (lpBlt->lpDDSrcSurface != NULL) &&
                (((flags & DDBLT_ROP) == 0UL) || ((lpBlt->bltFX.dwROP & 0x00FF0000UL) == 0x00CC0000UL));

    if (isColorFill) {
        ULONG color = lpBlt->bltFX.dwFillColor;
        BYTE *wcDst = ppdev->pjScreen + dstOff +
                      (SIZE_T)(ULONG)rDst.top * (SIZE_T)dstPitch +
                      (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
        LONG y;

        for (y = 0; y < h; y++) {
            igfx_fill_bytes_row(wcDst, color, dstBpp, (ULONG)w, TRUE);
            wcDst += dstPitch;
        }
        igfx_sfence();

        if (dstIsScanout0 && ppdev->bShadowActive && ppdev->hsurfEng &&
            dstBpp == ppdev->ulBitCount &&
            rDst.right <= (LONG)ppdev->cxScreen &&
            rDst.bottom <= (LONG)ppdev->cyScreen) {
            SURFOBJ *pso = EngLockSurface(ppdev->hsurfEng);
            if (pso && pso->pvScan0 && pso->lDelta > 0) {
                ULONG shPitch = (ULONG)pso->lDelta;
                BYTE *shDst = (BYTE *)pso->pvScan0 +
                              (SIZE_T)(ULONG)rDst.top * (SIZE_T)shPitch +
                              (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                for (y = 0; y < h; y++) {
                    igfx_fill_bytes_row(shDst, color, dstBpp, (ULONG)w, FALSE);
                    shDst += shPitch;
                }
                if (ppdev->bVirtualMode) {
                    igfx_present_virt_rect(ppdev, (const BYTE *)pso->pvScan0, shPitch,
                                           dstBpp, FALSE, &rDst);
                    igfx_sfence();
                }
                if (rDst.left == 0 && rDst.top == 0 &&
                    rDst.right == (LONG)ppdev->cxScreen &&
                    rDst.bottom == (LONG)ppdev->cyScreen) {
                    ppdev->bPrimaryDirtyFromLock = FALSE;
                }
            }
            if (pso) {
                EngUnlockSurface(pso);
            }
        } else if (dstIsScanout0 && ppdev->bVirtualMode) {
            igfx_present_virt_rect(ppdev, ppdev->pjScreen + dstOff, dstPitch,
                                   dstBpp, TRUE, &rDst);
            igfx_sfence();
        }
        lpBlt->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    if (isRopCopy) {
        PDD_SURFACE_LOCAL srcLcl = lpBlt->lpDDSrcSurface;
        PDD_SURFACE_GLOBAL srcGbl = srcLcl ? srcLcl->lpGbl : NULL;
        RECTL rSrc = lpBlt->rSrc;
        ULONG srcBpp, srcOff, srcPitch, rowBytes;
        LONG srcW, srcH;
        BOOLEAN srcIsScanout0, sameSurface, copyRevRows, copyRevBytes, isStretched;
        SURFOBJ *pso = NULL;
        LONG y;

        if (!srcLcl || !srcGbl || (srcLcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) != 0UL) {
            return DDHAL_DRIVER_NOTHANDLED;
        }
        srcBpp = (srcGbl->ddpfSurface.dwRGBBitCount != 0UL)
                 ? srcGbl->ddpfSurface.dwRGBBitCount : ppdev->ulBitCount;
        if (srcBpp != dstBpp) {
            return DDHAL_DRIVER_NOTHANDLED;
        }
        if (!igfx_dd_bounds_ok(srcGbl, &rSrc, srcBpp, ppdev->cjFrameBuffer, &srcOff)) {
            return DDHAL_DRIVER_NOTHANDLED;
        }
        srcW = rSrc.right - rSrc.left;
        srcH = rSrc.bottom - rSrc.top;
        isStretched = (srcW != w || srcH != h);
        srcPitch = (ULONG)srcGbl->lPitch;
        rowBytes = (ULONG)w * dstBppBytes;
        srcIsScanout0 = (srcGbl->fpVidMem == ppdev->virtPrimaryOff);

        if (srcIsScanout0 && !dstIsScanout0 && ppdev->bShadowActive && ppdev->cDirty > 0u) {
            Igfx2kdSynchronize((DHPDEV)ppdev, NULL);
        }

        sameSurface = (srcOff == dstOff);
        if (isStretched) {
            if (sameSurface &&
                rDst.left < rSrc.right && rDst.right > rSrc.left &&
                rDst.top < rSrc.bottom && rDst.bottom > rSrc.top) {
                return DDHAL_DRIVER_NOTHANDLED;
            }
            if ((ULONG)srcW > 16384UL || (ULONG)srcH > 16384UL ||
                (ULONG)w > 16384UL || (ULONG)h > 16384UL) {
                return DDHAL_DRIVER_NOTHANDLED;
            }
        }
        copyRevRows = sameSurface && (rDst.top > rSrc.top) && (rDst.top < rSrc.bottom);
        copyRevBytes = sameSurface && (rDst.top == rSrc.top) &&
                       (rDst.left > rSrc.left) && (rDst.left < rSrc.right);

        if (ppdev->bShadowActive && ppdev->hsurfEng &&
            (dstIsScanout0 || (srcIsScanout0 && !ppdev->bPrimaryDirtyFromLock)) &&
            dstBpp == ppdev->ulBitCount &&
            (!dstIsScanout0 || (rDst.right <= (LONG)ppdev->cxScreen && rDst.bottom <= (LONG)ppdev->cyScreen)) &&
            (!srcIsScanout0 || (rSrc.right <= (LONG)ppdev->cxScreen && rSrc.bottom <= (LONG)ppdev->cyScreen))) {
            pso = EngLockSurface(ppdev->hsurfEng);
            if (pso && (!pso->pvScan0 || pso->lDelta <= 0)) {
                EngUnlockSurface(pso);
                pso = NULL;
            }
        }

        if (isStretched) {
            if (srcIsScanout0 && !ppdev->bPrimaryDirtyFromLock && pso) {
                ULONG shPitch = (ULONG)pso->lDelta;
                const BYTE *shSrcBase = (const BYTE *)pso->pvScan0 +
                                        (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
                if (dstIsScanout0) {
                    for (y = 0; y < h; y++) {
                        LONG sy = rSrc.top + (LONG)(((ULONG)y * (ULONG)srcH) / (ULONG)h);
                        const BYTE *srow = shSrcBase + (SIZE_T)(ULONG)sy * (SIZE_T)shPitch;
                        BYTE *drow = (BYTE *)pso->pvScan0 +
                                     (SIZE_T)(ULONG)(rDst.top + y) * (SIZE_T)shPitch +
                                     (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                        igfx_stretch_copy_row(drow, srow, dstBpp, (ULONG)w, (ULONG)srcW);
                    }
                    igfx_flush_single_rect_nofence(ppdev, pso, &rDst);
                    igfx_sfence();
                    if (rDst.left == 0 && rDst.top == 0 &&
                        rDst.right == (LONG)ppdev->cxScreen &&
                        rDst.bottom == (LONG)ppdev->cyScreen) {
                        ppdev->bPrimaryDirtyFromLock = FALSE;
                    }
                } else {
                    BYTE *wcDst = ppdev->pjScreen + dstOff +
                                  (SIZE_T)(ULONG)rDst.top * (SIZE_T)dstPitch +
                                  (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                    for (y = 0; y < h; y++) {
                        LONG sy = rSrc.top + (LONG)(((ULONG)y * (ULONG)srcH) / (ULONG)h);
                        const BYTE *srow = shSrcBase + (SIZE_T)(ULONG)sy * (SIZE_T)shPitch;
                        igfx_stretch_copy_row(wcDst, srow, dstBpp, (ULONG)w, (ULONG)srcW);
                        wcDst += dstPitch;
                    }
                    igfx_sfence();
                }
            } else if (dstIsScanout0 && pso) {
                ULONG shPitch = (ULONG)pso->lDelta;
                const BYTE *wcSrcBase = ppdev->pjScreen + srcOff +
                                        (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
                for (y = 0; y < h; y++) {
                    LONG sy = rSrc.top + (LONG)(((ULONG)y * (ULONG)srcH) / (ULONG)h);
                    const BYTE *srow = wcSrcBase + (SIZE_T)(ULONG)sy * (SIZE_T)srcPitch;
                    BYTE *drow = (BYTE *)pso->pvScan0 +
                                 (SIZE_T)(ULONG)(rDst.top + y) * (SIZE_T)shPitch +
                                 (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                    igfx_stretch_copy_row(drow, srow, dstBpp, (ULONG)w, (ULONG)srcW);
                }
                igfx_flush_single_rect_nofence(ppdev, pso, &rDst);
                igfx_sfence();
                if (rDst.left == 0 && rDst.top == 0 &&
                    rDst.right == (LONG)ppdev->cxScreen &&
                    rDst.bottom == (LONG)ppdev->cyScreen) {
                    ppdev->bPrimaryDirtyFromLock = FALSE;
                }
            } else {
                const BYTE *wcSrcBase = ppdev->pjScreen + srcOff +
                                        (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
                BYTE *wcDst = ppdev->pjScreen + dstOff +
                              (SIZE_T)(ULONG)rDst.top * (SIZE_T)dstPitch +
                              (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                for (y = 0; y < h; y++) {
                    LONG sy = rSrc.top + (LONG)(((ULONG)y * (ULONG)srcH) / (ULONG)h);
                    const BYTE *srow = wcSrcBase + (SIZE_T)(ULONG)sy * (SIZE_T)srcPitch;
                    igfx_stretch_copy_row(wcDst, srow, dstBpp, (ULONG)w, (ULONG)srcW);
                    wcDst += dstPitch;
                }
                if (dstIsScanout0 && ppdev->bVirtualMode) {
                    igfx_present_virt_rect(ppdev, ppdev->pjScreen + dstOff, dstPitch,
                                           dstBpp, TRUE, &rDst);
                }
                igfx_sfence();
            }
        } else if (srcIsScanout0 && dstIsScanout0 && !ppdev->bPrimaryDirtyFromLock && pso) {
            /* Zero WC reads: copy in WB shadow first, then burst-flush rDst to WC VRAM */
            ULONG shPitch = (ULONG)pso->lDelta;
            if (copyRevRows) {
                BYTE *shDst = (BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)(rDst.bottom - 1) * (SIZE_T)shPitch +
                              (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                const BYTE *shSrc = (const BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)(rSrc.bottom - 1) * (SIZE_T)shPitch +
                                    (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
                for (y = 0; y < h; y++) {
                    igfx_copy_ram_bytes_row(shDst, shSrc, rowBytes);
                    shDst -= shPitch;
                    shSrc -= shPitch;
                }
            } else if (copyRevBytes) {
                BYTE *shDst = (BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)rDst.top * (SIZE_T)shPitch +
                              (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                const BYTE *shSrc = (const BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)rSrc.top * (SIZE_T)shPitch +
                                    (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
                for (y = 0; y < h; y++) {
                    igfx_copy_bytes_row_rev(shDst, shSrc, rowBytes);
                    shDst += shPitch;
                    shSrc += shPitch;
                }
            } else {
                BYTE *shDst = (BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)rDst.top * (SIZE_T)shPitch +
                              (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                const BYTE *shSrc = (const BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)rSrc.top * (SIZE_T)shPitch +
                                    (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
                for (y = 0; y < h; y++) {
                    igfx_copy_ram_bytes_row(shDst, shSrc, rowBytes);
                    shDst += shPitch;
                    shSrc += shPitch;
                }
            }
            igfx_flush_single_rect_nofence(ppdev, pso, &rDst);
            igfx_sfence();
        } else if (srcIsScanout0 && !ppdev->bPrimaryDirtyFromLock && pso) {
            /* Zero WC reads: read WB shadow -> write WC offscreen */
            ULONG shPitch = (ULONG)pso->lDelta;
            const BYTE *shSrc = (const BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)rSrc.top * (SIZE_T)shPitch +
                                (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
            BYTE *wcDst = ppdev->pjScreen + dstOff + (SIZE_T)(ULONG)rDst.top * (SIZE_T)dstPitch +
                          (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
            for (y = 0; y < h; y++) {
                igfx_copy_wc_bytes_row(wcDst, shSrc, rowBytes);
                shSrc += shPitch;
                wcDst += dstPitch;
            }
            igfx_sfence();
        } else if (dstIsScanout0 && !srcIsScanout0 && pso) {
            /* Read WC offscreen ONCE (SSE4.1 movntdqa on x64) -> WB shadow -> WC primary */
            ULONG shPitch = (ULONG)pso->lDelta;
            const BYTE *wcSrc = ppdev->pjScreen + srcOff + (SIZE_T)(ULONG)rSrc.top * (SIZE_T)srcPitch +
                                (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
            BYTE *shDst = (BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)rDst.top * (SIZE_T)shPitch +
                          (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
            for (y = 0; y < h; y++) {
                igfx_copy_wc_row_ex(shDst, wcSrc, rowBytes, ppdev->bHasSse41, FALSE);
                wcSrc += srcPitch;
                shDst += shPitch;
            }
            igfx_flush_single_rect_nofence(ppdev, pso, &rDst);
            igfx_sfence();
            if (rDst.left == 0 && rDst.top == 0 &&
                rDst.right == (LONG)ppdev->cxScreen &&
                rDst.bottom == (LONG)ppdev->cyScreen) {
                ppdev->bPrimaryDirtyFromLock = FALSE;
            }
        } else {
            /* Direct VRAM-to-VRAM copy */
            if (copyRevRows) {
                BYTE *wcDst = ppdev->pjScreen + dstOff + (SIZE_T)(ULONG)(rDst.bottom - 1) * (SIZE_T)dstPitch +
                              (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                const BYTE *wcSrc = ppdev->pjScreen + srcOff + (SIZE_T)(ULONG)(rSrc.bottom - 1) * (SIZE_T)srcPitch +
                                    (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
                for (y = 0; y < h; y++) {
                    igfx_copy_wc_row_ex(wcDst, wcSrc, rowBytes, ppdev->bHasSse41, TRUE);
                    wcDst -= dstPitch;
                    wcSrc -= srcPitch;
                }
            } else if (copyRevBytes) {
                BYTE *wcDst = ppdev->pjScreen + dstOff + (SIZE_T)(ULONG)rDst.top * (SIZE_T)dstPitch +
                              (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                const BYTE *wcSrc = ppdev->pjScreen + srcOff + (SIZE_T)(ULONG)rSrc.top * (SIZE_T)srcPitch +
                                    (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
                for (y = 0; y < h; y++) {
                    igfx_copy_bytes_row_rev(wcDst, wcSrc, rowBytes);
                    wcDst += dstPitch;
                    wcSrc += srcPitch;
                }
            } else {
                BYTE *wcDst = ppdev->pjScreen + dstOff + (SIZE_T)(ULONG)rDst.top * (SIZE_T)dstPitch +
                              (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                const BYTE *wcSrc = ppdev->pjScreen + srcOff + (SIZE_T)(ULONG)rSrc.top * (SIZE_T)srcPitch +
                                    (SIZE_T)(ULONG)rSrc.left * (SIZE_T)dstBppBytes;
                for (y = 0; y < h; y++) {
                    igfx_copy_wc_row_ex(wcDst, wcSrc, rowBytes, ppdev->bHasSse41, TRUE);
                    wcDst += dstPitch;
                    wcSrc += srcPitch;
                }
            }
            igfx_sfence();
            if (dstIsScanout0 && pso) {
                ULONG shPitch = (ULONG)pso->lDelta;
                const BYTE *wcSrc = ppdev->pjScreen + dstOff + (SIZE_T)(ULONG)rDst.top * (SIZE_T)dstPitch +
                                    (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                BYTE *shDst = (BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)rDst.top * (SIZE_T)shPitch +
                              (SIZE_T)(ULONG)rDst.left * (SIZE_T)dstBppBytes;
                for (y = 0; y < h; y++) {
                    igfx_copy_wc_row_ex(shDst, wcSrc, rowBytes, ppdev->bHasSse41, FALSE);
                    wcSrc += dstPitch;
                    shDst += shPitch;
                }
                if (ppdev->bVirtualMode) {
                    igfx_present_virt_rect(ppdev, (const BYTE *)pso->pvScan0, shPitch,
                                           dstBpp, FALSE, &rDst);
                    igfx_sfence();
                }
                if (rDst.left == 0 && rDst.top == 0 &&
                    rDst.right == (LONG)ppdev->cxScreen &&
                    rDst.bottom == (LONG)ppdev->cyScreen) {
                    ppdev->bPrimaryDirtyFromLock = FALSE;
                }
            } else if (dstIsScanout0 && ppdev->bVirtualMode) {
                igfx_present_virt_rect(ppdev, ppdev->pjScreen + dstOff, dstPitch,
                                       dstBpp, TRUE, &rDst);
                igfx_sfence();
            }
        }

        if (pso) {
            EngUnlockSurface(pso);
        }
        lpBlt->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    return DDHAL_DRIVER_NOTHANDLED;
}

/* ---- Built-in DX7-class fixed-function Software Direct3D HAL ------------ */

static const GUID g_GuidGetDriverInfo2 = {
    0xF828169CUL, 0xA8E8U, 0x11D2U,
    { 0xA1U, 0xF2U, 0x00U, 0xA0U, 0xC9U, 0x83U, 0xEAU, 0xF6U }
};

/* GUID_D3DExtendedCaps: {7DE41F80-9D93-11D0-89AB-00A0C9054129} */
static const GUID g_GuidD3DExtendedCaps = {
    0x7DE41F80UL, 0x9D93U, 0x11D0U,
    { 0x89U, 0xABU, 0x00U, 0xA0U, 0xC9U, 0x05U, 0x41U, 0x29U }
};

/* GUID_D3DCallbacks3: {DDF41230-EC0A-11D0-A9B6-00AA00C0993E} */
static const GUID g_GuidD3DCallbacks3 = {
    0xDDF41230UL, 0xEC0AU, 0x11D0U,
    { 0xA9U, 0xB6U, 0x00U, 0xAAU, 0x00U, 0xC0U, 0x99U, 0x3EU }
};

/* GUID_D3DParseUnknownCommandCallback: {2E04FFA0-98E4-11D1-8CE1-00A0C90629A8} (dxg.sys verified) */
static const GUID g_GuidD3DParseUnknownCommandCallback = {
    0x2E04FFA0UL, 0x98E4U, 0x11D1U,
    { 0x8CU, 0xE1U, 0x00U, 0xA0U, 0xC9U, 0x06U, 0x29U, 0xA8U }
};

/* GUID_ZPixelFormats: {93869880-36CF-11D1-9B1B-00AA00BBB8AE} (dxg.sys verified) */
static const GUID g_GuidZPixelFormats = {
    0x93869880UL, 0x36CFU, 0x11D1U,
    { 0x9BU, 0x1BU, 0x00U, 0xAAU, 0x00U, 0xBBU, 0xB8U, 0xAEU }
};

/* GUID_Miscellaneous2Callbacks: {406B2F00-3E5A-11D1-B640-00AA00A1F96A} */
static const GUID g_GuidMisc2Callbacks = {
    0x406B2F00UL, 0x3E5AU, 0x11D1U,
    { 0xB6U, 0x40U, 0x00U, 0xAAU, 0x00U, 0xA1U, 0xF9U, 0x6AU }
};

static BOOLEAN igfx_guid_eq(const GUID *a, const GUID *b) {
    const BYTE *pa = (const BYTE *)a;
    const BYTE *pb = (const BYTE *)b;
    ULONG i;
    for (i = 0; i < sizeof(GUID); i++) {
        if (pa[i] != pb[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

static ULONG igfx_d3d_classify_pf(const DDPIXELFORMAT *pf, ULONG ddsCaps, ULONG *outZMask, ULONG *outBpp) {
    ULONG bpp = 0UL;
    if (outZMask) *outZMask = 0UL;
    if (!pf) return IGFX_PF_UNKNOWN;

    if ((ddsCaps & DDSCAPS_ZBUFFER) != 0UL || (pf->dwFlags & DDPF_ZBUFFER) != 0UL) {
        bpp = pf->dwZBufferBitDepth;
        if (outBpp) *outBpp = bpp;
        if (bpp == 16UL) {
            if (outZMask) *outZMask = 0x0000FFFFUL;
            return IGFX_PF_D16;
        }
        if (bpp == 32UL) {
            ULONG zm = (pf->dwGBitMask != 0UL) ? pf->dwGBitMask : 0x00FFFFFFUL;
            if (outZMask) *outZMask = zm;
            return (zm == 0xFFFFFFFFUL) ? IGFX_PF_D32 : IGFX_PF_D24X8;
        }
        return IGFX_PF_UNKNOWN;
    }

    bpp = pf->dwRGBBitCount;
    if (outBpp) *outBpp = bpp;
    if ((pf->dwFlags & DDPF_RGB) == 0UL) {
        return IGFX_PF_UNKNOWN;
    }
    if (bpp == 32UL) {
        return ((pf->dwFlags & DDPF_ALPHAPIXELS) != 0UL && pf->dwRGBAlphaBitMask != 0UL)
               ? IGFX_PF_A8R8G8B8 : IGFX_PF_X8R8G8B8;
    }
    if (bpp == 16UL) {
        if (pf->dwRBitMask == 0xF800UL && pf->dwGBitMask == 0x07E0UL && pf->dwBBitMask == 0x001FUL) {
            return IGFX_PF_R5G6B5;
        }
        if (pf->dwRBitMask == 0x0F00UL && pf->dwGBitMask == 0x00F0UL && pf->dwBBitMask == 0x000FUL) {
            return IGFX_PF_A4R4G4B4;
        }
        if (pf->dwRBitMask == 0x7C00UL && pf->dwGBitMask == 0x03E0UL && pf->dwBBitMask == 0x001FUL) {
            return ((pf->dwFlags & DDPF_ALPHAPIXELS) != 0UL && pf->dwRGBAlphaBitMask != 0UL)
                   ? IGFX_PF_A1R5G5B5 : IGFX_PF_X1R5G5B5;
        }
    }
    return IGFX_PF_UNKNOWN;
}

static BOOLEAN igfx_d3d_ensure_tables(IGFX_PDEV *ppdev) {
    if (!ppdev) return FALSE;
    if (!ppdev->d3dSurfs) {
        ppdev->d3dSurfs = (IGFX_D3D_SURF_ENTRY *)EngAllocMem(
            FL_ZERO_MEMORY, sizeof(IGFX_D3D_SURF_ENTRY) * IGFX_D3D_MAX_SURFS, IGFX2KD_TAG);
    }
    if (!ppdev->d3dCtxs) {
        ppdev->d3dCtxs = (IGFX_D3D_CTX *)EngAllocMem(
            FL_ZERO_MEMORY, sizeof(IGFX_D3D_CTX) * IGFX_D3D_MAX_CTXS, IGFX2KD_TAG);
    }
    return (ppdev->d3dSurfs && ppdev->d3dCtxs) ? TRUE : FALSE;
}

static VOID igfx_d3d_free_surf_entry(IGFX_D3D_SURF_ENTRY *e) {
    if (!e) return;
    if (e->pvTexCache) {
        EngFreeMem(e->pvTexCache);
        e->pvTexCache = NULL;
        e->cjTexCache = 0UL;
    }
    igfx_zero(e, sizeof(*e));
}

static VOID igfx_d3d_free_ctx_entry(IGFX_D3D_CTX *c) {
    if (!c) return;
    if (c->pvColorWork) {
        EngFreeMem(c->pvColorWork);
        c->pvColorWork = NULL;
        c->cjColorWork = 0UL;
    }
    if (c->pvZWork) {
        EngFreeMem(c->pvZWork);
        c->pvZWork = NULL;
        c->cjZWork = 0UL;
    }
    igfx_zero(c, sizeof(*c));
}

static VOID igfx_d3d_free_all(IGFX_PDEV *ppdev) {
    ULONG i;
    if (!ppdev) return;
    if (ppdev->d3dCtxs) {
        for (i = 0; i < IGFX_D3D_MAX_CTXS; i++) {
            if (ppdev->d3dCtxs[i].inUse) {
                igfx_d3d_free_ctx_entry(&ppdev->d3dCtxs[i]);
            }
        }
        EngFreeMem(ppdev->d3dCtxs);
        ppdev->d3dCtxs = NULL;
    }
    if (ppdev->d3dSurfs) {
        for (i = 0; i < IGFX_D3D_MAX_SURFS; i++) {
            if (ppdev->d3dSurfs[i].inUse) {
                igfx_d3d_free_surf_entry(&ppdev->d3dSurfs[i]);
            }
        }
        EngFreeMem(ppdev->d3dSurfs);
        ppdev->d3dSurfs = NULL;
    }
    ppdev->pfnParseUnknownCommand = NULL;
}

static VOID igfx_d3d_invalidate_fp(IGFX_PDEV *ppdev, FLATPTR fpVidMem, BOOLEAN isWrite) {
    ULONG i;
    if (!ppdev || !isWrite) return;
    if (ppdev->d3dSurfs) {
        for (i = 0; i < IGFX_D3D_MAX_SURFS; i++) {
            IGFX_D3D_SURF_ENTRY *e = &ppdev->d3dSurfs[i];
            if (e->inUse && !e->bIsSysMem && e->fpVidMem == fpVidMem) {
                e->bTexCacheDirty = TRUE;
            }
        }
    }
    if (ppdev->d3dCtxs) {
        for (i = 0; i < IGFX_D3D_MAX_CTXS; i++) {
            IGFX_D3D_CTX *c = &ppdev->d3dCtxs[i];
            if (!c->inUse) continue;
            if (!c->rtIsSysMem && c->rtFpVidMem == fpVidMem) {
                c->bColorWorkValid = FALSE;
            }
            if (!c->zIsSysMem && c->zFpVidMem == fpVidMem) {
                c->bZWorkValid = FALSE;
            }
        }
    }
}

static IGFX_D3D_SURF_ENTRY *igfx_d3d_find_surf(
    IGFX_PDEV *ppdev,
    PDD_DIRECTDRAW_LOCAL lpDDLcl,
    DWORD dwHandle)
{
    ULONG i;
    if (!ppdev || !ppdev->d3dSurfs || dwHandle == 0UL) {
        return NULL;
    }
    for (i = 0; i < IGFX_D3D_MAX_SURFS; i++) {
        IGFX_D3D_SURF_ENTRY *e = &ppdev->d3dSurfs[i];
        if (e->inUse && e->lpDDLcl == lpDDLcl && e->dwHandle == dwHandle) {
            return e;
        }
    }
    return NULL;
}

static VOID igfx_d3d_register_surf_one(
    IGFX_PDEV *ppdev,
    PDD_DIRECTDRAW_LOCAL lpDDLcl,
    PDD_SURFACE_LOCAL lpDDSLcl)
{
    PDD_SURFACE_GLOBAL gbl;
    DWORD handle;
    ULONG zMask = 0UL, bpp = 0UL, pf;
    BOOLEAN isSysMem;
    IGFX_D3D_SURF_ENTRY *slot = NULL;
    ULONG i;

    if (!ppdev || !lpDDSLcl || !lpDDSLcl->lpGbl || !lpDDSLcl->lpSurfMore) {
        return;
    }
    if (!igfx_d3d_ensure_tables(ppdev)) {
        return;
    }
    handle = lpDDSLcl->lpSurfMore->dwSurfaceHandle;
    if (handle == 0UL) {
        return;
    }
    gbl = lpDDSLcl->lpGbl;
    isSysMem = ((lpDDSLcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) != 0UL) ? TRUE : FALSE;

    slot = igfx_d3d_find_surf(ppdev, lpDDLcl, handle);
    if (!isSysMem && gbl->fpVidMem == 0 && (lpDDSLcl->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE) == 0UL) {
        if (slot) {
            igfx_d3d_free_surf_entry(slot);
        }
        return;
    }

    if (!slot) {
        for (i = 0; i < IGFX_D3D_MAX_SURFS; i++) {
            if (!ppdev->d3dSurfs[i].inUse) {
                slot = &ppdev->d3dSurfs[i];
                break;
            }
        }
    }
    if (!slot) {
        return;
    }

    if (slot->inUse && (slot->wWidth != gbl->wWidth || slot->wHeight != gbl->wHeight ||
                        slot->lPitch != gbl->lPitch || slot->fpVidMem != gbl->fpVidMem)) {
        igfx_d3d_free_surf_entry(slot);
    }

    if ((lpDDSLcl->dwFlags & DDRAWISURF_HASPIXELFORMAT) != 0UL ||
        gbl->ddpfSurface.dwSize == sizeof(DDPIXELFORMAT)) {
        pf = igfx_d3d_classify_pf(&gbl->ddpfSurface, lpDDSLcl->ddsCaps.dwCaps, &zMask, &bpp);
    } else {
        pf = (ppdev->ulBitCount == 32u) ? IGFX_PF_X8R8G8B8 :
             (ppdev->ulBitCount == 16u) ? IGFX_PF_R5G6B5 : IGFX_PF_UNKNOWN;
        bpp = ppdev->ulBitCount;
    }
    if (bpp == 0UL) {
        bpp = ppdev->ulBitCount;
        pf = (bpp == 32u) ? IGFX_PF_X8R8G8B8 : (bpp == 16u) ? IGFX_PF_R5G6B5 : IGFX_PF_UNKNOWN;
    }

    slot->inUse = TRUE;
    slot->lpDDLcl = lpDDLcl;
    slot->dwHandle = handle;
    slot->fpVidMem = gbl->fpVidMem;
    slot->lPitch = gbl->lPitch;
    slot->wWidth = gbl->wWidth;
    slot->wHeight = gbl->wHeight;
    slot->bpp = bpp;
    slot->pf = pf;
    slot->zBitMask = zMask;
    slot->ddsCaps = lpDDSLcl->ddsCaps.dwCaps;
    slot->bIsSysMem = isSysMem;
    slot->bTexCacheDirty = TRUE;
}

static VOID igfx_d3d_register_surf_tree(
    IGFX_PDEV *ppdev,
    PDD_DIRECTDRAW_LOCAL lpDDLcl,
    PDD_SURFACE_LOCAL lpDDSLcl,
    ULONG depth)
{
    PDD_ATTACHLIST al;
    ULONG guard = 0UL;
    if (!lpDDSLcl || depth > 8UL) {
        return;
    }
    igfx_d3d_register_surf_one(ppdev, lpDDLcl, lpDDSLcl);
    al = lpDDSLcl->lpAttachList;
    while (al && guard < 32UL) {
        if (al->lpAttached && al->lpAttached != lpDDSLcl) {
            igfx_d3d_register_surf_tree(ppdev, lpDDLcl, al->lpAttached, depth + 1UL);
        }
        al = al->lpLink;
        guard++;
    }
}

static BOOLEAN igfx_d3d_vram_range_ok(const IGFX_PDEV *ppdev, FLATPTR fpVidMem, LONG lPitch, ULONG h, ULONG w, ULONG bpp) {
    ULONGLONG pitch, rowBytes, total;
    if (!ppdev || !ppdev->pjScreen || lPitch <= 0 || h == 0UL || w == 0UL || (bpp != 16UL && bpp != 32UL)) {
        return FALSE;
    }
    pitch = (ULONGLONG)(ULONG)lPitch;
    rowBytes = (ULONGLONG)w * (ULONGLONG)(bpp >> 3);
    if (rowBytes > pitch) {
        return FALSE;
    }
    if ((ULONGLONG)fpVidMem >= (ULONGLONG)ppdev->cjFrameBuffer) {
        return FALSE;
    }
    total = (ULONGLONG)fpVidMem + (ULONGLONG)(h - 1UL) * pitch + rowBytes;
    return (total <= (ULONGLONG)ppdev->cjFrameBuffer) ? TRUE : FALSE;
}

static BOOLEAN igfx_d3d_ensure_ctx_color(IGFX_PDEV *ppdev, IGFX_D3D_CTX *ctx) {
    ULONG needBytes, y, rowBytes;
    if (!ppdev || !ctx || ctx->rtW == 0UL || ctx->rtH == 0UL || ctx->rtPitch == 0UL) {
        return FALSE;
    }
    needBytes = ctx->rtPitch * ctx->rtH;
    if (needBytes == 0UL || needBytes > 0x02000000UL) {
        return FALSE;
    }
    if (!ctx->pvColorWork || ctx->cjColorWork < needBytes) {
        if (ctx->pvColorWork) {
            EngFreeMem(ctx->pvColorWork);
            ctx->pvColorWork = NULL;
            ctx->cjColorWork = 0UL;
        }
        ctx->pvColorWork = (PBYTE)EngAllocMem(FL_ZERO_MEMORY, needBytes, IGFX2KD_TAG);
        if (!ctx->pvColorWork) {
            return FALSE;
        }
        ctx->cjColorWork = needBytes;
        ctx->bColorWorkValid = FALSE;
    }
    if (!ctx->bColorWorkValid) {
        rowBytes = ctx->rtW * (ctx->rtBpp >> 3);
        if (rowBytes > ctx->rtPitch) {
            return FALSE;
        }
        if (ctx->rtIsSysMem && ctx->rtFpVidMem != 0) {
            const BYTE *s = (const BYTE *)(ULONG_PTR)ctx->rtFpVidMem;
            BYTE *d = ctx->pvColorWork;
            for (y = 0; y < ctx->rtH; y++) {
                igfx_copy_ram_bytes_row(d, s, rowBytes);
                s += ctx->rtPitch;
                d += ctx->rtPitch;
            }
            ctx->bColorWorkValid = TRUE;
        } else if (!ctx->rtIsSysMem &&
                   igfx_d3d_vram_range_ok(ppdev, ctx->rtFpVidMem, (LONG)ctx->rtPitch, ctx->rtH, ctx->rtW, ctx->rtBpp)) {
            if (ctx->rtFpVidMem == ppdev->virtPrimaryOff && ppdev->bShadowActive &&
                ppdev->hsurfEng && !ppdev->bPrimaryDirtyFromLock &&
                ctx->rtW == ppdev->cxScreen && ctx->rtH == ppdev->cyScreen &&
                ctx->rtBpp == ppdev->ulBitCount) {
                SURFOBJ *pso = EngLockSurface(ppdev->hsurfEng);
                if (pso && pso->pvScan0 && pso->lDelta > 0) {
                    const BYTE *s = (const BYTE *)pso->pvScan0;
                    BYTE *d = ctx->pvColorWork;
                    ULONG sp = (ULONG)pso->lDelta;
                    for (y = 0; y < ctx->rtH; y++) {
                        igfx_copy_ram_bytes_row(d, s, rowBytes);
                        s += sp;
                        d += ctx->rtPitch;
                    }
                    ctx->bColorWorkValid = TRUE;
                    EngUnlockSurface(pso);
                    return TRUE;
                }
                if (pso) EngUnlockSurface(pso);
            }
            {
                const BYTE *wcSrc = ppdev->pjScreen + (ULONG)ctx->rtFpVidMem;
                BYTE *d = ctx->pvColorWork;
                for (y = 0; y < ctx->rtH; y++) {
                    igfx_copy_wc_row_ex(d, wcSrc, rowBytes, ppdev->bHasSse41, FALSE);
                    wcSrc += ctx->rtPitch;
                    d += ctx->rtPitch;
                }
                ctx->bColorWorkValid = TRUE;
            }
        }
    }
    return TRUE;
}

static BOOLEAN igfx_d3d_ensure_ctx_z(IGFX_PDEV *ppdev, IGFX_D3D_CTX *ctx) {
    ULONG needBytes;
    if (!ppdev || !ctx || ctx->hZBuffer == 0UL || ctx->zW == 0UL || ctx->zH == 0UL || ctx->zPitch == 0UL) {
        return FALSE;
    }
    needBytes = ctx->zPitch * ctx->zH;
    if (needBytes == 0UL || needBytes > 0x02000000UL) {
        return FALSE;
    }
    if (!ctx->pvZWork || ctx->cjZWork < needBytes) {
        if (ctx->pvZWork) {
            EngFreeMem(ctx->pvZWork);
            ctx->pvZWork = NULL;
            ctx->cjZWork = 0UL;
        }
        ctx->pvZWork = (PBYTE)EngAllocMem(FL_ZERO_MEMORY, needBytes, IGFX2KD_TAG);
        if (!ctx->pvZWork) {
            return FALSE;
        }
        ctx->cjZWork = needBytes;
        ctx->bZWorkValid = TRUE;
    }
    return TRUE;
}

static VOID igfx_d3d_flush_ctx_dirty(IGFX_PDEV *ppdev, IGFX_D3D_CTX *ctx) {
    RECTL r;
    ULONG Bpp, xByteOff, xByteEnd, dwords;
    LONG y;

    if (!ppdev || !ctx || !ctx->pvColorWork || !ctx->state.dirtyValid) {
        return;
    }
    r.left   = ctx->state.dirtyL;
    r.top    = ctx->state.dirtyT;
    r.right  = ctx->state.dirtyR;
    r.bottom = ctx->state.dirtyB;
    igfx_d3d_dirty_reset(&ctx->state);

    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > (LONG)ctx->rtW) r.right = (LONG)ctx->rtW;
    if (r.bottom > (LONG)ctx->rtH) r.bottom = (LONG)ctx->rtH;
    if (r.left >= r.right || r.top >= r.bottom) {
        return;
    }

    Bpp = ctx->rtBpp >> 3;
    if (Bpp != 2UL && Bpp != 4UL) {
        return;
    }

    if (ctx->rtIsSysMem && ctx->rtFpVidMem != 0) {
        ULONG rowBytes = (ULONG)(r.right - r.left) * Bpp;
        const BYTE *s = ctx->pvColorWork + (SIZE_T)(ULONG)r.top * (SIZE_T)ctx->rtPitch + (SIZE_T)(ULONG)r.left * Bpp;
        BYTE *d = (BYTE *)(ULONG_PTR)ctx->rtFpVidMem + (SIZE_T)(ULONG)r.top * (SIZE_T)ctx->rtPitch + (SIZE_T)(ULONG)r.left * Bpp;
        for (y = r.top; y < r.bottom; y++) {
            igfx_copy_ram_bytes_row(d, s, rowBytes);
            s += ctx->rtPitch;
            d += ctx->rtPitch;
        }
        return;
    }

    if (!igfx_d3d_vram_range_ok(ppdev, ctx->rtFpVidMem, (LONG)ctx->rtPitch, ctx->rtH, ctx->rtW, ctx->rtBpp)) {
        return;
    }
    xByteOff = ((ULONG)r.left * Bpp) & ~3UL;
    xByteEnd = (((ULONG)r.right * Bpp) + 3UL) & ~3UL;
    if (xByteEnd > ctx->rtPitch) xByteEnd = ctx->rtPitch;
    if (xByteEnd <= xByteOff) {
        return;
    }
    dwords = (xByteEnd - xByteOff) >> 2;
    {
        const BYTE *s = ctx->pvColorWork + (SIZE_T)(ULONG)r.top * (SIZE_T)ctx->rtPitch + xByteOff;
        BYTE *d = ppdev->pjScreen + (ULONG)ctx->rtFpVidMem + (SIZE_T)(ULONG)r.top * (SIZE_T)ctx->rtPitch + xByteOff;
        for (y = r.top; y < r.bottom; y++) {
            igfx_copy_wc_row(d, s, dwords);
            s += ctx->rtPitch;
            d += ctx->rtPitch;
        }
        igfx_sfence();
    }

    if (ctx->rtFpVidMem == ppdev->virtPrimaryOff) {
        if (ppdev->bVirtualMode) {
            igfx_present_virt_rect(ppdev, ctx->pvColorWork, ctx->rtPitch, ctx->rtBpp, FALSE, &r);
            igfx_sfence();
        }
        if (ppdev->bShadowActive && ppdev->hsurfEng &&
            ctx->rtW == ppdev->cxScreen && ctx->rtH == ppdev->cyScreen &&
            ctx->rtBpp == ppdev->ulBitCount) {
            SURFOBJ *pso = EngLockSurface(ppdev->hsurfEng);
            if (pso && pso->pvScan0 && pso->lDelta > 0) {
                ULONG sp = (ULONG)pso->lDelta;
                ULONG rowBytes = (ULONG)(r.right - r.left) * Bpp;
                const BYTE *s = ctx->pvColorWork + (SIZE_T)(ULONG)r.top * (SIZE_T)ctx->rtPitch + (SIZE_T)(ULONG)r.left * Bpp;
                BYTE *d = (BYTE *)pso->pvScan0 + (SIZE_T)(ULONG)r.top * (SIZE_T)sp + (SIZE_T)(ULONG)r.left * Bpp;
                for (y = r.top; y < r.bottom; y++) {
                    igfx_copy_ram_bytes_row(d, s, rowBytes);
                    s += ctx->rtPitch;
                    d += sp;
                }
                ppdev->bPrimaryDirtyFromLock = FALSE;
            }
            if (pso) EngUnlockSurface(pso);
        }
    }
}

typedef struct _IGFX_D3D_HOST_CTX {
    IGFX_PDEV    *ppdev;
    IGFX_D3D_CTX *ctx;
} IGFX_D3D_HOST_CTX;

static int igfx_d3d_host_resolve_surf(void *user, uint32_t handle, IGFX_D3D_SURF_DESC *out) {
    IGFX_D3D_HOST_CTX *hc = (IGFX_D3D_HOST_CTX *)user;
    IGFX_D3D_SURF_ENTRY *e;
    if (!hc || !hc->ppdev || !hc->ctx || !out || handle == 0U) {
        return 0;
    }
    if (handle == hc->ctx->hRenderTarget && hc->ctx->pvColorWork) {
        out->pvBits = hc->ctx->pvColorWork;
        out->width = hc->ctx->rtW;
        out->height = hc->ctx->rtH;
        out->pitch = hc->ctx->rtPitch;
        out->bpp = hc->ctx->rtBpp;
        out->pf = hc->ctx->rtPf;
        out->zBitMask = 0U;
        return 1;
    }
    if (handle == hc->ctx->hZBuffer && hc->ctx->pvZWork) {
        out->pvBits = hc->ctx->pvZWork;
        out->width = hc->ctx->zW;
        out->height = hc->ctx->zH;
        out->pitch = hc->ctx->zPitch;
        out->bpp = hc->ctx->zBpp;
        out->pf = hc->ctx->zPf;
        out->zBitMask = hc->ctx->zBitMask;
        return 1;
    }
    e = igfx_d3d_find_surf(hc->ppdev, hc->ctx->lpDDLcl, handle);
    if (!e || e->wWidth == 0UL || e->wHeight == 0UL || e->lPitch <= 0 || e->pf == IGFX_PF_UNKNOWN) {
        return 0;
    }
    if (e->bIsSysMem) {
        if (e->fpVidMem == 0) return 0;
        out->pvBits = (uint8_t *)(ULONG_PTR)e->fpVidMem;
    } else {
        ULONG pitch = (ULONG)e->lPitch;
        ULONG needBytes = pitch * e->wHeight;
        if (!igfx_d3d_vram_range_ok(hc->ppdev, e->fpVidMem, e->lPitch, e->wHeight, e->wWidth, e->bpp)) {
            return 0;
        }
        if (needBytes == 0UL || needBytes > 0x01000000UL) {
            return 0;
        }
        if (!e->pvTexCache || e->cjTexCache < needBytes) {
            if (e->pvTexCache) {
                EngFreeMem(e->pvTexCache);
                e->pvTexCache = NULL;
                e->cjTexCache = 0UL;
            }
            e->pvTexCache = (PBYTE)EngAllocMem(FL_ZERO_MEMORY, needBytes, IGFX2KD_TAG);
            if (!e->pvTexCache) {
                return 0;
            }
            e->cjTexCache = needBytes;
            e->bTexCacheDirty = TRUE;
        }
        if (e->bTexCacheDirty) {
            ULONG y;
            ULONG rowBytes = e->wWidth * (e->bpp >> 3);
            const BYTE *wcSrc = hc->ppdev->pjScreen + (ULONG)e->fpVidMem;
            BYTE *dst = e->pvTexCache;
            for (y = 0; y < e->wHeight; y++) {
                igfx_copy_wc_row_ex(dst, wcSrc, rowBytes, hc->ppdev->bHasSse41, FALSE);
                wcSrc += pitch;
                dst += pitch;
            }
            e->bTexCacheDirty = FALSE;
        }
        out->pvBits = e->pvTexCache;
    }
    out->width = e->wWidth;
    out->height = e->wHeight;
    out->pitch = (uint32_t)e->lPitch;
    out->bpp = e->bpp;
    out->pf = e->pf;
    out->zBitMask = e->zBitMask;
    return 1;
}

static int igfx_d3d_host_set_rt(void *user, uint32_t hRT, uint32_t hZ) {
    IGFX_D3D_HOST_CTX *hc = (IGFX_D3D_HOST_CTX *)user;
    IGFX_D3D_SURF_ENTRY *rtE, *zE;
    if (!hc || !hc->ppdev || !hc->ctx) return 0;

    igfx_d3d_flush_ctx_dirty(hc->ppdev, hc->ctx);

    if (hRT != 0U) {
        rtE = igfx_d3d_find_surf(hc->ppdev, hc->ctx->lpDDLcl, hRT);
        if (rtE && rtE->lPitch > 0) {
            if (rtE->fpVidMem != hc->ctx->rtFpVidMem || rtE->wWidth != hc->ctx->rtW || rtE->wHeight != hc->ctx->rtH) {
                hc->ctx->bColorWorkValid = FALSE;
            }
            hc->ctx->hRenderTarget = hRT;
            hc->ctx->rtFpVidMem = rtE->fpVidMem;
            hc->ctx->rtW = rtE->wWidth;
            hc->ctx->rtH = rtE->wHeight;
            hc->ctx->rtPitch = (ULONG)rtE->lPitch;
            hc->ctx->rtBpp = rtE->bpp;
            hc->ctx->rtPf = rtE->pf;
            hc->ctx->rtIsSysMem = rtE->bIsSysMem;
            igfx_d3d_ensure_ctx_color(hc->ppdev, hc->ctx);
        }
    }
    if (hZ != 0U) {
        zE = igfx_d3d_find_surf(hc->ppdev, hc->ctx->lpDDLcl, hZ);
        if (zE && zE->lPitch > 0) {
            hc->ctx->hZBuffer = hZ;
            hc->ctx->zFpVidMem = zE->fpVidMem;
            hc->ctx->zW = zE->wWidth;
            hc->ctx->zH = zE->wHeight;
            hc->ctx->zPitch = (ULONG)zE->lPitch;
            hc->ctx->zBpp = zE->bpp;
            hc->ctx->zPf = zE->pf;
            hc->ctx->zBitMask = zE->zBitMask;
            hc->ctx->zIsSysMem = zE->bIsSysMem;
            igfx_d3d_ensure_ctx_z(hc->ppdev, hc->ctx);
        }
    } else {
        hc->ctx->hZBuffer = 0UL;
    }
    return 1;
}

static int igfx_d3d_host_tex_blt(
    void *user,
    uint32_t hDst,
    uint32_t hSrc,
    int32_t dstX,
    int32_t dstY,
    int32_t srcL,
    int32_t srcT,
    int32_t srcR,
    int32_t srcB)
{
    IGFX_D3D_HOST_CTX *hc = (IGFX_D3D_HOST_CTX *)user;
    IGFX_D3D_SURF_ENTRY *dstE, *srcE;
    ULONG w, h, Bpp, rowBytes, y;

    if (!hc || !hc->ppdev || !hc->ctx) return 0;
    dstE = igfx_d3d_find_surf(hc->ppdev, hc->ctx->lpDDLcl, hDst);
    srcE = igfx_d3d_find_surf(hc->ppdev, hc->ctx->lpDDLcl, hSrc);
    if (!dstE || !srcE || dstE->bpp != srcE->bpp || dstE->lPitch <= 0 || srcE->lPitch <= 0) {
        return 0;
    }
    if (srcL < 0 || srcT < 0 || srcR <= srcL || srcB <= srcT || dstX < 0 || dstY < 0) {
        return 0;
    }
    w = (ULONG)(srcR - srcL);
    h = (ULONG)(srcB - srcT);
    if ((ULONG)srcR > srcE->wWidth || (ULONG)srcB > srcE->wHeight ||
        (ULONG)dstX + w > dstE->wWidth || (ULONG)dstY + h > dstE->wHeight) {
        return 0;
    }
    Bpp = dstE->bpp >> 3;
    rowBytes = w * Bpp;
    {
        const BYTE *sBase = srcE->bIsSysMem ? (const BYTE *)(ULONG_PTR)srcE->fpVidMem
                                            : (hc->ppdev->pjScreen + (ULONG)srcE->fpVidMem);
        BYTE *dBase = dstE->bIsSysMem ? (BYTE *)(ULONG_PTR)dstE->fpVidMem
                                      : (hc->ppdev->pjScreen + (ULONG)dstE->fpVidMem);
        if (!srcE->bIsSysMem && !igfx_d3d_vram_range_ok(hc->ppdev, srcE->fpVidMem, srcE->lPitch, srcE->wHeight, srcE->wWidth, srcE->bpp)) {
            return 0;
        }
        if (!dstE->bIsSysMem && !igfx_d3d_vram_range_ok(hc->ppdev, dstE->fpVidMem, dstE->lPitch, dstE->wHeight, dstE->wWidth, dstE->bpp)) {
            return 0;
        }
        if (sBase == NULL || dBase == NULL) {
            return 0;
        }
        sBase += (SIZE_T)(ULONG)srcT * (SIZE_T)(ULONG)srcE->lPitch + (SIZE_T)(ULONG)srcL * Bpp;
        dBase += (SIZE_T)(ULONG)dstY * (SIZE_T)(ULONG)dstE->lPitch + (SIZE_T)(ULONG)dstX * Bpp;
        for (y = 0; y < h; y++) {
            if (dstE->bIsSysMem && srcE->bIsSysMem) {
                igfx_copy_ram_bytes_row(dBase, sBase, rowBytes);
            } else if (!dstE->bIsSysMem && srcE->bIsSysMem) {
                igfx_copy_wc_bytes_row(dBase, sBase, rowBytes);
            } else if (dstE->bIsSysMem && !srcE->bIsSysMem) {
                igfx_copy_wc_row_ex(dBase, sBase, rowBytes, hc->ppdev->bHasSse41, FALSE);
            } else {
                igfx_copy_wc_row_ex(dBase, sBase, rowBytes, hc->ppdev->bHasSse41, TRUE);
            }
            sBase += (ULONG)srcE->lPitch;
            dBase += (ULONG)dstE->lPitch;
        }
        if (!dstE->bIsSysMem) {
            igfx_sfence();
            igfx_d3d_invalidate_fp(hc->ppdev, dstE->fpVidMem, TRUE);
        }
    }
    return 1;
}

static int32_t igfx_d3d_host_parse_unknown(void *user, void *lpCmd, void **lplpRetCmd) {
    IGFX_D3D_HOST_CTX *hc = (IGFX_D3D_HOST_CTX *)user;
    if (!hc || !hc->ppdev || !hc->ppdev->pfnParseUnknownCommand) {
        return (int32_t)D3DERR_COMMAND_UNPARSED;
    }
    return (int32_t)hc->ppdev->pfnParseUnknownCommand(lpCmd, lplpRetCmd);
}

/* ---- DirectDraw Misc2 & D3D7 callbacks ---------------------------------- */

static DWORD APIENTRY Igfx2kdDdCreateSurfaceEx(PDD_CREATESURFACEEXDATA lpData) {
    IGFX_PDEV *ppdev;
    if (!lpData || !lpData->lpDDLcl || !lpData->lpDDLcl->lpGbl) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    ppdev = (IGFX_PDEV *)lpData->lpDDLcl->lpGbl->dhpdev;
    if (!ppdev || !lpData->lpDDSLcl) {
        lpData->ddRVal = DDERR_GENERIC;
        return DDHAL_DRIVER_HANDLED;
    }
    igfx_d3d_register_surf_tree(ppdev, lpData->lpDDLcl, lpData->lpDDSLcl, 0UL);
    lpData->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY Igfx2kdDdDestroySurface(PDD_DESTROYSURFACEDATA lpData) {
    IGFX_PDEV *ppdev;
    PDD_SURFACE_LOCAL surf;
    ULONG i;

    if (!lpData || !lpData->lpDD || !lpData->lpDDSurface) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    ppdev = (IGFX_PDEV *)lpData->lpDD->dhpdev;
    surf = lpData->lpDDSurface;
    if (ppdev && ppdev->d3dSurfs && surf->lpSurfMore) {
        DWORD h = surf->lpSurfMore->dwSurfaceHandle;
        for (i = 0; i < IGFX_D3D_MAX_SURFS; i++) {
            IGFX_D3D_SURF_ENTRY *e = &ppdev->d3dSurfs[i];
            if (e->inUse && e->dwHandle == h) {
                igfx_d3d_free_surf_entry(e);
            }
        }
    }
    /* Return NOTHANDLED so dxg.sys finishes releasing the VRAM heap block */
    return DDHAL_DRIVER_NOTHANDLED;
}

static DWORD APIENTRY Igfx2kdDdDestroyDDLocal(PDD_DESTROYDDLOCALDATA lpData) {
    IGFX_PDEV *ppdev;
    ULONG i;

    if (!lpData || !lpData->pDDLcl || !lpData->pDDLcl->lpGbl) {
        return DDHAL_DRIVER_HANDLED;
    }
    ppdev = (IGFX_PDEV *)lpData->pDDLcl->lpGbl->dhpdev;
    if (ppdev) {
        if (ppdev->d3dCtxs) {
            for (i = 0; i < IGFX_D3D_MAX_CTXS; i++) {
                if (ppdev->d3dCtxs[i].inUse && ppdev->d3dCtxs[i].lpDDLcl == lpData->pDDLcl) {
                    igfx_d3d_free_ctx_entry(&ppdev->d3dCtxs[i]);
                }
            }
        }
        if (ppdev->d3dSurfs) {
            for (i = 0; i < IGFX_D3D_MAX_SURFS; i++) {
                if (ppdev->d3dSurfs[i].inUse && ppdev->d3dSurfs[i].lpDDLcl == lpData->pDDLcl) {
                    igfx_d3d_free_surf_entry(&ppdev->d3dSurfs[i]);
                }
            }
        }
    }
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY Igfx2kdDdGetDriverState(PDD_GETDRIVERSTATEDATA lpData) {
    if (lpData) {
        lpData->ddRVal = DDERR_UNSUPPORTED;
    }
    return DDHAL_DRIVER_NOTHANDLED;
}

static DWORD APIENTRY Igfx2kdD3dContextCreate(LPD3DNTHAL_CONTEXTCREATEDATA pcc) {
    IGFX_PDEV *ppdev;
    IGFX_D3D_CTX *ctx = NULL;
    PDD_SURFACE_LOCAL rtLcl, zLcl;
    ULONG i;
    ULONG zMask = 0UL, zBpp = 0UL;

    if (!pcc || !pcc->lpDDLcl || !pcc->lpDDLcl->lpGbl) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    ppdev = (IGFX_PDEV *)pcc->lpDDLcl->lpGbl->dhpdev;
    if (!ppdev || !ppdev->pjScreen || !igfx_d3d_ensure_tables(ppdev)) {
        pcc->ddrval = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }

    for (i = 0; i < IGFX_D3D_MAX_CTXS; i++) {
        if (!ppdev->d3dCtxs[i].inUse) {
            ctx = &ppdev->d3dCtxs[i];
            break;
        }
    }
    if (!ctx) {
        pcc->ddrval = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }

    igfx_zero(ctx, sizeof(*ctx));
    ctx->inUse = TRUE;
    ctx->lpDDLcl = pcc->lpDDLcl;
    g_IgfxActivePdev = ppdev;

    rtLcl = pcc->lpDDSLcl;
    if (rtLcl && rtLcl->lpGbl) {
        igfx_d3d_register_surf_one(ppdev, pcc->lpDDLcl, rtLcl);
        ctx->hRenderTarget = rtLcl->lpSurfMore ? rtLcl->lpSurfMore->dwSurfaceHandle : 0UL;
        ctx->rtFpVidMem = rtLcl->lpGbl->fpVidMem;
        ctx->rtW = rtLcl->lpGbl->wWidth;
        ctx->rtH = rtLcl->lpGbl->wHeight;
        ctx->rtPitch = (rtLcl->lpGbl->lPitch > 0) ? (ULONG)rtLcl->lpGbl->lPitch : 0UL;
        ctx->rtIsSysMem = ((rtLcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) != 0UL) ? TRUE : FALSE;
        ctx->rtPf = igfx_d3d_classify_pf(&rtLcl->lpGbl->ddpfSurface, rtLcl->ddsCaps.dwCaps, NULL, &ctx->rtBpp);
        if (ctx->rtBpp == 0UL || ctx->rtPf == IGFX_PF_UNKNOWN) {
            ctx->rtBpp = ppdev->ulBitCount;
            ctx->rtPf = (ppdev->ulBitCount == 32u) ? IGFX_PF_X8R8G8B8 : IGFX_PF_R5G6B5;
        }
    }

    zLcl = pcc->lpDDSZLcl;
    if (zLcl && zLcl->lpGbl) {
        igfx_d3d_register_surf_one(ppdev, pcc->lpDDLcl, zLcl);
        ctx->hZBuffer = zLcl->lpSurfMore ? zLcl->lpSurfMore->dwSurfaceHandle : 0UL;
        ctx->zFpVidMem = zLcl->lpGbl->fpVidMem;
        ctx->zW = zLcl->lpGbl->wWidth;
        ctx->zH = zLcl->lpGbl->wHeight;
        ctx->zPitch = (zLcl->lpGbl->lPitch > 0) ? (ULONG)zLcl->lpGbl->lPitch : 0UL;
        ctx->zIsSysMem = ((zLcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) != 0UL) ? TRUE : FALSE;
        ctx->zPf = igfx_d3d_classify_pf(&zLcl->lpGbl->ddpfSurface, zLcl->ddsCaps.dwCaps | DDSCAPS_ZBUFFER, &zMask, &zBpp);
        ctx->zBpp = zBpp;
        ctx->zBitMask = zMask;
    }

    igfx_d3d_state_init(&ctx->state, ctx->rtW, ctx->rtH, (ctx->hZBuffer != 0UL));

    pcc->dwhContext = (ULONG_PTR)((ULONG)(ctx - ppdev->d3dCtxs) + 1UL);
    pcc->ddrval = D3D_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY Igfx2kdD3dContextDestroy(LPD3DNTHAL_CONTEXTDESTROYDATA pcd) {
    IGFX_PDEV *ppdev;
    ULONG ctxIdx;
    if (!pcd) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    ppdev = g_IgfxActivePdev;
    ctxIdx = (ULONG)pcd->dwhContext;
    if (ppdev && ppdev->d3dCtxs && ctxIdx >= 1UL && ctxIdx <= IGFX_D3D_MAX_CTXS) {
        IGFX_D3D_CTX *ctx = &ppdev->d3dCtxs[ctxIdx - 1UL];
        if (ctx->inUse) {
            igfx_d3d_free_ctx_entry(ctx);
        }
    }
    pcd->ddrval = D3D_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY Igfx2kdD3dValidateTextureStageState(LPD3DNTHAL_VALIDATETEXTURESTAGESTATEDATA pvts) {
    if (!pvts) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    pvts->dwNumPasses = 1UL;
    pvts->ddrval = D3D_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY Igfx2kdD3dDrawPrimitives2(LPD3DNTHAL_DRAWPRIMITIVES2DATA pdp2) {
    IGFX_PDEV *ppdev;
    IGFX_D3D_CTX *ctx;
    ULONG ctxIdx;
    const BYTE *cmdBuf = NULL;
    const BYTE *vtxBuf = NULL;
    ULONG vtxStride = 0UL;
    ULONG vtxBufBytes = 0UL;
    ULONGLONG vtxBytes64 = 0ULL;
    IGFX_D3D_SURF_DESC rtDesc, zDesc;
    IGFX_D3D_HOST_CTX hc;
    IGFX_D3D_HOST_OPS ops;
    uint32_t errOff = 0U;
    int32_t hr;

    if (!pdp2 || !pdp2->lpDDCommands || !pdp2->lpDDCommands->lpGbl) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    /* Recover IGFX_PDEV via lpDDCommands — wait: DD_SURFACE_GLOBAL doesn't store dhpdev,
     * so cache active ppdev pointer when ContextCreate/DrawPrimitives2 run?
     * Even better: store ppdev in the low/high bits or search global list of active PDEVs. */
    ppdev = g_IgfxActivePdev;
    if (!ppdev || !ppdev->d3dCtxs || !ppdev->pjScreen) {
        pdp2->ddrval = DDERR_GENERIC;
        return DDHAL_DRIVER_HANDLED;
    }
    ctxIdx = (ULONG)pdp2->dwhContext;
    if (ctxIdx == 0UL || ctxIdx > IGFX_D3D_MAX_CTXS) {
        pdp2->ddrval = D3DERR_INVALIDCALL;
        return DDHAL_DRIVER_HANDLED;
    }
    ctx = &ppdev->d3dCtxs[ctxIdx - 1UL];
    if (!ctx->inUse) {
        pdp2->ddrval = D3DERR_INVALIDCALL;
        return DDHAL_DRIVER_HANDLED;
    }

    if (pdp2->dwCommandLength == 0UL) {
        pdp2->dwErrorOffset = 0UL;
        pdp2->ddrval = D3D_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    /* Resolve command buffer */
    {
        PDD_SURFACE_LOCAL cmdLcl = pdp2->lpDDCommands;
        PDD_SURFACE_GLOBAL cmdGbl = cmdLcl->lpGbl;
        if (((pdp2->dwFlags & D3DHALDP2_VIDMEMCOMMANDBUF) != 0UL) &&
            ((cmdLcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) == 0UL)) {
            ULONGLONG endOff = (ULONGLONG)cmdGbl->fpVidMem + (ULONGLONG)pdp2->dwCommandOffset + (ULONGLONG)pdp2->dwCommandLength;
            if (endOff > (ULONGLONG)ppdev->cjFrameBuffer) {
                pdp2->ddrval = D3DERR_INVALIDCALL;
                return DDHAL_DRIVER_HANDLED;
            }
            cmdBuf = ppdev->pjScreen + (ULONG)cmdGbl->fpVidMem + pdp2->dwCommandOffset;
        } else {
            if (cmdGbl->fpVidMem == 0) {
                pdp2->ddrval = D3DERR_INVALIDCALL;
                return DDHAL_DRIVER_HANDLED;
            }
            cmdBuf = (const BYTE *)(ULONG_PTR)cmdGbl->fpVidMem + pdp2->dwCommandOffset;
        }
    }

    /* Resolve vertex buffer (pdp2->dwVertexLength is vertex count, not bytes) */
    vtxStride = igfx_d3d_fvf_stride(pdp2->dwVertexType);
    vtxBytes64 = (ULONGLONG)pdp2->dwVertexLength * (ULONGLONG)vtxStride;
    if (vtxStride > 0UL && pdp2->dwVertexLength > 0UL && vtxBytes64 <= 0x10000000ULL) {
        if ((pdp2->dwFlags & D3DHALDP2_USERMEMVERTICES) != 0UL) {
            if (pdp2->lpVertices != NULL) {
                vtxBuf = (const BYTE *)pdp2->lpVertices + pdp2->dwVertexOffset;
                vtxBufBytes = (ULONG)vtxBytes64;
            }
        } else if (pdp2->lpDDVertex && pdp2->lpDDVertex->lpGbl) {
            PDD_SURFACE_LOCAL vLcl = pdp2->lpDDVertex;
            PDD_SURFACE_GLOBAL vGbl = vLcl->lpGbl;
            if (((pdp2->dwFlags & D3DHALDP2_VIDMEMVERTEXBUF) != 0UL) &&
                ((vLcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) == 0UL)) {
                ULONGLONG endOff = (ULONGLONG)vGbl->fpVidMem + (ULONGLONG)pdp2->dwVertexOffset + vtxBytes64;
                if (endOff <= (ULONGLONG)ppdev->cjFrameBuffer) {
                    vtxBuf = ppdev->pjScreen + (ULONG)vGbl->fpVidMem + pdp2->dwVertexOffset;
                    vtxBufBytes = (ULONG)vtxBytes64;
                }
            } else {
                if (vGbl->fpVidMem != 0) {
                    vtxBuf = (const BYTE *)(ULONG_PTR)vGbl->fpVidMem + pdp2->dwVertexOffset;
                    vtxBufBytes = (ULONG)vtxBytes64;
                }
            }
        }
    }

    /* Ensure WB RAM render target & Z-buffer working surfaces */
    igfx_zero(&rtDesc, sizeof(rtDesc));
    if (igfx_d3d_ensure_ctx_color(ppdev, ctx)) {
        rtDesc.pvBits = ctx->pvColorWork;
        rtDesc.width = ctx->rtW;
        rtDesc.height = ctx->rtH;
        rtDesc.pitch = ctx->rtPitch;
        rtDesc.bpp = ctx->rtBpp;
        rtDesc.pf = ctx->rtPf;
    }
    igfx_zero(&zDesc, sizeof(zDesc));
    if (ctx->hZBuffer != 0UL && igfx_d3d_ensure_ctx_z(ppdev, ctx)) {
        zDesc.pvBits = ctx->pvZWork;
        zDesc.width = ctx->zW;
        zDesc.height = ctx->zH;
        zDesc.pitch = ctx->zPitch;
        zDesc.bpp = ctx->zBpp;
        zDesc.pf = ctx->zPf;
        zDesc.zBitMask = ctx->zBitMask;
    }

    hc.ppdev = ppdev;
    hc.ctx = ctx;
    ops.resolve_surface = igfx_d3d_host_resolve_surf;
    ops.set_render_target = igfx_d3d_host_set_rt;
    ops.tex_blt = igfx_d3d_host_tex_blt;
    ops.parse_unknown = igfx_d3d_host_parse_unknown;

    hr = igfx_d3d_exec_dp2(&ctx->state,
                           rtDesc.pvBits ? &rtDesc : NULL,
                           zDesc.pvBits ? &zDesc : NULL,
                           pdp2->dwVertexType,
                           cmdBuf, pdp2->dwCommandLength,
                           vtxBuf, vtxBufBytes,
                           (uint32_t *)pdp2->lpdwRStates,
                           &ops, &hc,
                           &errOff);

    igfx_d3d_flush_ctx_dirty(ppdev, ctx);

    pdp2->dwErrorOffset = errOff;
    pdp2->ddrval = (HRESULT)hr;
    return DDHAL_DRIVER_HANDLED;
}

static D3DNTHAL_GLOBALDRIVERDATA g_D3DGlobalData;
static D3DNTHAL_CALLBACKS        g_D3DCallbacks;
static D3DNTHAL_CALLBACKS3       g_D3DCallbacks3;
static D3DNTHAL_D3DEXTENDEDCAPS  g_D3DExtCaps;
static DD_MISCELLANEOUS2CALLBACKS g_Misc2Callbacks;
static DDSURFACEDESC             g_D3DTexFormats[6];
static BOOLEAN                   g_D3DGlobalsInit = FALSE;

static VOID igfx_fill_tex_fmt(DDSURFACEDESC *d, DWORD flags, DWORD bpp, DWORD r, DWORD g, DWORD b, DWORD a) {
    igfx_zero(d, sizeof(*d));
    d->dwSize = sizeof(DDSURFACEDESC);
    d->dwFlags = DDSD_PIXELFORMAT;
    d->ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    d->ddpfPixelFormat.dwFlags = flags;
    d->ddpfPixelFormat.dwRGBBitCount = bpp;
    d->ddpfPixelFormat.dwRBitMask = r;
    d->ddpfPixelFormat.dwGBitMask = g;
    d->ddpfPixelFormat.dwBBitMask = b;
    d->ddpfPixelFormat.dwRGBAlphaBitMask = a;
}

static VOID igfx_d3d_init_globals(VOID) {
    D3DPRIMCAPS *pc;
    if (g_D3DGlobalsInit) {
        return;
    }
    igfx_fill_tex_fmt(&g_D3DTexFormats[0], DDPF_RGB,                    32UL, 0x00FF0000UL, 0x0000FF00UL, 0x000000FFUL, 0x00000000UL);
    igfx_fill_tex_fmt(&g_D3DTexFormats[1], DDPF_RGB | DDPF_ALPHAPIXELS, 32UL, 0x00FF0000UL, 0x0000FF00UL, 0x000000FFUL, 0xFF000000UL);
    igfx_fill_tex_fmt(&g_D3DTexFormats[2], DDPF_RGB,                    16UL, 0x0000F800UL, 0x000007E0UL, 0x0000001FUL, 0x00000000UL);
    igfx_fill_tex_fmt(&g_D3DTexFormats[3], DDPF_RGB,                    16UL, 0x00007C00UL, 0x000003E0UL, 0x0000001FUL, 0x00000000UL);
    igfx_fill_tex_fmt(&g_D3DTexFormats[4], DDPF_RGB | DDPF_ALPHAPIXELS, 16UL, 0x00007C00UL, 0x000003E0UL, 0x0000001FUL, 0x00008000UL);
    igfx_fill_tex_fmt(&g_D3DTexFormats[5], DDPF_RGB | DDPF_ALPHAPIXELS, 16UL, 0x00000F00UL, 0x000000F0UL, 0x0000000FUL, 0x0000F000UL);

    igfx_zero(&g_D3DGlobalData, sizeof(g_D3DGlobalData));
    g_D3DGlobalData.dwSize = sizeof(D3DNTHAL_GLOBALDRIVERDATA);
    g_D3DGlobalData.hwCaps.dwSize = sizeof(D3DDEVICEDESC_V1);
    g_D3DGlobalData.hwCaps.dwFlags = D3DDD_COLORMODEL | D3DDD_DEVCAPS | D3DDD_TRANSFORMCAPS |
                                     D3DDD_BCLIPPING | D3DDD_LIGHTINGCAPS | D3DDD_LINECAPS |
                                     D3DDD_TRICAPS | D3DDD_DEVICERENDERBITDEPTH |
                                     D3DDD_DEVICEZBUFFERBITDEPTH | D3DDD_MAXBUFFERSIZE |
                                     D3DDD_MAXVERTEXCOUNT;
    g_D3DGlobalData.hwCaps.dcmColorModel = D3DCOLOR_RGB;
    g_D3DGlobalData.hwCaps.dwDevCaps = D3DDEVCAPS_FLOATTLVERTEX |
                                       D3DDEVCAPS_EXECUTESYSTEMMEMORY |
                                       D3DDEVCAPS_TLVERTEXSYSTEMMEMORY |
                                       D3DDEVCAPS_TEXTURESYSTEMMEMORY |
                                       D3DDEVCAPS_TEXTUREVIDEOMEMORY |
                                       D3DDEVCAPS_DRAWPRIMTLVERTEX |
                                       D3DDEVCAPS_CANRENDERAFTERFLIP |
                                       D3DDEVCAPS_DRAWPRIMITIVES2 |
                                       D3DDEVCAPS_DRAWPRIMITIVES2EX;
    g_D3DGlobalData.hwCaps.dtcTransformCaps.dwSize = sizeof(D3DTRANSFORMCAPS);
    g_D3DGlobalData.hwCaps.dlcLightingCaps.dwSize = sizeof(D3DLIGHTINGCAPS);
    g_D3DGlobalData.hwCaps.bClipping = TRUE;

    pc = &g_D3DGlobalData.hwCaps.dpcTriCaps;
    pc->dwSize = sizeof(D3DPRIMCAPS);
    pc->dwMiscCaps = D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW;
    pc->dwRasterCaps = D3DPRASTERCAPS_ZTEST | D3DPRASTERCAPS_SUBPIXEL;
    pc->dwZCmpCaps = D3DPCMPCAPS_ALL;
    pc->dwSrcBlendCaps = D3DPBLENDCAPS_ALL;
    pc->dwDestBlendCaps = D3DPBLENDCAPS_ALL;
    pc->dwAlphaCmpCaps = D3DPCMPCAPS_ALL;
    pc->dwShadeCaps = D3DPSHADECAPS_COLORFLATRGB | D3DPSHADECAPS_COLORGOURAUDRGB |
                      D3DPSHADECAPS_SPECULARFLATRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB |
                      D3DPSHADECAPS_ALPHAFLATBLEND | D3DPSHADECAPS_ALPHAGOURAUDBLEND;
    pc->dwTextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA |
                        D3DPTEXTURECAPS_TRANSPARENCY | D3DPTEXTURECAPS_BORDER;
    pc->dwTextureFilterCaps = D3DPTFILTERCAPS_NEAREST | D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MAGFPOINT;
    pc->dwTextureBlendCaps = D3DPTBLENDCAPS_DECAL | D3DPTBLENDCAPS_MODULATE |
                             D3DPTBLENDCAPS_MODULATEALPHA | D3DPTBLENDCAPS_COPY;
    pc->dwTextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR |
                               D3DPTADDRESSCAPS_CLAMP | D3DPTADDRESSCAPS_BORDER |
                               D3DPTADDRESSCAPS_INDEPENDENTUV;
    g_D3DGlobalData.hwCaps.dpcLineCaps = *pc;

    g_D3DGlobalData.hwCaps.dwDeviceRenderBitDepth = DDBD_16 | DDBD_32;
    g_D3DGlobalData.hwCaps.dwDeviceZBufferBitDepth = DDBD_16 | DDBD_24 | DDBD_32;
    g_D3DGlobalData.hwCaps.dwMaxBufferSize = 0UL;
    g_D3DGlobalData.hwCaps.dwMaxVertexCount = 65535UL;
    g_D3DGlobalData.dwNumVertices = 65535UL;
    g_D3DGlobalData.dwNumClipVertices = 0UL;
    g_D3DGlobalData.dwNumTextureFormats = 6UL;
    g_D3DGlobalData.lpTextureFormats = g_D3DTexFormats;

    igfx_zero(&g_D3DCallbacks, sizeof(g_D3DCallbacks));
    g_D3DCallbacks.dwSize = sizeof(D3DNTHAL_CALLBACKS);
    g_D3DCallbacks.ContextCreate = Igfx2kdD3dContextCreate;
    g_D3DCallbacks.ContextDestroy = Igfx2kdD3dContextDestroy;

    igfx_zero(&g_D3DCallbacks3, sizeof(g_D3DCallbacks3));
    g_D3DCallbacks3.dwSize = sizeof(D3DNTHAL_CALLBACKS3);
    g_D3DCallbacks3.dwFlags = D3DNTHAL3_VALIDATETEXTURESTAGESTATE | D3DNTHAL3_DRAWPRIMITIVES2;
    g_D3DCallbacks3.ValidateTextureStageState = Igfx2kdD3dValidateTextureStageState;
    g_D3DCallbacks3.DrawPrimitives2 = Igfx2kdD3dDrawPrimitives2;

    igfx_zero(&g_D3DExtCaps, sizeof(g_D3DExtCaps));
    g_D3DExtCaps.dwSize = sizeof(D3DNTHAL_D3DEXTENDEDCAPS);
    g_D3DExtCaps.dwMinTextureWidth = 1UL;
    g_D3DExtCaps.dwMaxTextureWidth = 2048UL;
    g_D3DExtCaps.dwMinTextureHeight = 1UL;
    g_D3DExtCaps.dwMaxTextureHeight = 2048UL;
    g_D3DExtCaps.dwMaxTextureRepeat = 256UL;
    g_D3DExtCaps.dwMaxTextureAspectRatio = 0UL;
    g_D3DExtCaps.dwMaxAnisotropy = 1UL;
    g_D3DExtCaps.dwFVFCaps = 1UL;
    g_D3DExtCaps.dwTextureOpCaps = D3DTEXOPCAPS_DISABLE |
                                   D3DTEXOPCAPS_SELECTARG1 |
                                   D3DTEXOPCAPS_SELECTARG2 |
                                   D3DTEXOPCAPS_MODULATE |
                                   D3DTEXOPCAPS_MODULATE2X |
                                   D3DTEXOPCAPS_MODULATE4X |
                                   D3DTEXOPCAPS_ADD |
                                   D3DTEXOPCAPS_ADDSIGNED |
                                   D3DTEXOPCAPS_SUBTRACT |
                                   D3DTEXOPCAPS_BLENDDIFFUSEALPHA |
                                   D3DTEXOPCAPS_BLENDTEXTUREALPHA |
                                   D3DTEXOPCAPS_BLENDFACTORALPHA;
    g_D3DExtCaps.wMaxTextureBlendStages = 1u;
    g_D3DExtCaps.wMaxSimultaneousTextures = 1u;
    g_D3DExtCaps.dwMaxActiveLights = 0UL;
    g_D3DExtCaps.dvMaxVertexW = IGFX_F32_16384;

    igfx_zero(&g_Misc2Callbacks, sizeof(g_Misc2Callbacks));
    g_Misc2Callbacks.dwSize = sizeof(DD_MISCELLANEOUS2CALLBACKS);
    g_Misc2Callbacks.dwFlags = DDHAL_MISC2CB32_CREATESURFACEEX |
                               DDHAL_MISC2CB32_GETDRIVERSTATE |
                               DDHAL_MISC2CB32_DESTROYDDLOCAL;
    g_Misc2Callbacks.CreateSurfaceEx = Igfx2kdDdCreateSurfaceEx;
    g_Misc2Callbacks.GetDriverState = Igfx2kdDdGetDriverState;
    g_Misc2Callbacks.DestroyDDLocal = Igfx2kdDdDestroyDDLocal;

    g_D3DGlobalsInit = TRUE;
}

static DWORD APIENTRY Igfx2kdDdGetDriverInfo(PDD_GETDRIVERINFODATA lpData) {
    DD_GETDRIVERINFO2DATA *gdi2;
    IGFX_PDEV *ppdev;

    if (!lpData) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    igfx_d3d_init_globals();
    ppdev = (IGFX_PDEV *)lpData->dhpdev;

    if (igfx_guid_eq(&lpData->guidInfo, &g_GuidD3DCallbacks3)) {
        ULONG copyLen;
        if (!lpData->lpvData || lpData->dwExpectedSize < sizeof(DWORD)) {
            return DDHAL_DRIVER_NOTHANDLED;
        }
        copyLen = (lpData->dwExpectedSize < sizeof(g_D3DCallbacks3))
                  ? lpData->dwExpectedSize : (ULONG)sizeof(g_D3DCallbacks3);
        igfx_copy(lpData->lpvData, &g_D3DCallbacks3, copyLen);
        lpData->dwActualSize = copyLen;
        lpData->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    if (igfx_guid_eq(&lpData->guidInfo, &g_GuidD3DParseUnknownCommandCallback)) {
        if (ppdev) {
            ppdev->pfnParseUnknownCommand = (PFN_D3DPARSEUNKNOWNCOMMAND)lpData->lpvData;
        }
        lpData->dwActualSize = 0UL;
        lpData->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    if (igfx_guid_eq(&lpData->guidInfo, &g_GuidMisc2Callbacks)) {
        ULONG copyLen;
        if (!lpData->lpvData || lpData->dwExpectedSize < sizeof(DWORD)) {
            return DDHAL_DRIVER_NOTHANDLED;
        }
        copyLen = (lpData->dwExpectedSize < sizeof(g_Misc2Callbacks))
                  ? lpData->dwExpectedSize : (ULONG)sizeof(g_Misc2Callbacks);
        igfx_copy(lpData->lpvData, &g_Misc2Callbacks, copyLen);
        lpData->dwActualSize = copyLen;
        lpData->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    if (igfx_guid_eq(&lpData->guidInfo, &g_GuidD3DExtendedCaps)) {
        ULONG copyLen;
        if (!lpData->lpvData || lpData->dwExpectedSize < sizeof(DWORD)) {
            return DDHAL_DRIVER_NOTHANDLED;
        }
        copyLen = (lpData->dwExpectedSize < sizeof(g_D3DExtCaps))
                  ? lpData->dwExpectedSize : (ULONG)sizeof(g_D3DExtCaps);
        igfx_copy(lpData->lpvData, &g_D3DExtCaps, copyLen);
        *(DWORD *)lpData->lpvData = copyLen;
        lpData->dwActualSize = copyLen;
        lpData->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    if (igfx_guid_eq(&lpData->guidInfo, &g_GuidZPixelFormats)) {
        struct {
            DWORD         dwNumFormats;
            DDPIXELFORMAT fmts[2];
        } zpf;
        ULONG copyLen;
        if (!lpData->lpvData || lpData->dwExpectedSize < sizeof(DWORD)) {
            return DDHAL_DRIVER_NOTHANDLED;
        }
        igfx_zero(&zpf, sizeof(zpf));
        zpf.dwNumFormats = 2UL;
        zpf.fmts[0].dwSize = sizeof(DDPIXELFORMAT);
        zpf.fmts[0].dwFlags = DDPF_ZBUFFER;
        zpf.fmts[0].dwZBufferBitDepth = 16UL;
        zpf.fmts[0].dwGBitMask = 0x0000FFFFUL;
        zpf.fmts[1].dwSize = sizeof(DDPIXELFORMAT);
        zpf.fmts[1].dwFlags = DDPF_ZBUFFER;
        zpf.fmts[1].dwZBufferBitDepth = 32UL;
        zpf.fmts[1].dwGBitMask = 0x00FFFFFFUL;

        copyLen = (lpData->dwExpectedSize < sizeof(zpf)) ? lpData->dwExpectedSize : (ULONG)sizeof(zpf);
        igfx_copy(lpData->lpvData, &zpf, copyLen);
        lpData->dwActualSize = (ULONG)sizeof(zpf);
        lpData->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    if (!igfx_guid_eq(&lpData->guidInfo, &g_GuidGetDriverInfo2)) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (!lpData->lpvData || lpData->dwExpectedSize < sizeof(DD_GETDRIVERINFO2DATA)) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    gdi2 = (DD_GETDRIVERINFO2DATA *)lpData->lpvData;
    if (gdi2->dwMagic != D3DGDI2_MAGIC) {
        return DDHAL_DRIVER_NOTHANDLED;
    }

    {
        BOOLEAN has16 = (ppdev && (ppdev->bHasVirtual16 || ppdev->ulBitCount == 16u)) ? TRUE : FALSE;
        const DWORD fmts[9] = {
            D3DFMT_X8R8G8B8,
            D3DFMT_R5G6B5,
            D3DFMT_A8R8G8B8,
            D3DFMT_X1R5G5B5,
            D3DFMT_A1R5G5B5,
            D3DFMT_A4R4G4B4,
            D3DFMT_D16,
            D3DFMT_D16_LOCKABLE,
            D3DFMT_D24X8
        };
        const DWORD ops[9] = {
            D3DFORMAT_OP_DISPLAYMODE | D3DFORMAT_OP_3DACCELERATION | D3DFORMAT_OP_TEXTURE |
                D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET | D3DFORMAT_OP_OFFSCREEN_RENDERTARGET,
            (has16 ? (D3DFORMAT_OP_DISPLAYMODE | D3DFORMAT_OP_3DACCELERATION |
                      D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET) : 0UL) |
                D3DFORMAT_OP_TEXTURE | D3DFORMAT_OP_OFFSCREEN_RENDERTARGET,
            D3DFORMAT_OP_TEXTURE,
            D3DFORMAT_OP_TEXTURE,
            D3DFORMAT_OP_TEXTURE,
            D3DFORMAT_OP_TEXTURE,
            D3DFORMAT_OP_ZSTENCIL | D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH,
            D3DFORMAT_OP_ZSTENCIL | D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH,
            D3DFORMAT_OP_ZSTENCIL | D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH
        };
        const ULONG fmtCount = 9UL;

        if (gdi2->dwType == D3DGDI2_TYPE_GETFORMATCOUNT) {
            DD_GETFORMATCOUNTDATA *pCount = (DD_GETFORMATCOUNTDATA *)lpData->lpvData;
            if (gdi2->dwExpectedSize < sizeof(DD_GETFORMATCOUNTDATA)) {
                return DDHAL_DRIVER_NOTHANDLED;
            }
            pCount->dwFormatCount = fmtCount;
            pCount->dwReserved = 0UL;
            lpData->dwActualSize = sizeof(DD_GETFORMATCOUNTDATA);
            lpData->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }

        if (gdi2->dwType == D3DGDI2_TYPE_GETFORMAT) {
            DD_GETFORMATDATA *pFmt = (DD_GETFORMATDATA *)lpData->lpvData;
            ULONG idx;
            if (gdi2->dwExpectedSize < sizeof(DD_GETFORMATDATA)) {
                return DDHAL_DRIVER_NOTHANDLED;
            }
            idx = pFmt->dwFormatIndex;
            if (idx >= fmtCount) {
                lpData->ddRVal = DDERR_INVALIDPARAMS;
                return DDHAL_DRIVER_HANDLED;
            }
            igfx_zero(&pFmt->format, sizeof(pFmt->format));
            pFmt->format.dwSize = sizeof(DDPIXELFORMAT);
            pFmt->format.dwFlags = DDPF_D3DFORMAT;
            pFmt->format.dwFourCC = fmts[idx];
            pFmt->format.dwOperations = ops[idx];
            lpData->dwActualSize = sizeof(DD_GETFORMATDATA);
            lpData->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }

    return DDHAL_DRIVER_NOTHANDLED;
}

static BOOL APIENTRY Igfx2kdGetDirectDrawInfo(
    DHPDEV dhpdev,
    DD_HALINFO *pHalInfo,
    DWORD *pdwNumHeaps,
    VIDEOMEMORY *pvmList,
    DWORD *pdwNumFourCCCodes,
    DWORD *pdwFourCC)
{
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    ULONG offscreenStart;
    DWORD numHeaps;

    (void)pdwFourCC;

    if (!ppdev || !ppdev->pjScreen || ppdev->cjFrameBuffer < ppdev->virtPrimaryOff + ppdev->cjShadow) {
        return FALSE;
    }
    igfx_d3d_init_globals();
    g_IgfxActivePdev = ppdev;

    offscreenStart = (ppdev->virtPrimaryOff + ppdev->cjShadow + 0xFFFUL) & ~0xFFFUL;
    numHeaps = (ppdev->cjFrameBuffer > offscreenStart + 0x1000UL) ? 1UL : 0UL;
    {
        BOOLEAN canFlip = (numHeaps == 1UL) &&
                          (ppdev->cjFrameBuffer - offscreenStart >= ppdev->cjShadow);

        if (pdwNumHeaps) {
            *pdwNumHeaps = numHeaps;
        }
        if (pdwNumFourCCCodes) {
            *pdwNumFourCCCodes = 0UL;
        }

        if (pvmList && numHeaps == 1UL) {
            igfx_zero(&pvmList[0], sizeof(pvmList[0]));
            pvmList[0].dwFlags = VIDMEM_ISLINEAR | VIDMEM_ISWC;
            pvmList[0].fpStart = (FLATPTR)offscreenStart;
            pvmList[0].fpEnd = (FLATPTR)(ppdev->cjFrameBuffer - 1UL);
            pvmList[0].ddsCaps.dwCaps = canFlip ? IGFX_DD_DISALLOWED_CAPS_NOFLIP
                                                : IGFX_DD_DISALLOWED_CAPS;
            pvmList[0].ddsCapsAlt.dwCaps = 0UL;
        }

        if (pHalInfo) {
            igfx_zero(pHalInfo, sizeof(*pHalInfo));
            pHalInfo->dwSize = sizeof(DD_HALINFO);
            pHalInfo->vmiData.fpPrimary = (FLATPTR)ppdev->virtPrimaryOff;
            pHalInfo->vmiData.dwFlags = 0UL;
            pHalInfo->vmiData.dwDisplayWidth = ppdev->cxScreen;
            pHalInfo->vmiData.dwDisplayHeight = ppdev->cyScreen;
            pHalInfo->vmiData.lDisplayPitch = ppdev->lDeltaScreen;
            pHalInfo->vmiData.pvPrimary = ppdev->pjScreen + ppdev->virtPrimaryOff;
            pHalInfo->vmiData.dwOffscreenAlign = 16UL;
            pHalInfo->vmiData.dwOverlayAlign = 16UL;
            pHalInfo->vmiData.dwTextureAlign = 16UL;
            pHalInfo->vmiData.dwZBufferAlign = 16UL;
            pHalInfo->vmiData.dwAlphaAlign = 16UL;

            pHalInfo->vmiData.ddpfDisplay.dwSize = sizeof(DDPIXELFORMAT);
            pHalInfo->vmiData.ddpfDisplay.dwRGBBitCount = ppdev->ulBitCount;
            if (ppdev->ulBitCount == 8u) {
                pHalInfo->vmiData.ddpfDisplay.dwFlags = DDPF_RGB | DDPF_PALETTEINDEXED8;
            } else {
                pHalInfo->vmiData.ddpfDisplay.dwFlags = DDPF_RGB;
                pHalInfo->vmiData.ddpfDisplay.dwRBitMask = ppdev->flRed;
                pHalInfo->vmiData.ddpfDisplay.dwGBitMask = ppdev->flGreen;
                pHalInfo->vmiData.ddpfDisplay.dwBBitMask = ppdev->flBlue;
            }

            pHalInfo->ddCaps.dwSize = sizeof(DDNTCORECAPS);
            pHalInfo->ddCaps.dwCaps = DDCAPS_3D | DDCAPS_BLT | DDCAPS_BLTCOLORFILL;
            pHalInfo->ddCaps.dwCaps2 = 0UL;
            pHalInfo->ddCaps.dwFXCaps = 0UL;
            pHalInfo->ddCaps.dwPalCaps = 0UL;
            pHalInfo->ddCaps.dwZBufferBitDepths = DDBD_16 | DDBD_24 | DDBD_32;
            pHalInfo->ddCaps.dwVidMemTotal = (numHeaps == 1UL) ? (ppdev->cjFrameBuffer - offscreenStart) : 0UL;
            pHalInfo->ddCaps.dwVidMemFree = pHalInfo->ddCaps.dwVidMemTotal;
            pHalInfo->ddCaps.dwAlignStrideAlign = 16UL;
            pHalInfo->ddCaps.dwRops[SRCCOPY >> 21] |= (1UL << ((SRCCOPY >> 16) & 31));
            pHalInfo->ddCaps.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_PRIMARYSURFACE |
                                              DDSCAPS_VIDEOMEMORY | DDSCAPS_ZBUFFER |
                                              DDSCAPS_TEXTURE | DDSCAPS_3DDEVICE |
                                              DDSCAPS_MIPMAP |
                                              (canFlip ? DDSCAPS_FLIP : 0UL);

            pHalInfo->GetDriverInfo = Igfx2kdDdGetDriverInfo;
            pHalInfo->lpD3DGlobalDriverData = &g_D3DGlobalData;
            pHalInfo->lpD3DHALCallbacks = &g_D3DCallbacks;
            pHalInfo->dwFlags = DDHALINFO_ISPRIMARYDISPLAY |
                                DDHALINFO_GETDRIVERINFOSET;
        }
    }

    return TRUE;
}

static BOOL APIENTRY Igfx2kdEnableDirectDraw(
    DHPDEV dhpdev,
    DD_CALLBACKS *pCallBacks,
    DD_SURFACECALLBACKS *pSurfaceCallBacks,
    DD_PALETTECALLBACKS *pPaletteCallBacks)
{
    IGFX_PDEV *ppdev = (IGFX_PDEV *)dhpdev;
    if (!ppdev || !ppdev->pjScreen) {
        return FALSE;
    }
    g_IgfxActivePdev = ppdev;
    if (pCallBacks) {
        igfx_zero(pCallBacks, sizeof(*pCallBacks));
        pCallBacks->dwSize = sizeof(DD_CALLBACKS);
        pCallBacks->dwFlags = DDHAL_CB32_CANCREATESURFACE |
                              DDHAL_CB32_WAITFORVERTICALBLANK |
                              DDHAL_CB32_MAPMEMORY;
        pCallBacks->CanCreateSurface = Igfx2kdDdCanCreateSurface;
        pCallBacks->WaitForVerticalBlank = Igfx2kdDdWaitForVerticalBlank;
        pCallBacks->MapMemory = Igfx2kdDdMapMemory;
    }
    if (pSurfaceCallBacks) {
        igfx_zero(pSurfaceCallBacks, sizeof(*pSurfaceCallBacks));
        pSurfaceCallBacks->dwSize = sizeof(DD_SURFACECALLBACKS);
        pSurfaceCallBacks->dwFlags = DDHAL_SURFCB32_DESTROYSURFACE |
                                     DDHAL_SURFCB32_FLIP |
                                     DDHAL_SURFCB32_LOCK |
                                     DDHAL_SURFCB32_UNLOCK |
                                     DDHAL_SURFCB32_BLT |
                                     DDHAL_SURFCB32_GETBLTSTATUS |
                                     DDHAL_SURFCB32_GETFLIPSTATUS;
        pSurfaceCallBacks->DestroySurface = Igfx2kdDdDestroySurface;
        pSurfaceCallBacks->Flip = Igfx2kdDdFlip;
        pSurfaceCallBacks->Lock = Igfx2kdDdLock;
        pSurfaceCallBacks->Unlock = Igfx2kdDdUnlock;
        pSurfaceCallBacks->Blt = Igfx2kdDdBlt;
        pSurfaceCallBacks->GetBltStatus = Igfx2kdDdGetBltStatus;
        pSurfaceCallBacks->GetFlipStatus = Igfx2kdDdGetFlipStatus;
    }
    if (pPaletteCallBacks) {
        igfx_zero(pPaletteCallBacks, sizeof(*pPaletteCallBacks));
        pPaletteCallBacks->dwSize = sizeof(DD_PALETTECALLBACKS);
        pPaletteCallBacks->dwFlags = 0UL;
    }
    return TRUE;
}

static VOID APIENTRY Igfx2kdDisableDirectDraw(DHPDEV dhpdev) {
    (void)dhpdev;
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
    { INDEX_DrvSynchronize,        (PFN)(ULONG_PTR)Igfx2kdSynchronize        },
    { INDEX_DrvSynchronizeSurface, (PFN)(ULONG_PTR)Igfx2kdSynchronizeSurface },
    { INDEX_DrvGetDirectDrawInfo,  (PFN)(ULONG_PTR)Igfx2kdGetDirectDrawInfo  },
    { INDEX_DrvEnableDirectDraw,   (PFN)(ULONG_PTR)Igfx2kdEnableDirectDraw   },
    { INDEX_DrvDisableDirectDraw,  (PFN)(ULONG_PTR)Igfx2kdDisableDirectDraw  },
};

BOOL APIENTRY DrvEnableDriver(ULONG iEngineVersion, ULONG cj, DRVENABLEDATA *pded) {
    g_EngineVersion = iEngineVersion;
    if (!pded) {
        return FALSE;
    }
    if (cj >= (ULONG)FIELD_OFFSET(DRVENABLEDATA, iDriverVersion) + sizeof(ULONG)) {
        pded->iDriverVersion = (iEngineVersion >= DDI_DRIVER_VERSION_NT5_01)
                               ? DDI_DRIVER_VERSION_NT5_01 : DDI_DRIVER_VERSION_NT5;
    }
    if (cj >= (ULONG)FIELD_OFFSET(DRVENABLEDATA, c) + sizeof(ULONG)) {
        pded->c = (ULONG)(sizeof(g_DrvFn) / sizeof(g_DrvFn[0]));
    }
    if (cj >= (ULONG)FIELD_OFFSET(DRVENABLEDATA, pdrvfn) + sizeof(DRVFN *)) {
        pded->pdrvfn = g_DrvFn;
    }
    return TRUE;
}
