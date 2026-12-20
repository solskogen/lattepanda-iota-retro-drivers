/*
 * ddrawint.h - Self-contained NT5 / Windows 2000 / XP / XP x64 DirectDraw DDI
 *              header for freestanding display drivers (igfx2kd.dll).
 *
 * Intentionally does NOT include <ddraw.h> (which pulls in COM/<objbase.h>).
 * Struct sizes and offsets are binary-verified against Windows XP x64 dxg.sys
 * and checked with _Static_assert on both i686 and x86_64 builds.
 */
#ifndef _DDRAWINT_H_
#define _DDRAWINT_H_

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef ULONG_PTR FLATPTR;

#ifndef _HRESULT_DEFINED
#define _HRESULT_DEFINED
typedef LONG HRESULT;
#endif

/* ---- Return codes ------------------------------------------------------- */

#ifndef DD_OK
#define DD_OK                      ((HRESULT)0L)
#endif
#ifndef DDERR_GENERIC
#define DDERR_GENERIC              ((HRESULT)0x80004005L)
#endif
#ifndef DDERR_UNSUPPORTED
#define DDERR_UNSUPPORTED          ((HRESULT)0x80004001L)
#endif
#ifndef DDERR_INVALIDPARAMS
#define DDERR_INVALIDPARAMS        ((HRESULT)0x80070057L)
#endif
#ifndef DDERR_OUTOFMEMORY
#define DDERR_OUTOFMEMORY          ((HRESULT)0x8007000EL)
#endif
#ifndef DDERR_WASSTILLDRAWING
#define DDERR_WASSTILLDRAWING      ((HRESULT)0x8876021CL)
#endif
#ifndef DDERR_SURFACELOST
#define DDERR_SURFACELOST          ((HRESULT)0x887601C2L)
#endif
#ifndef DDERR_UNSUPPORTEDFORMAT
#define DDERR_UNSUPPORTEDFORMAT    ((HRESULT)0x88760246L)
#endif
#ifndef DDERR_INVALIDCAPS
#define DDERR_INVALIDCAPS          ((HRESULT)0x88760064L)
#endif

#define DDHAL_DRIVER_NOTHANDLED    0x00000000UL
#define DDHAL_DRIVER_HANDLED       0x00000001UL

/* ---- Video memory flags ------------------------------------------------- */

#define VIDMEM_ISLINEAR            0x00000001UL
#define VIDMEM_ISRECTANGULAR       0x00000002UL
#define VIDMEM_ISWC                0x00000010UL

/* ---- DD_HALINFO flags --------------------------------------------------- */

#define DDHALINFO_ISPRIMARYDISPLAY 0x00000001UL
#define DDHALINFO_GETDRIVERINFOSET 0x00000004UL
#define DDHALINFO_GETDRIVERINFO2   0x00000008UL
#define DDHALINFO_NOHARDWARE       0x00000004UL

/* ---- Pixel format flags ------------------------------------------------- */

#define DDPF_ALPHAPIXELS           0x00000001UL
#define DDPF_FOURCC                0x00000004UL
#define DDPF_PALETTEINDEXED8       0x00000020UL
#define DDPF_RGB                   0x00000040UL
#define DDPF_ZBUFFER               0x00000400UL
#define DDPF_STENCILBUFFER         0x00004000UL
#define DDPF_D3DFORMAT             0x00200000UL

/* ---- Bit depth flags (DDBD_*) ------------------------------------------- */

#define DDBD_16                    0x00000400UL
#define DDBD_24                    0x00000200UL
#define DDBD_32                    0x00000100UL

/* ---- D3D8/9 GetDriverInfo2 / format constants --------------------------- */

#define D3DFMT_A8R8G8B8             21UL
#define D3DFMT_X8R8G8B8             22UL
#define D3DFMT_R5G6B5               23UL
#define D3DFMT_X1R5G5B5             24UL
#define D3DFMT_A1R5G5B5             25UL
#define D3DFMT_A4R4G4B4             26UL
#define D3DFMT_D16_LOCKABLE         70UL
#define D3DFMT_D32                  71UL
#define D3DFMT_D24X8                77UL
#define D3DFMT_D16                  80UL

#define D3DFORMAT_OP_TEXTURE                              0x00000001UL
#define D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET             0x00000008UL
#define D3DFORMAT_OP_OFFSCREEN_RENDERTARGET               0x00000010UL
#define D3DFORMAT_OP_ZSTENCIL                             0x00000040UL
#define D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH  0x00000080UL
#define D3DFORMAT_OP_DISPLAYMODE                          0x00000400UL
#define D3DFORMAT_OP_3DACCELERATION                       0x00000800UL

#define D3DGDI2_MAGIC               0xFFFFFFFFUL
#define D3DGDI2_TYPE_GETFORMATCOUNT 0x00000002UL
#define D3DGDI2_TYPE_GETFORMAT      0x00000003UL

/* ---- Surface caps ------------------------------------------------------- */

#define DDSCAPS_ALPHA              0x00000002UL
#define DDSCAPS_BACKBUFFER         0x00000004UL
#define DDSCAPS_COMPLEX            0x00000008UL
#define DDSCAPS_FLIP               0x00000010UL
#define DDSCAPS_FRONTBUFFER        0x00000020UL
#define DDSCAPS_OFFSCREENPLAIN     0x00000040UL
#define DDSCAPS_OVERLAY            0x00000080UL
#define DDSCAPS_PALETTE            0x00000100UL
#define DDSCAPS_PRIMARYSURFACE     0x00000200UL
#define DDSCAPS_SYSTEMMEMORY       0x00000800UL
#define DDSCAPS_TEXTURE            0x00001000UL
#define DDSCAPS_3DDEVICE           0x00002000UL
#define DDSCAPS_VIDEOMEMORY        0x00004000UL
#define DDSCAPS_VISIBLE            0x00008000UL
#define DDSCAPS_WRITEONLY          0x00010000UL
#define DDSCAPS_ZBUFFER            0x00020000UL
#define DDSCAPS_MIPMAP             0x00400000UL
#define DDSCAPS_LOCALVIDMEM        0x10000000UL
#define DDSCAPS_NONLOCALVIDMEM     0x20000000UL

#define DDSCAPS2_TEXTUREMANAGE     0x00000010UL
#define DDSCAPS2_MIPMAPSUBLEVEL    0x00010000UL
#define DDSCAPS2_D3DTEXTUREMANAGE  0x00020000UL

/* ---- Driver caps -------------------------------------------------------- */

#define DDCAPS_3D                  0x00000001UL
#define DDCAPS_BLT                 0x00000040UL
#define DDCAPS_BLTQUEUE            0x00000080UL
#define DDCAPS_ZBLTS               0x00100000UL
#define DDCAPS_BLTCOLORFILL        0x04000000UL
#define DDCAPS_CANBLTSYSMEM        0x80000000UL

/* ---- Blt flags & FX ----------------------------------------------------- */

#define DDBLT_ALPHA                0x00000001UL
#define DDBLT_ASYNC                0x00000200UL
#define DDBLT_COLORFILL            0x00000400UL
#define DDBLT_DDFX                 0x00000800UL
#define DDBLT_KEYDEST              0x00002000UL
#define DDBLT_KEYDESTOVERRIDE      0x00004000UL
#define DDBLT_KEYSRC               0x00008000UL
#define DDBLT_KEYSRCOVERRIDE       0x00010000UL
#define DDBLT_ROP                  0x00020000UL
#define DDBLT_ROTATIONANGLE        0x00040000UL
#define DDBLT_ZBUFFER              0x00080000UL
#define DDBLT_WAIT                 0x01000000UL
#define DDBLT_DONOTWAIT            0x08000000UL

#define DDBLTFX_MIRRORLEFTRIGHT    0x00000002UL
#define DDBLTFX_MIRRORUPDOWN       0x00000004UL
#define DDBLTFX_ROTATE180           0x00000010UL
#define DDBLTFX_ROTATE270           0x00000020UL
#define DDBLTFX_ROTATE90           0x00000040UL

/* ---- WaitForVerticalBlank / GetBltStatus flags -------------------------- */

#define DDWAITVB_BLOCKBEGIN        0x00000001UL
#define DDWAITVB_I_TESTVB          0x00000002UL
#define DDWAITVB_BLOCKEND          0x00000004UL

#define DDGBS_CANBLT               0x00000001UL
#define DDGBS_ISBLTDONE            0x00000002UL

/* ---- DDSD / DDRAWISURF flags -------------------------------------------- */

#define DDSD_CAPS                  0x00000001UL
#define DDSD_HEIGHT                0x00000002UL
#define DDSD_WIDTH                 0x00000004UL
#define DDSD_PITCH                 0x00000008UL
#define DDSD_PIXELFORMAT           0x00001000UL

#define DDRAWISURF_HASCKEYDESTBLT  0x00000200UL
#define DDRAWISURF_HASCKEYSRCBLT   0x00000800UL
#define DDRAWISURF_HASPIXELFORMAT  0x00002000UL

#define DD_ROP_SPACE               (256 / 32)

/* ---- Callback flags ----------------------------------------------------- */

#define DDHAL_CB32_DESTROYDRIVER        0x00000001UL
#define DDHAL_CB32_CREATESURFACE        0x00000002UL
#define DDHAL_CB32_SETCOLORKEY          0x00000004UL
#define DDHAL_CB32_SETMODE              0x00000008UL
#define DDHAL_CB32_WAITFORVERTICALBLANK 0x00000010UL
#define DDHAL_CB32_CANCREATESURFACE     0x00000020UL
#define DDHAL_CB32_CREATEPALETTE        0x00000040UL
#define DDHAL_CB32_GETSCANLINE          0x00000080UL
#define DDHAL_CB32_MAPMEMORY            0x80000000UL

#define DDHAL_SURFCB32_DESTROYSURFACE      0x00000001UL
#define DDHAL_SURFCB32_FLIP                0x00000002UL
#define DDHAL_SURFCB32_SETCLIPLIST         0x00000004UL
#define DDHAL_SURFCB32_LOCK                0x00000008UL
#define DDHAL_SURFCB32_UNLOCK              0x00000010UL
#define DDHAL_SURFCB32_BLT                 0x00000020UL
#define DDHAL_SURFCB32_SETCOLORKEY         0x00000040UL
#define DDHAL_SURFCB32_ADDATTACHEDSURFACE  0x00000080UL
#define DDHAL_SURFCB32_GETBLTSTATUS        0x00000100UL
#define DDHAL_SURFCB32_GETFLIPSTATUS       0x00000200UL
#define DDHAL_SURFCB32_UPDATEOVERLAY       0x00000400UL
#define DDHAL_SURFCB32_SETOVERLAYPOSITION  0x00000800UL
#define DDHAL_SURFCB32_SETPALETTE          0x00004000UL

#define DDHAL_MISC2CB32_ALPHABLT           0x00000001UL
#define DDHAL_MISC2CB32_CREATESURFACEEX    0x00000002UL
#define DDHAL_MISC2CB32_GETDRIVERSTATE     0x00000004UL
#define DDHAL_MISC2CB32_DESTROYDDLOCAL     0x00000008UL

/* ---- Forward declarations ----------------------------------------------- */

typedef struct _DD_DIRECTDRAW_GLOBAL      DD_DIRECTDRAW_GLOBAL, *PDD_DIRECTDRAW_GLOBAL;
typedef struct _DD_DIRECTDRAW_LOCAL       DD_DIRECTDRAW_LOCAL, *PDD_DIRECTDRAW_LOCAL;
typedef struct _DD_SURFACE_GLOBAL         DD_SURFACE_GLOBAL, *PDD_SURFACE_GLOBAL;
typedef struct _DD_SURFACE_LOCAL          DD_SURFACE_LOCAL, *PDD_SURFACE_LOCAL;
typedef struct _DD_SURFACE_MORE           DD_SURFACE_MORE, *PDD_SURFACE_MORE;
typedef struct _DD_ATTACHLIST             DD_ATTACHLIST, *PDD_ATTACHLIST;
typedef struct _DD_HALINFO                DD_HALINFO, *PDD_HALINFO;
typedef struct _DD_CALLBACKS              DD_CALLBACKS, *PDD_CALLBACKS;
typedef struct _DD_SURFACECALLBACKS       DD_SURFACECALLBACKS, *PDD_SURFACECALLBACKS;
typedef struct _DD_PALETTECALLBACKS       DD_PALETTECALLBACKS, *PDD_PALETTECALLBACKS;
typedef struct _DD_MISCELLANEOUS2CALLBACKS DD_MISCELLANEOUS2CALLBACKS, *PDD_MISCELLANEOUS2CALLBACKS;
typedef struct _DD_CREATESURFACEEXDATA    DD_CREATESURFACEEXDATA, *PDD_CREATESURFACEEXDATA;
typedef struct _DD_DESTROYDDLOCALDATA     DD_DESTROYDDLOCALDATA, *PDD_DESTROYDDLOCALDATA;
typedef struct _DD_GETDRIVERSTATEDATA     DD_GETDRIVERSTATEDATA, *PDD_GETDRIVERSTATEDATA;
typedef struct _VIDEOMEMORY               VIDEOMEMORY, *LPVIDEOMEMORY;
typedef struct _DD_D3DBUFCALLBACKS        DD_D3DBUFCALLBACKS, *PDD_D3DBUFCALLBACKS;
typedef struct _DD_GETDRIVERINFODATA      DD_GETDRIVERINFODATA, *PDD_GETDRIVERINFODATA;
typedef struct _DD_MAPMEMORYDATA          DD_MAPMEMORYDATA, *PDD_MAPMEMORYDATA;
typedef struct _DD_CANCREATESURFACEDATA   DD_CANCREATESURFACEDATA, *PDD_CANCREATESURFACEDATA;
typedef struct _DD_CREATESURFACEDATA      DD_CREATESURFACEDATA, *PDD_CREATESURFACEDATA;
typedef struct _DD_DESTROYSURFACEDATA     DD_DESTROYSURFACEDATA, *PDD_DESTROYSURFACEDATA;
typedef struct _DD_WAITFORVERTICALBLANKDATA DD_WAITFORVERTICALBLANKDATA, *PDD_WAITFORVERTICALBLANKDATA;
typedef struct _DD_LOCKDATA               DD_LOCKDATA, *PDD_LOCKDATA;
typedef struct _DD_UNLOCKDATA             DD_UNLOCKDATA, *PDD_UNLOCKDATA;
typedef struct _DD_BLTDATA                DD_BLTDATA, *PDD_BLTDATA;
typedef struct _DD_GETBLTSTATUSDATA       DD_GETBLTSTATUSDATA, *PDD_GETBLTSTATUSDATA;
typedef struct _DD_FLIPDATA               DD_FLIPDATA, *PDD_FLIPDATA;
typedef struct _DD_GETFLIPSTATUSDATA      DD_GETFLIPSTATUSDATA, *PDD_GETFLIPSTATUSDATA;

/* ---- Core pixel / caps / surface descriptor types ----------------------- */

typedef struct _DDSCAPS {
    DWORD dwCaps;
} DDSCAPS, *LPDDSCAPS;

typedef struct _DDSCAPSEX {
    DWORD dwCaps2;
    DWORD dwCaps3;
    union {
        DWORD dwCaps4;
        DWORD dwVolumeDepth;
    };
} DDSCAPSEX, *LPDDSCAPSEX;

typedef struct _DDCOLORKEY {
    DWORD dwColorSpaceLowValue;
    DWORD dwColorSpaceHighValue;
} DDCOLORKEY, *LPDDCOLORKEY;

typedef struct _DDPIXELFORMAT {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwFourCC;
    union {
        DWORD dwRGBBitCount;
        DWORD dwYUVBitCount;
        DWORD dwZBufferBitDepth;
        DWORD dwAlphaBitDepth;
    };
    union {
        DWORD dwRBitMask;
        DWORD dwYBitMask;
        DWORD dwOperations;
    };
    union {
        DWORD dwGBitMask;
        DWORD dwUBitMask;
    };
    union {
        DWORD dwBBitMask;
        DWORD dwVBitMask;
    };
    union {
        DWORD dwRGBAlphaBitMask;
        DWORD dwYUVAlphaBitMask;
        DWORD dwRGBZBitMask;
        DWORD dwYUVZBitMask;
    };
} DDPIXELFORMAT, *LPDDPIXELFORMAT;

typedef struct _DDBLTFX {
    DWORD dwSize;
    DWORD dwDDFX;
    DWORD dwROP;
    DWORD dwDDROP;
    DWORD dwRotationAngle;
    DWORD dwZBufferOpCode;
    DWORD dwZBufferLow;
    DWORD dwZBufferHigh;
    DWORD dwZBufferBaseDest;
    DWORD dwZDestConstBitDepth;
    union {
        DWORD dwZDestConst;
        PVOID lpDDSZBufferDest;
    };
    DWORD dwZSrcConstBitDepth;
    union {
        DWORD dwZSrcConst;
        PVOID lpDDSZBufferSrc;
    };
    DWORD dwAlphaEdgeBlendBitDepth;
    DWORD dwAlphaEdgeBlend;
    DWORD dwReserved;
    DWORD dwAlphaDestConstBitDepth;
    union {
        DWORD dwAlphaDestConst;
        PVOID lpDDSAlphaDest;
    };
    DWORD dwAlphaSrcConstBitDepth;
    union {
        DWORD dwAlphaSrcConst;
        PVOID lpDDSAlphaSrc;
    };
    union {
        DWORD dwFillColor;
        DWORD dwFillDepth;
        DWORD dwFillPixel;
        PVOID lpDDSPattern;
    };
    DDCOLORKEY ddckDestColorkey;
    DDCOLORKEY ddckSrcColorkey;
} DDBLTFX, *LPDDBLTFX;

typedef struct _DDSURFACEDESC {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwHeight;
    DWORD dwWidth;
    union {
        LONG  lPitch;
        DWORD dwLinearSize;
    };
    DWORD dwBackBufferCount;
    union {
        DWORD dwMipMapCount;
        DWORD dwZBufferBitDepth;
        DWORD dwRefreshRate;
    };
    DWORD dwAlphaBitDepth;
    DWORD dwReserved;
    PVOID lpSurface;
    DDCOLORKEY ddckCKDestOverlay;
    DDCOLORKEY ddckCKDestBlt;
    DDCOLORKEY ddckCKSrcOverlay;
    DDCOLORKEY ddckCKSrcBlt;
    DDPIXELFORMAT ddpfPixelFormat;
    DDSCAPS ddsCaps;
} DDSURFACEDESC, *LPDDSURFACEDESC;

typedef struct _DDARGB {
    BYTE blue;
    BYTE green;
    BYTE red;
    BYTE alpha;
} DDARGB, *LPDDARGB;

/* ---- Video memory & HAL caps -------------------------------------------- */

struct _VIDEOMEMORY {
    DWORD dwFlags;
    FLATPTR fpStart;
    union {
        FLATPTR fpEnd;
        DWORD   dwWidth;
    };
    DDSCAPS ddsCaps;
    DDSCAPS ddsCapsAlt;
    union {
        PVOID lpHeap;
        DWORD dwHeight;
    };
};

typedef struct _VIDEOMEMORYINFO {
    FLATPTR fpPrimary;
    DWORD   dwFlags;
    DWORD   dwDisplayWidth;
    DWORD   dwDisplayHeight;
    LONG    lDisplayPitch;
    DDPIXELFORMAT ddpfDisplay;
    DWORD   dwOffscreenAlign;
    DWORD   dwOverlayAlign;
    DWORD   dwTextureAlign;
    DWORD   dwZBufferAlign;
    DWORD   dwAlphaAlign;
    PVOID   pvPrimary;
} VIDEOMEMORYINFO, *LPVIDEOMEMORYINFO;

typedef struct _DDNTCORECAPS {
    DWORD   dwSize;
    DWORD   dwCaps;
    DWORD   dwCaps2;
    DWORD   dwCKeyCaps;
    DWORD   dwFXCaps;
    DWORD   dwFXAlphaCaps;
    DWORD   dwPalCaps;
    DWORD   dwSVCaps;
    DWORD   dwAlphaBltConstBitDepths;
    DWORD   dwAlphaBltPixelBitDepths;
    DWORD   dwAlphaBltSurfaceBitDepths;
    DWORD   dwAlphaOverlayConstBitDepths;
    DWORD   dwAlphaOverlayPixelBitDepths;
    DWORD   dwAlphaOverlaySurfaceBitDepths;
    DWORD   dwZBufferBitDepths;
    DWORD   dwVidMemTotal;
    DWORD   dwVidMemFree;
    DWORD   dwMaxVisibleOverlays;
    DWORD   dwCurrVisibleOverlays;
    DWORD   dwNumFourCCCodes;
    DWORD   dwAlignBoundarySrc;
    DWORD   dwAlignSizeSrc;
    DWORD   dwAlignBoundaryDest;
    DWORD   dwAlignSizeDest;
    DWORD   dwAlignStrideAlign;
    DWORD   dwRops[DD_ROP_SPACE];
    DDSCAPS ddsCaps;
    DWORD   dwMinOverlayStretch;
    DWORD   dwMaxOverlayStretch;
    DWORD   dwMinLiveVideoStretch;
    DWORD   dwMaxLiveVideoStretch;
    DWORD   dwMinHwCodecStretch;
    DWORD   dwMaxHwCodecStretch;
    DWORD   dwReserved1;
    DWORD   dwReserved2;
    DWORD   dwReserved3;
    DWORD   dwSVBCaps;
    DWORD   dwSVBCKeyCaps;
    DWORD   dwSVBFXCaps;
    DWORD   dwSVBRops[DD_ROP_SPACE];
    DWORD   dwVSBCaps;
    DWORD   dwVSBCKeyCaps;
    DWORD   dwVSBFXCaps;
    DWORD   dwVSBRops[DD_ROP_SPACE];
    DWORD   dwSSBCaps;
    DWORD   dwSSBCKeyCaps;
    DWORD   dwSSBFXCaps;
    DWORD   dwSSBRops[DD_ROP_SPACE];
    DWORD   dwMaxVideoPorts;
    DWORD   dwCurrVideoPorts;
    DWORD   dwSVBCaps2;
} DDNTCORECAPS, *PDDNTCORECAPS;

/* ---- Callback function pointer types ------------------------------------ */

typedef DWORD (APIENTRY *PDD_GETDRIVERINFO)(PDD_GETDRIVERINFODATA);
typedef DWORD (APIENTRY *PDD_DESTROYDRIVER)(PVOID);
typedef DWORD (APIENTRY *PDD_CREATESURFACE)(PDD_CREATESURFACEDATA);
typedef DWORD (APIENTRY *PDD_SETCOLORKEY)(PVOID);
typedef DWORD (APIENTRY *PDD_SETMODE)(PVOID);
typedef DWORD (APIENTRY *PDD_WAITFORVERTICALBLANK)(PDD_WAITFORVERTICALBLANKDATA);
typedef DWORD (APIENTRY *PDD_CANCREATESURFACE)(PDD_CANCREATESURFACEDATA);
typedef DWORD (APIENTRY *PDD_CREATEPALETTE)(PVOID);
typedef DWORD (APIENTRY *PDD_GETSCANLINE)(PVOID);
typedef DWORD (APIENTRY *PDD_MAPMEMORY)(PDD_MAPMEMORYDATA);

typedef DWORD (APIENTRY *PDD_SURFCB_DESTROYSURFACE)(PDD_DESTROYSURFACEDATA);
typedef DWORD (APIENTRY *PDD_SURFCB_FLIP)(PDD_FLIPDATA);
typedef DWORD (APIENTRY *PDD_SURFCB_SETCLIPLIST)(PVOID);
typedef DWORD (APIENTRY *PDD_SURFCB_LOCK)(PDD_LOCKDATA);
typedef DWORD (APIENTRY *PDD_SURFCB_UNLOCK)(PDD_UNLOCKDATA);
typedef DWORD (APIENTRY *PDD_SURFCB_BLT)(PDD_BLTDATA);
typedef DWORD (APIENTRY *PDD_SURFCB_SETCOLORKEY)(PVOID);
typedef DWORD (APIENTRY *PDD_SURFCB_ADDATTACHEDSURFACE)(PVOID);
typedef DWORD (APIENTRY *PDD_SURFCB_GETBLTSTATUS)(PDD_GETBLTSTATUSDATA);
typedef DWORD (APIENTRY *PDD_SURFCB_GETFLIPSTATUS)(PDD_GETFLIPSTATUSDATA);
typedef DWORD (APIENTRY *PDD_SURFCB_UPDATEOVERLAY)(PVOID);
typedef DWORD (APIENTRY *PDD_SURFCB_SETOVERLAYPOSITION)(PVOID);
typedef DWORD (APIENTRY *PDD_SURFCB_SETPALETTE)(PVOID);

typedef DWORD (APIENTRY *PDD_PALCB_DESTROYPALETTE)(PVOID);
typedef DWORD (APIENTRY *PDD_PALCB_SETENTRIES)(PVOID);

typedef DWORD (APIENTRY *PDD_ALPHABLT)(PVOID);
typedef DWORD (APIENTRY *PDD_CREATESURFACEEX)(PDD_CREATESURFACEEXDATA);
typedef DWORD (APIENTRY *PDD_GETDRIVERSTATE)(PDD_GETDRIVERSTATEDATA);
typedef DWORD (APIENTRY *PDD_DESTROYDDLOCAL)(PDD_DESTROYDDLOCALDATA);

/* ---- HAL info & callback tables ----------------------------------------- */

struct _DD_HALINFO {
    DWORD               dwSize;
    VIDEOMEMORYINFO     vmiData;
    DDNTCORECAPS        ddCaps;
    PDD_GETDRIVERINFO   GetDriverInfo;
    DWORD               dwFlags;
    LPVOID              lpD3DGlobalDriverData;
    LPVOID              lpD3DHALCallbacks;
    PDD_D3DBUFCALLBACKS lpD3DBufCallbacks;
};

struct _DD_CALLBACKS {
    DWORD                    dwSize;
    DWORD                    dwFlags;
    PDD_DESTROYDRIVER        DestroyDriver;
    PDD_CREATESURFACE        CreateSurface;
    PDD_SETCOLORKEY          SetColorKey;
    PDD_SETMODE              SetMode;
    PDD_WAITFORVERTICALBLANK WaitForVerticalBlank;
    PDD_CANCREATESURFACE     CanCreateSurface;
    PDD_CREATEPALETTE        CreatePalette;
    PDD_GETSCANLINE          GetScanLine;
    PDD_MAPMEMORY            MapMemory;
};

struct _DD_SURFACECALLBACKS {
    DWORD                         dwSize;
    DWORD                         dwFlags;
    PDD_SURFCB_DESTROYSURFACE     DestroySurface;
    PDD_SURFCB_FLIP               Flip;
    PDD_SURFCB_SETCLIPLIST        SetClipList;
    PDD_SURFCB_LOCK               Lock;
    PDD_SURFCB_UNLOCK             Unlock;
    PDD_SURFCB_BLT                Blt;
    PDD_SURFCB_SETCOLORKEY        SetColorKey;
    PDD_SURFCB_ADDATTACHEDSURFACE AddAttachedSurface;
    PDD_SURFCB_GETBLTSTATUS       GetBltStatus;
    PDD_SURFCB_GETFLIPSTATUS      GetFlipStatus;
    PDD_SURFCB_UPDATEOVERLAY      UpdateOverlay;
    PDD_SURFCB_SETOVERLAYPOSITION SetOverlayPosition;
    PVOID                         reserved4;
    PDD_SURFCB_SETPALETTE         SetPalette;
};

struct _DD_PALETTECALLBACKS {
    DWORD                   dwSize;
    DWORD                   dwFlags;
    PDD_PALCB_DESTROYPALETTE DestroyPalette;
    PDD_PALCB_SETENTRIES    SetEntries;
};

/* ---- DirectDraw object structs ------------------------------------------ */

struct _DD_DIRECTDRAW_GLOBAL {
    VOID      *dhpdev;
    ULONG_PTR  dwReserved1;
    ULONG_PTR  dwReserved2;
    PVOID      lpDDVideoPortCaps;
};

struct _DD_DIRECTDRAW_LOCAL {
    PDD_DIRECTDRAW_GLOBAL lpGbl;
};

struct _DD_SURFACE_MORE {
    DWORD     dwMipMapCount;
    PVOID     lpVideoPort;
    DWORD     dwOverlayFlags;
    DDSCAPSEX ddsCapsEx;
    DWORD     dwSurfaceHandle;
};

struct _DD_ATTACHLIST {
    PDD_ATTACHLIST    lpLink;
    PDD_SURFACE_LOCAL lpAttached;
};

struct _DD_SURFACE_GLOBAL {
    union {
        DWORD dwBlockSizeY;
        LONG  lSlicePitch;
    };
    union {
        PVOID lpVidMemHeap;
        DWORD dwBlockSizeX;
    };
    FLATPTR fpVidMem;
    union {
        LONG  lPitch;
        DWORD dwLinearSize;
    };
    LONG          yHint;
    LONG          xHint;
    DWORD         wHeight;
    DWORD         wWidth;
    ULONG_PTR     dwReserved1;
    DDPIXELFORMAT ddpfSurface;
    FLATPTR       fpHeapOffset;
    HANDLE        hCreatorProcess;
};

struct _DD_SURFACE_LOCAL {
    PDD_SURFACE_GLOBAL lpGbl;
    DWORD              dwFlags;
    DDSCAPS            ddsCaps;
    ULONG_PTR          dwReserved1;
    union {
        DDCOLORKEY ddckCKDestOverlay;
        DDCOLORKEY ddckCKDestBlt;
    };
    union {
        DDCOLORKEY ddckCKSrcOverlay;
        DDCOLORKEY ddckCKSrcBlt;
    };
    PDD_SURFACE_MORE   lpSurfMore;
    PDD_ATTACHLIST     lpAttachList;
    PDD_ATTACHLIST     lpAttachListFrom;
    RECT               rcOverlaySrc;
};

struct _DD_MISCELLANEOUS2CALLBACKS {
    DWORD               dwSize;
    DWORD               dwFlags;
    PDD_ALPHABLT        AlphaBlt;
    PDD_CREATESURFACEEX CreateSurfaceEx;
    PDD_GETDRIVERSTATE  GetDriverState;
    PDD_DESTROYDDLOCAL  DestroyDDLocal;
};

struct _DD_CREATESURFACEEXDATA {
    DWORD               dwFlags;
    PDD_DIRECTDRAW_LOCAL lpDDLcl;
    PDD_SURFACE_LOCAL   lpDDSLcl;
    HRESULT             ddRVal;
};

struct _DD_DESTROYDDLOCALDATA {
    DWORD               dwFlags;
    PDD_DIRECTDRAW_LOCAL pDDLcl;
};

struct _DD_GETDRIVERSTATEDATA {
    DWORD     dwFlags;
    union {
        ULONG_PTR dwhContext;
    };
    LPDWORD   lpdwStates;
    DWORD     dwLength;
    HRESULT   ddRVal;
};

/* ---- Callback data structs ---------------------------------------------- */

struct _DD_MAPMEMORYDATA {
    PDD_DIRECTDRAW_GLOBAL lpDD;
    BOOL                  bMap;
    HANDLE                hProcess;
    FLATPTR               fpProcess;
    HRESULT               ddRVal;
};

struct _DD_CANCREATESURFACEDATA {
    PDD_DIRECTDRAW_GLOBAL   lpDD;
    LPDDSURFACEDESC         lpDDSurfaceDesc;
    DWORD                   bIsDifferentPixelFormat;
    HRESULT                 ddRVal;
    PDD_CANCREATESURFACE    CanCreateSurface;
};

struct _DD_CREATESURFACEDATA {
    PDD_DIRECTDRAW_GLOBAL   lpDD;
    LPDDSURFACEDESC         lpDDSurfaceDesc;
    PDD_SURFACE_LOCAL      *lplpSList;
    DWORD                   dwSCnt;
    HRESULT                 ddRVal;
    PDD_CREATESURFACE       CreateSurface;
};

struct _DD_DESTROYSURFACEDATA {
    PDD_DIRECTDRAW_GLOBAL     lpDD;
    PDD_SURFACE_LOCAL         lpDDSurface;
    HRESULT                   ddRVal;
    PDD_SURFCB_DESTROYSURFACE DestroySurface;
};

struct _DD_WAITFORVERTICALBLANKDATA {
    PDD_DIRECTDRAW_GLOBAL    lpDD;
    DWORD                    dwFlags;
    DWORD                    bIsInVB;
    ULONG_PTR                hEvent;
    HRESULT                  ddRVal;
    PDD_WAITFORVERTICALBLANK WaitForVerticalBlank;
};

struct _DD_LOCKDATA {
    PDD_DIRECTDRAW_GLOBAL lpDD;
    PDD_SURFACE_LOCAL     lpDDSurface;
    DWORD                 bHasRect;
    RECTL                 rArea;
    LPVOID                lpSurfData;
    HRESULT               ddRVal;
    PDD_SURFCB_LOCK       Lock;
    DWORD                 dwFlags;
    FLATPTR               fpProcess;
};

struct _DD_UNLOCKDATA {
    PDD_DIRECTDRAW_GLOBAL lpDD;
    PDD_SURFACE_LOCAL     lpDDSurface;
    HRESULT               ddRVal;
    PDD_SURFCB_UNLOCK     Unlock;
};

struct _DD_BLTDATA {
    PDD_DIRECTDRAW_GLOBAL lpDD;
    PDD_SURFACE_LOCAL     lpDDDestSurface;
    RECTL                 rDest;
    PDD_SURFACE_LOCAL     lpDDSrcSurface;
    RECTL                 rSrc;
    DWORD                 dwFlags;
    DWORD                 dwROPFlags;
    DDBLTFX               bltFX;
    HRESULT               ddRVal;
    PDD_SURFCB_BLT        Blt;
    BOOL                  IsClipped;
    RECTL                 rOrigDest;
    RECTL                 rOrigSrc;
    DWORD                 dwRectCnt;
    LPRECT                prDestRects;
    DWORD                 dwAFlags;
    DDARGB                ddargbScaleFactors;
};

struct _DD_GETBLTSTATUSDATA {
    PDD_DIRECTDRAW_GLOBAL   lpDD;
    PDD_SURFACE_LOCAL       lpDDSurface;
    DWORD                   dwFlags;
    HRESULT                 ddRVal;
    PDD_SURFCB_GETBLTSTATUS GetBltStatus;
};

struct _DD_FLIPDATA {
    PDD_DIRECTDRAW_GLOBAL lpDD;
    PDD_SURFACE_LOCAL     lpSurfCurr;
    PDD_SURFACE_LOCAL     lpSurfTarg;
    DWORD                 dwFlags;
    HRESULT               ddRVal;
    PDD_SURFCB_FLIP       Flip;
    PDD_SURFACE_LOCAL     lpSurfCurrLeft;
    PDD_SURFACE_LOCAL     lpSurfTargLeft;
};

struct _DD_GETFLIPSTATUSDATA {
    PDD_DIRECTDRAW_GLOBAL    lpDD;
    PDD_SURFACE_LOCAL        lpDDSurface;
    DWORD                    dwFlags;
    HRESULT                  ddRVal;
    PDD_SURFCB_GETFLIPSTATUS GetFlipStatus;
};

struct _DD_GETDRIVERINFODATA {
    VOID   *dhpdev;
    DWORD   dwSize;
    DWORD   dwFlags;
    GUID    guidInfo;
    DWORD   dwExpectedSize;
    PVOID   lpvData;
    DWORD   dwActualSize;
    HRESULT ddRVal;
};

typedef struct _DD_GETDRIVERINFO2DATA {
    DWORD dwReserved;
    DWORD dwMagic;
    DWORD dwType;
    DWORD dwExpectedSize;
} DD_GETDRIVERINFO2DATA, *PDD_GETDRIVERINFO2DATA;

typedef struct _DD_GETFORMATCOUNTDATA {
    DD_GETDRIVERINFO2DATA gdi2;
    DWORD                 dwFormatCount;
    DWORD                 dwReserved;
} DD_GETFORMATCOUNTDATA, *PDD_GETFORMATCOUNTDATA;

typedef struct _DD_GETFORMATDATA {
    DD_GETDRIVERINFO2DATA gdi2;
    DWORD                 dwFormatIndex;
    DDPIXELFORMAT         format;
} DD_GETFORMATDATA, *PDD_GETFORMATDATA;

/* ---- Compile-time ABI verification (vs XP x64 dxg.sys & NT5 WDK) -------- */

_Static_assert(sizeof(DDPIXELFORMAT) == 0x20, "DDPIXELFORMAT size mismatch");
_Static_assert(sizeof(DDNTCORECAPS) == 0x13C, "DDNTCORECAPS size mismatch");
_Static_assert(sizeof(DD_GETDRIVERINFO2DATA) == 0x10, "DD_GETDRIVERINFO2DATA size mismatch");
_Static_assert(sizeof(DD_GETFORMATCOUNTDATA) == 0x18, "DD_GETFORMATCOUNTDATA size mismatch");
_Static_assert(offsetof(DD_GETFORMATCOUNTDATA, dwFormatCount) == 0x10, "DD_GETFORMATCOUNTDATA.dwFormatCount offset");
_Static_assert(sizeof(DD_GETFORMATDATA) == 0x34, "DD_GETFORMATDATA size mismatch");
_Static_assert(offsetof(DD_GETFORMATDATA, dwFormatIndex) == 0x10, "DD_GETFORMATDATA.dwFormatIndex offset");
_Static_assert(offsetof(DD_GETFORMATDATA, format) == 0x14, "DD_GETFORMATDATA.format offset");

#ifdef _WIN64
_Static_assert(sizeof(VIDEOMEMORY) == 0x28, "VIDEOMEMORY x64 size mismatch");
_Static_assert(sizeof(VIDEOMEMORYINFO) == 0x58, "VIDEOMEMORYINFO x64 size mismatch");
_Static_assert(sizeof(DD_HALINFO) == 0x1C8, "DD_HALINFO x64 size mismatch");
_Static_assert(offsetof(DD_HALINFO, vmiData) == 0x08, "DD_HALINFO.vmiData x64 offset");
_Static_assert(offsetof(DD_HALINFO, vmiData.pvPrimary) == 0x58, "DD_HALINFO.vmiData.pvPrimary x64 offset");
_Static_assert(offsetof(DD_HALINFO, ddCaps) == 0x60, "DD_HALINFO.ddCaps x64 offset");
_Static_assert(offsetof(DD_HALINFO, GetDriverInfo) == 0x1A0, "DD_HALINFO.GetDriverInfo x64 offset");
_Static_assert(offsetof(DD_HALINFO, dwFlags) == 0x1A8, "DD_HALINFO.dwFlags x64 offset");
_Static_assert(sizeof(DD_CALLBACKS) == 0x50, "DD_CALLBACKS x64 size mismatch");
_Static_assert(offsetof(DD_CALLBACKS, MapMemory) == 0x48, "DD_CALLBACKS.MapMemory x64 offset");
_Static_assert(sizeof(DD_SURFACECALLBACKS) == 0x78, "DD_SURFACECALLBACKS x64 size mismatch");
_Static_assert(offsetof(DD_SURFACECALLBACKS, Blt) == 0x30, "DD_SURFACECALLBACKS.Blt x64 offset");
_Static_assert(offsetof(DD_SURFACECALLBACKS, GetBltStatus) == 0x48, "DD_SURFACECALLBACKS.GetBltStatus x64 offset");
_Static_assert(sizeof(DD_PALETTECALLBACKS) == 0x18, "DD_PALETTECALLBACKS x64 size mismatch");
_Static_assert(offsetof(DD_SURFACE_GLOBAL, fpVidMem) == 0x10, "DD_SURFACE_GLOBAL.fpVidMem x64 offset");
_Static_assert(offsetof(DD_SURFACE_GLOBAL, lPitch) == 0x18, "DD_SURFACE_GLOBAL.lPitch x64 offset");
_Static_assert(offsetof(DD_SURFACE_GLOBAL, ddpfSurface) == 0x38, "DD_SURFACE_GLOBAL.ddpfSurface x64 offset");
_Static_assert(offsetof(DD_SURFACE_LOCAL, dwFlags) == 0x08, "DD_SURFACE_LOCAL.dwFlags x64 offset");
_Static_assert(offsetof(DD_SURFACE_LOCAL, ddsCaps) == 0x0C, "DD_SURFACE_LOCAL.ddsCaps x64 offset");
_Static_assert(offsetof(DD_MAPMEMORYDATA, bMap) == 0x08, "DD_MAPMEMORYDATA.bMap x64 offset");
_Static_assert(offsetof(DD_MAPMEMORYDATA, hProcess) == 0x10, "DD_MAPMEMORYDATA.hProcess x64 offset");
_Static_assert(offsetof(DD_MAPMEMORYDATA, fpProcess) == 0x18, "DD_MAPMEMORYDATA.fpProcess x64 offset");
_Static_assert(offsetof(DD_MAPMEMORYDATA, ddRVal) == 0x20, "DD_MAPMEMORYDATA.ddRVal x64 offset");
_Static_assert(offsetof(DD_LOCKDATA, rArea) == 0x14, "DD_LOCKDATA.rArea x64 offset");
_Static_assert(offsetof(DD_LOCKDATA, lpSurfData) == 0x28, "DD_LOCKDATA.lpSurfData x64 offset");
_Static_assert(offsetof(DD_LOCKDATA, ddRVal) == 0x30, "DD_LOCKDATA.ddRVal x64 offset");
_Static_assert(sizeof(DDBLTFX) == 0x80, "DDBLTFX x64 size mismatch");
_Static_assert(offsetof(DD_BLTDATA, rDest) == 0x10, "DD_BLTDATA.rDest x64 offset");
_Static_assert(offsetof(DD_BLTDATA, ddRVal) == 0xC0, "DD_BLTDATA.ddRVal x64 offset");
_Static_assert(offsetof(DD_GETBLTSTATUSDATA, ddRVal) == 0x14, "DD_GETBLTSTATUSDATA.ddRVal x64 offset");
_Static_assert(offsetof(DD_WAITFORVERTICALBLANKDATA, ddRVal) == 0x18, "DD_WAITFORVERTICALBLANKDATA.ddRVal x64 offset");
_Static_assert(offsetof(DD_FLIPDATA, lpSurfTarg) == 0x10, "DD_FLIPDATA.lpSurfTarg x64 offset");
_Static_assert(offsetof(DD_FLIPDATA, dwFlags) == 0x18, "DD_FLIPDATA.dwFlags x64 offset");
_Static_assert(offsetof(DD_FLIPDATA, ddRVal) == 0x1C, "DD_FLIPDATA.ddRVal x64 offset");
_Static_assert(offsetof(DD_FLIPDATA, lpSurfCurrLeft) == 0x28, "DD_FLIPDATA.lpSurfCurrLeft x64 offset");
_Static_assert(offsetof(DD_GETFLIPSTATUSDATA, ddRVal) == 0x14, "DD_GETFLIPSTATUSDATA.ddRVal x64 offset");
_Static_assert(sizeof(DD_GETDRIVERINFODATA) == 0x38, "DD_GETDRIVERINFODATA x64 size mismatch");
_Static_assert(offsetof(DD_GETDRIVERINFODATA, dwSize) == 0x08, "DD_GETDRIVERINFODATA.dwSize x64 offset");
_Static_assert(offsetof(DD_GETDRIVERINFODATA, guidInfo) == 0x10, "DD_GETDRIVERINFODATA.guidInfo x64 offset");
_Static_assert(offsetof(DD_GETDRIVERINFODATA, dwExpectedSize) == 0x20, "DD_GETDRIVERINFODATA.dwExpectedSize x64 offset");
_Static_assert(offsetof(DD_GETDRIVERINFODATA, lpvData) == 0x28, "DD_GETDRIVERINFODATA.lpvData x64 offset");
_Static_assert(offsetof(DD_GETDRIVERINFODATA, dwActualSize) == 0x30, "DD_GETDRIVERINFODATA.dwActualSize x64 offset");
_Static_assert(sizeof(DDSURFACEDESC) == 0x78, "DDSURFACEDESC x64 size mismatch");
_Static_assert(sizeof(DD_SURFACE_LOCAL) == 0x50, "DD_SURFACE_LOCAL x64 size mismatch");
_Static_assert(offsetof(DD_SURFACE_LOCAL, lpSurfMore) == 0x28, "DD_SURFACE_LOCAL.lpSurfMore x64 offset");
_Static_assert(sizeof(DD_SURFACE_MORE) == 0x28, "DD_SURFACE_MORE x64 size mismatch");
_Static_assert(offsetof(DD_SURFACE_MORE, dwSurfaceHandle) == 0x20, "DD_SURFACE_MORE.dwSurfaceHandle x64 offset");
_Static_assert(sizeof(DD_ATTACHLIST) == 0x10, "DD_ATTACHLIST x64 size mismatch");
_Static_assert(offsetof(DD_ATTACHLIST, lpLink) == 0x00, "DD_ATTACHLIST.lpLink x64 offset");
_Static_assert(offsetof(DD_ATTACHLIST, lpAttached) == 0x08, "DD_ATTACHLIST.lpAttached x64 offset");
_Static_assert(sizeof(DD_MISCELLANEOUS2CALLBACKS) == 0x28, "DD_MISCELLANEOUS2CALLBACKS x64 size mismatch");
_Static_assert(sizeof(DD_CREATESURFACEEXDATA) == 0x20, "DD_CREATESURFACEEXDATA x64 size mismatch");
_Static_assert(sizeof(DD_DESTROYDDLOCALDATA) == 0x10, "DD_DESTROYDDLOCALDATA x64 size mismatch");
_Static_assert(offsetof(DD_GETDRIVERINFODATA, ddRVal) == 0x34, "DD_GETDRIVERINFODATA.ddRVal x64 offset");
#else
_Static_assert(sizeof(DDSURFACEDESC) == 0x6C, "DDSURFACEDESC x86 size mismatch");
_Static_assert(sizeof(DD_SURFACE_LOCAL) == 0x3C, "DD_SURFACE_LOCAL x86 size mismatch");
_Static_assert(offsetof(DD_SURFACE_LOCAL, lpSurfMore) == 0x20, "DD_SURFACE_LOCAL.lpSurfMore x86 offset");
_Static_assert(sizeof(DD_SURFACE_MORE) == 0x1C, "DD_SURFACE_MORE x86 size mismatch");
_Static_assert(offsetof(DD_SURFACE_MORE, dwSurfaceHandle) == 0x18, "DD_SURFACE_MORE.dwSurfaceHandle x86 offset");
_Static_assert(sizeof(DD_ATTACHLIST) == 0x08, "DD_ATTACHLIST x86 size mismatch");
_Static_assert(offsetof(DD_ATTACHLIST, lpLink) == 0x00, "DD_ATTACHLIST.lpLink x86 offset");
_Static_assert(offsetof(DD_ATTACHLIST, lpAttached) == 0x04, "DD_ATTACHLIST.lpAttached x86 offset");
_Static_assert(sizeof(DD_MISCELLANEOUS2CALLBACKS) == 0x18, "DD_MISCELLANEOUS2CALLBACKS x86 size mismatch");
_Static_assert(sizeof(DD_CREATESURFACEEXDATA) == 0x10, "DD_CREATESURFACEEXDATA x86 size mismatch");
_Static_assert(sizeof(DD_DESTROYDDLOCALDATA) == 0x08, "DD_DESTROYDDLOCALDATA x86 size mismatch");
_Static_assert(sizeof(VIDEOMEMORY) == 0x18, "VIDEOMEMORY x86 size mismatch");
_Static_assert(sizeof(VIDEOMEMORYINFO) == 0x4C, "VIDEOMEMORYINFO x86 size mismatch");
_Static_assert(sizeof(DD_HALINFO) == 0x1A0, "DD_HALINFO x86 size mismatch");
_Static_assert(sizeof(DD_CALLBACKS) == 0x2C, "DD_CALLBACKS x86 size mismatch");
_Static_assert(sizeof(DD_SURFACECALLBACKS) == 0x40, "DD_SURFACECALLBACKS x86 size mismatch");
_Static_assert(sizeof(DD_PALETTECALLBACKS) == 0x10, "DD_PALETTECALLBACKS x86 size mismatch");
_Static_assert(sizeof(DDBLTFX) == 0x64, "DDBLTFX x86 size mismatch");
_Static_assert(sizeof(DD_GETDRIVERINFODATA) == 0x2C, "DD_GETDRIVERINFODATA x86 size mismatch");
#endif

#ifdef __cplusplus
}
#endif

#endif /* _DDRAWINT_H_ */
