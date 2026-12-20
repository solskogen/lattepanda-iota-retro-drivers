/*
 * d3dnthal.h - Self-contained NT5 / Windows 2000 / XP / XP x64 Direct3D DDI
 *              header for freestanding display drivers (igfx2kd.dll).
 *
 * When included early by MinGW-w64 <winddi.h> (before <ddrawint.h>), it
 * emits only the forward typedefs that <winddi.h> needs. Re-include after
 * <ddrawint.h> to get the full Direct3D DDI structs, constants, and
 * compile-time ABI assertions verified against Windows XP x64 dxg.sys.
 *
 * Note: D3DVALUE fields are typed as DWORD (raw IEEE-754 float32 bits) so
 * kernel-mode C never touches x87/SSE floating-point registers.
 */
#ifndef _D3DNTHAL_H_STUB_
#define _D3DNTHAL_H_STUB_

typedef struct _D3DNTHAL_GLOBALDRIVERDATA D3DNTHAL_GLOBALDRIVERDATA, *LPD3DNTHAL_GLOBALDRIVERDATA;
typedef struct _D3DNTHAL_CALLBACKS        D3DNTHAL_CALLBACKS, *LPD3DNTHAL_CALLBACKS;

#endif /* _D3DNTHAL_H_STUB_ */

#if defined(_DDRAWINT_H_) && !defined(_D3DNTHAL_FULL_H_)
#define _D3DNTHAL_FULL_H_

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Return codes ------------------------------------------------------- */

#ifndef D3D_OK
#define D3D_OK                        ((HRESULT)0L)
#endif
#ifndef D3DERR_COMMAND_UNPARSED
#define D3DERR_COMMAND_UNPARSED       ((HRESULT)0x88760384L)
#endif
#ifndef D3DERR_TOOMANYOPERATIONS
#define D3DERR_TOOMANYOPERATIONS      ((HRESULT)0x8876081DL)
#endif
#ifndef D3DERR_UNSUPPORTEDCOLOROPERATION
#define D3DERR_UNSUPPORTEDCOLOROPERATION ((HRESULT)0x88760819L)
#endif
#ifndef D3DERR_UNSUPPORTEDALPHAOPERATION
#define D3DERR_UNSUPPORTEDALPHAOPERATION ((HRESULT)0x8876081CL)
#endif
#ifndef D3DERR_UNSUPPORTEDCOLORARG
#define D3DERR_UNSUPPORTEDCOLORARG    ((HRESULT)0x8876081AL)
#endif
#ifndef D3DERR_UNSUPPORTEDALPHAARG
#define D3DERR_UNSUPPORTEDALPHAARG    ((HRESULT)0x8876081BL)
#endif
#ifndef D3DERR_INVALIDCALL
#define D3DERR_INVALIDCALL            ((HRESULT)0x8876086CL)
#endif
#ifndef D3DERR_WRONGTEXTUREFORMAT
#define D3DERR_WRONGTEXTUREFORMAT     ((HRESULT)0x88760818L)
#endif

/* ---- Raw IEEE-754 float32 bit constants --------------------------------- */

#define IGFX_F32_ZERO                 0x00000000UL
#define IGFX_F32_ONE                  0x3F800000UL
#define IGFX_F32_16384                0x46800000UL

/* ---- Device description flags & caps ------------------------------------ */

#define D3DDD_COLORMODEL              0x00000001UL
#define D3DDD_DEVCAPS                 0x00000002UL
#define D3DDD_TRANSFORMCAPS           0x00000004UL
#define D3DDD_LIGHTINGCAPS            0x00000008UL
#define D3DDD_BCLIPPING               0x00000010UL
#define D3DDD_LINECAPS                0x00000020UL
#define D3DDD_TRICAPS                 0x00000040UL
#define D3DDD_DEVICERENDERBITDEPTH    0x00000080UL
#define D3DDD_DEVICEZBUFFERBITDEPTH   0x00000100UL
#define D3DDD_MAXBUFFERSIZE           0x00000200UL
#define D3DDD_MAXVERTEXCOUNT          0x00000400UL

#define D3DCOLOR_RGB                  0x00000002UL

#define D3DDEVCAPS_FLOATTLVERTEX      0x00000001UL
#define D3DDEVCAPS_EXECUTESYSTEMMEMORY 0x00000010UL
#define D3DDEVCAPS_TLVERTEXSYSTEMMEMORY 0x00000040UL
#define D3DDEVCAPS_TEXTURESYSTEMMEMORY 0x00000100UL
#define D3DDEVCAPS_TEXTUREVIDEOMEMORY 0x00000200UL
#define D3DDEVCAPS_DRAWPRIMTLVERTEX   0x00000400UL
#define D3DDEVCAPS_CANRENDERAFTERFLIP 0x00000800UL
#define D3DDEVCAPS_DRAWPRIMITIVES2    0x00002000UL
#define D3DDEVCAPS_DRAWPRIMITIVES2EX  0x00008000UL

/* D3DPCMPCAPS_* */
#define D3DPCMPCAPS_NEVER             0x00000001UL
#define D3DPCMPCAPS_LESS              0x00000002UL
#define D3DPCMPCAPS_EQUAL             0x00000004UL
#define D3DPCMPCAPS_LESSEQUAL         0x00000008UL
#define D3DPCMPCAPS_GREATER           0x00000010UL
#define D3DPCMPCAPS_NOTEQUAL          0x00000020UL
#define D3DPCMPCAPS_GREATEREQUAL      0x00000040UL
#define D3DPCMPCAPS_ALWAYS            0x00000080UL
#define D3DPCMPCAPS_ALL               0x000000FFUL

/* D3DPMISCCAPS_* */
#define D3DPMISCCAPS_CULLNONE         0x00000010UL
#define D3DPMISCCAPS_CULLCW           0x00000020UL
#define D3DPMISCCAPS_CULLCCW          0x00000040UL
#define D3DPMISCCAPS_CONFORMANT       0x00000008UL

/* D3DPRASTERCAPS_* */
#define D3DPRASTERCAPS_DITHER         0x00000001UL
#define D3DPRASTERCAPS_ZTEST          0x00000010UL
#define D3DPRASTERCAPS_SUBPIXEL       0x00000020UL

/* D3DPSHADECAPS_* */
#define D3DPSHADECAPS_COLORFLATRGB    0x00000002UL
#define D3DPSHADECAPS_COLORGOURAUDRGB 0x00000008UL
#define D3DPSHADECAPS_SPECULARFLATRGB 0x00000080UL
#define D3DPSHADECAPS_SPECULARGOURAUDRGB 0x00000200UL
#define D3DPSHADECAPS_ALPHAFLATBLEND  0x00001000UL
#define D3DPSHADECAPS_ALPHAGOURAUDBLEND 0x00004000UL

/* D3DPTEXTURECAPS_* */
#define D3DPTEXTURECAPS_PERSPECTIVE   0x00000001UL
#define D3DPTEXTURECAPS_POW2          0x00000002UL
#define D3DPTEXTURECAPS_ALPHA         0x00000004UL
#define D3DPTEXTURECAPS_TRANSPARENCY  0x00000008UL
#define D3DPTEXTURECAPS_BORDER        0x00000010UL

/* D3DPTFILTERCAPS_* */
#define D3DPTFILTERCAPS_NEAREST       0x00000001UL
#define D3DPTFILTERCAPS_LINEAR        0x00000002UL
#define D3DPTFILTERCAPS_MINFPOINT     0x00000100UL
#define D3DPTFILTERCAPS_MINFLINEAR    0x00000200UL
#define D3DPTFILTERCAPS_MAGFPOINT     0x01000000UL
#define D3DPTFILTERCAPS_MAGFLINEAR    0x02000000UL

/* D3DPTBLENDCAPS_* */
#define D3DPTBLENDCAPS_DECAL          0x00000001UL
#define D3DPTBLENDCAPS_MODULATE       0x00000002UL
#define D3DPTBLENDCAPS_MODULATEALPHA  0x00000008UL
#define D3DPTBLENDCAPS_COPY           0x00000040UL

/* D3DPTADDRESSCAPS_* */
#define D3DPTADDRESSCAPS_WRAP         0x00000001UL
#define D3DPTADDRESSCAPS_MIRROR       0x00000002UL
#define D3DPTADDRESSCAPS_CLAMP        0x00000004UL
#define D3DPTADDRESSCAPS_BORDER       0x00000008UL
#define D3DPTADDRESSCAPS_INDEPENDENTUV 0x00000010UL

/* D3DPBLENDCAPS_* */
#define D3DPBLENDCAPS_ZERO            0x00000001UL
#define D3DPBLENDCAPS_ONE             0x00000002UL
#define D3DPBLENDCAPS_SRCCOLOR        0x00000004UL
#define D3DPBLENDCAPS_INVSRCCOLOR     0x00000008UL
#define D3DPBLENDCAPS_SRCALPHA        0x00000010UL
#define D3DPBLENDCAPS_INVSRCALPHA     0x00000020UL
#define D3DPBLENDCAPS_DESTALPHA       0x00000040UL
#define D3DPBLENDCAPS_INVDESTALPHA    0x00000080UL
#define D3DPBLENDCAPS_DESTCOLOR       0x00000100UL
#define D3DPBLENDCAPS_INVDESTCOLOR    0x00000200UL
#define D3DPBLENDCAPS_SRCALPHASAT     0x00000400UL
#define D3DPBLENDCAPS_ALL             0x000007FFUL

/* D3DTEXOPCAPS_* */
#define D3DTEXOPCAPS_DISABLE          0x00000001UL
#define D3DTEXOPCAPS_SELECTARG1       0x00000002UL
#define D3DTEXOPCAPS_SELECTARG2       0x00000004UL
#define D3DTEXOPCAPS_MODULATE         0x00000008UL
#define D3DTEXOPCAPS_MODULATE2X       0x00000010UL
#define D3DTEXOPCAPS_MODULATE4X       0x00000020UL
#define D3DTEXOPCAPS_ADD              0x00000040UL
#define D3DTEXOPCAPS_ADDSIGNED        0x00000080UL
#define D3DTEXOPCAPS_SUBTRACT         0x00000200UL
#define D3DTEXOPCAPS_BLENDDIFFUSEALPHA 0x00000800UL
#define D3DTEXOPCAPS_BLENDTEXTUREALPHA 0x00001000UL
#define D3DTEXOPCAPS_BLENDFACTORALPHA 0x00002000UL

/* D3DFVFCAPS_* */
#define D3DFVFCAPS_TEXCOORDCOUNTMASK  0x0000FFFFUL

/* D3DHAL_CALLBACKS3 flags (bit 1 = 0x2 is lpvReserved) */
#define D3DNTHAL3_CLEAR2              0x00000001UL
#define D3DNTHAL3_VALIDATETEXTURESTAGESTATE 0x00000004UL
#define D3DNTHAL3_DRAWPRIMITIVES2     0x00000008UL

/* ---- FVF flags ---------------------------------------------------------- */

#define D3DFVF_POSITION_MASK          0x0000000EUL
#define D3DFVF_XYZ                    0x00000002UL
#define D3DFVF_XYZRHW                 0x00000004UL
#define D3DFVF_NORMAL                 0x00000010UL
#define D3DFVF_RESERVED1              0x00000020UL
#define D3DFVF_DIFFUSE                0x00000040UL
#define D3DFVF_SPECULAR               0x00000080UL
#define D3DFVF_TEXCOUNT_MASK          0x00000F00UL
#define D3DFVF_TEXCOUNT_SHIFT         8

/* ---- DP2 opcodes & flags ------------------------------------------------ */

#define D3DHALDP2_USERMEMVERTICES     0x00000001UL
#define D3DHALDP2_EXECUTEBUFFER       0x00000002UL
#define D3DHALDP2_SWAPVERTEXBUFFER    0x00000004UL
#define D3DHALDP2_SWAPCOMMANDBUFFER   0x00000008UL
#define D3DHALDP2_REQVERTEXBUFSIZE    0x00000010UL
#define D3DHALDP2_REQCOMMANDBUFSIZE   0x00000020UL
#define D3DHALDP2_VIDMEMVERTEXBUF     0x00000040UL
#define D3DHALDP2_VIDMEMCOMMANDBUF    0x00000080UL

#define D3DDP2OP_POINTS               1
#define D3DDP2OP_INDEXEDLINELIST      2
#define D3DDP2OP_INDEXEDTRIANGLELIST  3
#define D3DDP2OP_RENDERSTATE          8
#define D3DDP2OP_LINELIST             15
#define D3DDP2OP_LINESTRIP            16
#define D3DDP2OP_INDEXEDLINESTRIP     17
#define D3DDP2OP_TRIANGLELIST         18
#define D3DDP2OP_TRIANGLESTRIP        19
#define D3DDP2OP_INDEXEDTRIANGLESTRIP 20
#define D3DDP2OP_TRIANGLEFAN          21
#define D3DDP2OP_INDEXEDTRIANGLEFAN   22
#define D3DDP2OP_TRIANGLEFAN_IMM      23
#define D3DDP2OP_LINELIST_IMM         24
#define D3DDP2OP_TEXTURESTAGESTATE    25
#define D3DDP2OP_INDEXEDTRIANGLELIST2 26
#define D3DDP2OP_INDEXEDLINELIST2     27
#define D3DDP2OP_VIEWPORTINFO         28
#define D3DDP2OP_WINFO                29
#define D3DDP2OP_SETPALETTE           30
#define D3DDP2OP_UPDATEPALETTE        31
#define D3DDP2OP_ZRANGE               32
#define D3DDP2OP_SETMATERIAL          33
#define D3DDP2OP_SETLIGHT             34
#define D3DDP2OP_CREATELIGHT          35
#define D3DDP2OP_SETTRANSFORM         36
#define D3DDP2OP_TEXBLT               38
#define D3DDP2OP_STATESET             39
#define D3DDP2OP_SETPRIORITY          40
#define D3DDP2OP_SETRENDERTARGET      41
#define D3DDP2OP_CLEAR                42
#define D3DDP2OP_SETTEXLOD            43
#define D3DDP2OP_SETCLIPPLANE         44

/* ---- Clear flags -------------------------------------------------------- */

#define D3DCLEAR_TARGET               0x00000001UL
#define D3DCLEAR_ZBUFFER              0x00000002UL
#define D3DCLEAR_STENCIL              0x00000004UL

/* ---- Render state enums ------------------------------------------------- */

#define D3DRENDERSTATE_ZENABLE           7UL
#define D3DRENDERSTATE_FILLMODE          8UL
#define D3DRENDERSTATE_SHADEMODE         9UL
#define D3DRENDERSTATE_ZWRITEENABLE      14UL
#define D3DRENDERSTATE_ALPHATESTENABLE   15UL
#define D3DRENDERSTATE_SRCBLEND          19UL
#define D3DRENDERSTATE_DESTBLEND         20UL
#define D3DRENDERSTATE_CULLMODE          22UL
#define D3DRENDERSTATE_ZFUNC             23UL
#define D3DRENDERSTATE_ALPHAREF          24UL
#define D3DRENDERSTATE_ALPHAFUNC         25UL
#define D3DRENDERSTATE_DITHERENABLE      26UL
#define D3DRENDERSTATE_ALPHABLENDENABLE  27UL
#define D3DRENDERSTATE_SPECULARENABLE    29UL
#define D3DRENDERSTATE_TEXTUREFACTOR     60UL

/* Fill / Shade / Cull */
#define D3DFILL_POINT                 1UL
#define D3DFILL_WIREFRAME             2UL
#define D3DFILL_SOLID                 3UL

#define D3DSHADE_FLAT                 1UL
#define D3DSHADE_GOURAUD              2UL

#define D3DCULL_NONE                  1UL
#define D3DCULL_CW                    2UL
#define D3DCULL_CCW                   3UL

/* Blend factors */
#define D3DBLEND_ZERO                 1UL
#define D3DBLEND_ONE                  2UL
#define D3DBLEND_SRCCOLOR             3UL
#define D3DBLEND_INVSRCCOLOR          4UL
#define D3DBLEND_SRCALPHA             5UL
#define D3DBLEND_INVSRCALPHA          6UL
#define D3DBLEND_DESTALPHA            7UL
#define D3DBLEND_INVDESTALPHA         8UL
#define D3DBLEND_DESTCOLOR            9UL
#define D3DBLEND_INVDESTCOLOR         10UL
#define D3DBLEND_SRCALPHASAT          11UL

/* Compare functions */
#define D3DCMP_NEVER                  1UL
#define D3DCMP_LESS                   2UL
#define D3DCMP_EQUAL                  3UL
#define D3DCMP_LESSEQUAL              4UL
#define D3DCMP_GREATER                5UL
#define D3DCMP_NOTEQUAL               6UL
#define D3DCMP_GREATEREQUAL           7UL
#define D3DCMP_ALWAYS                 8UL

/* Texture address modes */
#define D3DTADDRESS_WRAP              1UL
#define D3DTADDRESS_MIRROR            2UL
#define D3DTADDRESS_CLAMP             3UL
#define D3DTADDRESS_BORDER            4UL

/* Texture stage states */
#define D3DTSS_TEXTUREMAP             0UL
#define D3DTSS_COLOROP                1UL
#define D3DTSS_COLORARG1              2UL
#define D3DTSS_COLORARG2              3UL
#define D3DTSS_ALPHAOP                4UL
#define D3DTSS_ALPHAARG1              5UL
#define D3DTSS_ALPHAARG2              6UL
#define D3DTSS_ADDRESS                12UL
#define D3DTSS_ADDRESSU               13UL
#define D3DTSS_ADDRESSV               14UL
#define D3DTSS_BORDERCOLOR            15UL
#define D3DTSS_MAGFILTER              16UL
#define D3DTSS_MINFILTER              17UL

/* Texture ops */
#define D3DTOP_DISABLE                1UL
#define D3DTOP_SELECTARG1             2UL
#define D3DTOP_SELECTARG2             3UL
#define D3DTOP_MODULATE               4UL
#define D3DTOP_MODULATE2X             5UL
#define D3DTOP_MODULATE4X             6UL
#define D3DTOP_ADD                    7UL
#define D3DTOP_ADDSIGNED              8UL
#define D3DTOP_SUBTRACT               10UL
#define D3DTOP_BLENDDIFFUSEALPHA      12UL
#define D3DTOP_BLENDTEXTUREALPHA      13UL
#define D3DTOP_BLENDFACTORALPHA       14UL

/* Texture args */
#define D3DTA_SELECTMASK              0x0FUL
#define D3DTA_DIFFUSE                 0x00UL
#define D3DTA_CURRENT                 0x01UL
#define D3DTA_TEXTURE                 0x02UL
#define D3DTA_TFACTOR                 0x03UL
#define D3DTA_SPECULAR                0x04UL
#define D3DTA_COMPLEMENT              0x10UL
#define D3DTA_ALPHAREPLICATE          0x20UL

/* ---- Device caps structs ------------------------------------------------ */

typedef struct _D3DTRANSFORMCAPS {
    DWORD dwSize;
    DWORD dwCaps;
} D3DTRANSFORMCAPS;

typedef struct _D3DLIGHTINGCAPS {
    DWORD dwSize;
    DWORD dwCaps;
    DWORD dwLightingModel;
    DWORD dwNumLights;
} D3DLIGHTINGCAPS;

typedef struct _D3DPRIMCAPS {
    DWORD dwSize;
    DWORD dwMiscCaps;
    DWORD dwRasterCaps;
    DWORD dwZCmpCaps;
    DWORD dwSrcBlendCaps;
    DWORD dwDestBlendCaps;
    DWORD dwAlphaCmpCaps;
    DWORD dwShadeCaps;
    DWORD dwTextureCaps;
    DWORD dwTextureFilterCaps;
    DWORD dwTextureBlendCaps;
    DWORD dwTextureAddressCaps;
    DWORD dwStippleWidth;
    DWORD dwStippleHeight;
} D3DPRIMCAPS;

typedef struct _D3DDEVICEDESC_V1 {
    DWORD            dwSize;
    DWORD            dwFlags;
    DWORD            dcmColorModel;
    DWORD            dwDevCaps;
    D3DTRANSFORMCAPS dtcTransformCaps;
    BOOL             bClipping;
    D3DLIGHTINGCAPS  dlcLightingCaps;
    D3DPRIMCAPS      dpcLineCaps;
    D3DPRIMCAPS      dpcTriCaps;
    DWORD            dwDeviceRenderBitDepth;
    DWORD            dwDeviceZBufferBitDepth;
    DWORD            dwMaxBufferSize;
    DWORD            dwMaxVertexCount;
} D3DDEVICEDESC_V1;

struct _D3DNTHAL_GLOBALDRIVERDATA {
    DWORD            dwSize;
    D3DDEVICEDESC_V1 hwCaps;
    DWORD            dwNumVertices;
    DWORD            dwNumClipVertices;
    DWORD            dwNumTextureFormats;
    LPDDSURFACEDESC  lpTextureFormats;
};

typedef struct _D3DNTHAL_D3DEXTENDEDCAPS {
    DWORD dwSize;
    /* DX5 */
    DWORD dwMinTextureWidth, dwMaxTextureWidth;
    DWORD dwMinTextureHeight, dwMaxTextureHeight;
    DWORD dwMinStippleWidth, dwMaxStippleWidth;
    DWORD dwMinStippleHeight, dwMaxStippleHeight;
    /* DX6 */
    DWORD dwMaxTextureRepeat;
    DWORD dwMaxTextureAspectRatio;
    DWORD dwMaxAnisotropy;
    DWORD dvGuardBandLeft;
    DWORD dvGuardBandTop;
    DWORD dvGuardBandRight;
    DWORD dvGuardBandBottom;
    DWORD dvExtentsAdjust;
    DWORD dwStencilCaps;
    DWORD dwFVFCaps;
    DWORD dwTextureOpCaps;
    WORD  wMaxTextureBlendStages;
    WORD  wMaxSimultaneousTextures;
    /* DX7 */
    DWORD dwMaxActiveLights;
    DWORD dvMaxVertexW;
    WORD  wMaxUserClipPlanes;
    WORD  wMaxVertexBlendMatrices;
    DWORD dwVertexProcessingCaps;
    DWORD dwReserved1;
    DWORD dwReserved2;
    DWORD dwReserved3;
    DWORD dwReserved4;
} D3DNTHAL_D3DEXTENDEDCAPS, *LPD3DNTHAL_D3DEXTENDEDCAPS;

/* ---- Callback data structs ---------------------------------------------- */

typedef struct _D3DNTHAL_CONTEXTCREATEDATA {
    PDD_DIRECTDRAW_LOCAL lpDDLcl;
    PDD_SURFACE_LOCAL    lpDDSLcl;
    PDD_SURFACE_LOCAL    lpDDSZLcl;
    ULONG_PTR            dwPID;
    ULONG_PTR            dwhContext;
    HRESULT              ddrval;
} D3DNTHAL_CONTEXTCREATEDATA, *LPD3DNTHAL_CONTEXTCREATEDATA;

typedef struct _D3DNTHAL_CONTEXTDESTROYDATA {
    ULONG_PTR dwhContext;
    HRESULT   ddrval;
} D3DNTHAL_CONTEXTDESTROYDATA, *LPD3DNTHAL_CONTEXTDESTROYDATA;

typedef struct _D3DNTHAL_VALIDATETEXTURESTAGESTATEDATA {
    ULONG_PTR dwhContext;
    DWORD     dwFlags;
    ULONG_PTR dwReserved;
    DWORD     dwNumPasses;
    HRESULT   ddrval;
} D3DNTHAL_VALIDATETEXTURESTAGESTATEDATA, *LPD3DNTHAL_VALIDATETEXTURESTAGESTATEDATA;

typedef struct _D3DNTHAL_DRAWPRIMITIVES2DATA {
    ULONG_PTR         dwhContext;
    DWORD             dwFlags;
    DWORD             dwVertexType;
    PDD_SURFACE_LOCAL lpDDCommands;
    DWORD             dwCommandOffset;
    DWORD             dwCommandLength;
    union {
        PDD_SURFACE_LOCAL lpDDVertex;
        LPVOID            lpVertices;
    };
    DWORD             dwVertexOffset;
    DWORD             dwVertexLength;
    DWORD             dwReqVertexBufSize;
    DWORD             dwReqCommandBufSize;
    LPDWORD           lpdwRStates;
    union {
        DWORD   dwVertexSize;
        HRESULT ddrval;
    };
    DWORD             dwErrorOffset;
} D3DNTHAL_DRAWPRIMITIVES2DATA, *LPD3DNTHAL_DRAWPRIMITIVES2DATA;

typedef DWORD (APIENTRY *LPD3DNTHAL_CONTEXTCREATECB)(LPD3DNTHAL_CONTEXTCREATEDATA);
typedef DWORD (APIENTRY *LPD3DNTHAL_CONTEXTDESTROYCB)(LPD3DNTHAL_CONTEXTDESTROYDATA);
typedef DWORD (APIENTRY *LPD3DNTHAL_VALIDATETEXTURESTAGESTATECB)(LPD3DNTHAL_VALIDATETEXTURESTAGESTATEDATA);
typedef DWORD (APIENTRY *LPD3DNTHAL_DRAWPRIMITIVES2CB)(LPD3DNTHAL_DRAWPRIMITIVES2DATA);
typedef HRESULT (APIENTRY *PFN_D3DPARSEUNKNOWNCOMMAND)(LPVOID lpCmd, LPVOID *lplpRetCmd);

struct _D3DNTHAL_CALLBACKS {
    DWORD                      dwSize;
    LPD3DNTHAL_CONTEXTCREATECB ContextCreate;
    LPD3DNTHAL_CONTEXTDESTROYCB ContextDestroy;
    PVOID                      ContextDestroyAll;
    PVOID                      SceneCapture;
    PVOID                      lpReserved10;
    PVOID                      lpReserved11;
    PVOID                      RenderState;
    PVOID                      RenderPrimitive;
    ULONG_PTR                  dwReserved;
    PVOID                      TextureCreate;
    PVOID                      TextureDestroy;
    PVOID                      TextureSwap;
    PVOID                      TextureGetSurf;
    PVOID                      lpReserved12;
    PVOID                      lpReserved13;
    PVOID                      lpReserved14;
    PVOID                      lpReserved15;
    PVOID                      lpReserved16;
    PVOID                      lpReserved17;
    PVOID                      lpReserved18;
    PVOID                      lpReserved19;
    PVOID                      lpReserved20;
    PVOID                      lpReserved21;
    PVOID                      GetState;
    ULONG_PTR                  dwReserved0;
    ULONG_PTR                  dwReserved1;
    ULONG_PTR                  dwReserved2;
    ULONG_PTR                  dwReserved3;
    ULONG_PTR                  dwReserved4;
    ULONG_PTR                  dwReserved5;
    ULONG_PTR                  dwReserved6;
    ULONG_PTR                  dwReserved7;
    ULONG_PTR                  dwReserved8;
    ULONG_PTR                  dwReserved9;
};

typedef struct _D3DNTHAL_CALLBACKS3 {
    DWORD                                  dwSize;
    DWORD                                  dwFlags;
    PVOID                                  Clear2;
    PVOID                                  lpvReserved;
    LPD3DNTHAL_VALIDATETEXTURESTAGESTATECB ValidateTextureStageState;
    LPD3DNTHAL_DRAWPRIMITIVES2CB           DrawPrimitives2;
} D3DNTHAL_CALLBACKS3, *LPD3DNTHAL_CALLBACKS3;

/* ---- DrawPrimitives2 command structs ------------------------------------ */

typedef struct _D3DHAL_DP2COMMAND {
    BYTE bCommand;
    BYTE bReserved;
    union {
        WORD wPrimitiveCount;
        WORD wStateCount;
    };
} D3DHAL_DP2COMMAND;

typedef struct _D3DHAL_DP2POINTS {
    WORD wCount;
    WORD wVStart;
} D3DHAL_DP2POINTS;

typedef struct _D3DHAL_DP2STARTVERTEX {
    WORD wVStart;
} D3DHAL_DP2STARTVERTEX;

typedef struct _D3DHAL_DP2INDEXEDLINELIST {
    WORD wV1;
    WORD wV2;
} D3DHAL_DP2INDEXEDLINELIST;

typedef struct _D3DHAL_DP2INDEXEDTRIANGLELIST {
    WORD wV1;
    WORD wV2;
    WORD wV3;
    WORD wFlags;
} D3DHAL_DP2INDEXEDTRIANGLELIST;

typedef struct _D3DHAL_DP2INDEXEDTRIANGLELIST2 {
    WORD wV1;
    WORD wV2;
    WORD wV3;
} D3DHAL_DP2INDEXEDTRIANGLELIST2;

typedef struct _D3DHAL_DP2TRIANGLEFAN_IMM {
    DWORD dwEdgeFlags;
} D3DHAL_DP2TRIANGLEFAN_IMM;

typedef struct _D3DHAL_DP2RENDERSTATE {
    DWORD RenderState;
    DWORD dwState;
} D3DHAL_DP2RENDERSTATE;

typedef struct _D3DHAL_DP2TEXTURESTAGESTATE {
    WORD  wStage;
    WORD  TSState;
    DWORD dwValue;
} D3DHAL_DP2TEXTURESTAGESTATE;

typedef struct _D3DHAL_DP2VIEWPORTINFO {
    DWORD dwX;
    DWORD dwY;
    DWORD dwWidth;
    DWORD dwHeight;
} D3DHAL_DP2VIEWPORTINFO;

typedef struct _D3DHAL_DP2WINFO {
    DWORD dvWNear;
    DWORD dvWFar;
} D3DHAL_DP2WINFO;

typedef struct _D3DHAL_DP2ZRANGE {
    DWORD dvMinZ;
    DWORD dvMaxZ;
} D3DHAL_DP2ZRANGE;

typedef struct _D3DHAL_DP2TEXBLT {
    DWORD dwDDDestSurface;
    DWORD dwDDSrcSurface;
    POINT pDest;
    RECTL rSrc;
    DWORD dwFlags;
} D3DHAL_DP2TEXBLT;

typedef struct _D3DHAL_DP2SETRENDERTARGET {
    DWORD hRenderTarget;
    DWORD hZBuffer;
} D3DHAL_DP2SETRENDERTARGET;

typedef struct _D3DHAL_DP2CLEAR {
    DWORD dwFlags;
    DWORD dwFillColor;
    DWORD dvFillDepth;
    DWORD dwFillStencil;
    RECTL Rects[1];
} D3DHAL_DP2CLEAR;

/* ---- Compile-time ABI verification (vs XP x64 dxg.sys & NT5 WDK) -------- */

_Static_assert(sizeof(D3DNTHAL_D3DEXTENDEDCAPS) == 0x74, "D3DNTHAL_D3DEXTENDEDCAPS size mismatch");
_Static_assert(sizeof(D3DHAL_DP2COMMAND) == 4, "D3DHAL_DP2COMMAND size mismatch");
_Static_assert(sizeof(D3DHAL_DP2CLEAR) == 0x20, "D3DHAL_DP2CLEAR size mismatch");
_Static_assert(sizeof(D3DHAL_DP2TEXBLT) == 0x24, "D3DHAL_DP2TEXBLT size mismatch");

#ifdef _WIN64
_Static_assert(sizeof(D3DNTHAL_GLOBALDRIVERDATA) == 0xC8, "D3DNTHAL_GLOBALDRIVERDATA x64 size mismatch");
_Static_assert(offsetof(D3DNTHAL_GLOBALDRIVERDATA, dwNumTextureFormats) == 0xB8, "GLOBALDRIVERDATA.dwNumTextureFormats x64 offset");
_Static_assert(offsetof(D3DNTHAL_GLOBALDRIVERDATA, lpTextureFormats) == 0xC0, "GLOBALDRIVERDATA.lpTextureFormats x64 offset");
_Static_assert(sizeof(D3DNTHAL_CALLBACKS) == 0x118, "D3DNTHAL_CALLBACKS x64 size mismatch");
_Static_assert(offsetof(D3DNTHAL_CALLBACKS, ContextCreate) == 0x08, "D3DNTHAL_CALLBACKS.ContextCreate x64 offset");
_Static_assert(offsetof(D3DNTHAL_CALLBACKS, ContextDestroy) == 0x10, "D3DNTHAL_CALLBACKS.ContextDestroy x64 offset");
_Static_assert(sizeof(D3DNTHAL_CALLBACKS3) == 0x28, "D3DNTHAL_CALLBACKS3 x64 size mismatch");
_Static_assert(offsetof(D3DNTHAL_CALLBACKS3, ValidateTextureStageState) == 0x18, "CALLBACKS3.ValidateTSS x64 offset");
_Static_assert(offsetof(D3DNTHAL_CALLBACKS3, DrawPrimitives2) == 0x20, "CALLBACKS3.DrawPrimitives2 x64 offset");
_Static_assert(sizeof(D3DNTHAL_CONTEXTCREATEDATA) == 0x30, "CONTEXTCREATEDATA x64 size mismatch");
_Static_assert(offsetof(D3DNTHAL_CONTEXTCREATEDATA, dwhContext) == 0x20, "CONTEXTCREATEDATA.dwhContext x64 offset");
_Static_assert(offsetof(D3DNTHAL_CONTEXTCREATEDATA, ddrval) == 0x28, "CONTEXTCREATEDATA.ddrval x64 offset");
_Static_assert(sizeof(D3DNTHAL_CONTEXTDESTROYDATA) == 0x10, "CONTEXTDESTROYDATA x64 size mismatch");
_Static_assert(sizeof(D3DNTHAL_VALIDATETEXTURESTAGESTATEDATA) == 0x20, "VALIDATETSS x64 size mismatch");
_Static_assert(offsetof(D3DNTHAL_VALIDATETEXTURESTAGESTATEDATA, ddrval) == 0x1C, "VALIDATETSS.ddrval x64 offset");
_Static_assert(sizeof(D3DNTHAL_DRAWPRIMITIVES2DATA) == 0x48, "DRAWPRIMITIVES2DATA x64 size mismatch");
_Static_assert(offsetof(D3DNTHAL_DRAWPRIMITIVES2DATA, lpDDCommands) == 0x10, "DP2.lpDDCommands x64 offset");
_Static_assert(offsetof(D3DNTHAL_DRAWPRIMITIVES2DATA, lpDDVertex) == 0x20, "DP2.lpDDVertex x64 offset");
_Static_assert(offsetof(D3DNTHAL_DRAWPRIMITIVES2DATA, dwVertexLength) == 0x2C, "DP2.dwVertexLength x64 offset");
_Static_assert(offsetof(D3DNTHAL_DRAWPRIMITIVES2DATA, lpdwRStates) == 0x38, "DP2.lpdwRStates x64 offset");
_Static_assert(offsetof(D3DNTHAL_DRAWPRIMITIVES2DATA, ddrval) == 0x40, "DP2.ddrval x64 offset");
#else
_Static_assert(sizeof(D3DNTHAL_GLOBALDRIVERDATA) == 0xC0, "D3DNTHAL_GLOBALDRIVERDATA x86 size mismatch");
_Static_assert(offsetof(D3DNTHAL_GLOBALDRIVERDATA, dwNumTextureFormats) == 0xB8, "GLOBALDRIVERDATA.dwNumTextureFormats x86 offset");
_Static_assert(offsetof(D3DNTHAL_GLOBALDRIVERDATA, lpTextureFormats) == 0xBC, "GLOBALDRIVERDATA.lpTextureFormats x86 offset");
_Static_assert(sizeof(D3DNTHAL_CALLBACKS) == 0x8C, "D3DNTHAL_CALLBACKS x86 size mismatch");
_Static_assert(offsetof(D3DNTHAL_CALLBACKS, ContextCreate) == 0x04, "D3DNTHAL_CALLBACKS.ContextCreate x86 offset");
_Static_assert(offsetof(D3DNTHAL_CALLBACKS, ContextDestroy) == 0x08, "D3DNTHAL_CALLBACKS.ContextDestroy x86 offset");
_Static_assert(sizeof(D3DNTHAL_CALLBACKS3) == 0x18, "D3DNTHAL_CALLBACKS3 x86 size mismatch");
_Static_assert(offsetof(D3DNTHAL_CALLBACKS3, ValidateTextureStageState) == 0x10, "CALLBACKS3.ValidateTSS x86 offset");
_Static_assert(offsetof(D3DNTHAL_CALLBACKS3, DrawPrimitives2) == 0x14, "CALLBACKS3.DrawPrimitives2 x86 offset");
_Static_assert(sizeof(D3DNTHAL_CONTEXTCREATEDATA) == 0x18, "CONTEXTCREATEDATA x86 size mismatch");
_Static_assert(offsetof(D3DNTHAL_CONTEXTCREATEDATA, dwhContext) == 0x10, "CONTEXTCREATEDATA.dwhContext x86 offset");
_Static_assert(offsetof(D3DNTHAL_CONTEXTCREATEDATA, ddrval) == 0x14, "CONTEXTCREATEDATA.ddrval x86 offset");
_Static_assert(sizeof(D3DNTHAL_CONTEXTDESTROYDATA) == 0x08, "CONTEXTDESTROYDATA x86 size mismatch");
_Static_assert(sizeof(D3DNTHAL_VALIDATETEXTURESTAGESTATEDATA) == 0x14, "VALIDATETSS x86 size mismatch");
_Static_assert(offsetof(D3DNTHAL_VALIDATETEXTURESTAGESTATEDATA, ddrval) == 0x10, "VALIDATETSS.ddrval x86 offset");
_Static_assert(sizeof(D3DNTHAL_DRAWPRIMITIVES2DATA) == 0x38, "DRAWPRIMITIVES2DATA x86 size mismatch");
_Static_assert(offsetof(D3DNTHAL_DRAWPRIMITIVES2DATA, lpDDCommands) == 0x0C, "DP2.lpDDCommands x86 offset");
_Static_assert(offsetof(D3DNTHAL_DRAWPRIMITIVES2DATA, lpDDVertex) == 0x18, "DP2.lpDDVertex x86 offset");
_Static_assert(offsetof(D3DNTHAL_DRAWPRIMITIVES2DATA, dwVertexLength) == 0x20, "DP2.dwVertexLength x86 offset");
_Static_assert(offsetof(D3DNTHAL_DRAWPRIMITIVES2DATA, lpdwRStates) == 0x2C, "DP2.lpdwRStates x86 offset");
_Static_assert(offsetof(D3DNTHAL_DRAWPRIMITIVES2DATA, ddrval) == 0x30, "DP2.ddrval x86 offset");
#endif

#ifdef __cplusplus
}
#endif

#endif /* _DDRAWINT_H_ && !_D3DNTHAL_FULL_H_ */
