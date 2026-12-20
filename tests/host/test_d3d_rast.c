/*
 * test_d3d_rast.c - Host ASan+UBSan unit test suite for igfx_d3d_rast.c.
 */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../drivers/display_igfx2k/igfx_d3d_rast.h"

static uint32_t fbits(float f) {
    uint32_t u = 0;
    memcpy(&u, &f, 4);
    return u;
}

typedef struct {
    float sx, sy, sz, rhw;
    uint32_t diffuse;
    float u, v;
} Tlvtx;

static const uint32_t FVF_TLV = 0x004U | 0x040U | 0x100U; /* XYZRHW | DIFFUSE | TEX1 */

typedef struct {
    IGFX_D3D_SURF_DESC tex;
    int texBltCalls;
    int setRtCalls;
} HostState;

static int test_resolve_surf(void *user, uint32_t handle, IGFX_D3D_SURF_DESC *out) {
    HostState *hs = (HostState *)user;
    if (handle == 42U) {
        *out = hs->tex;
        return 1;
    }
    return 0;
}

static int test_set_rt(void *user, uint32_t hRT, uint32_t hZ) {
    HostState *hs = (HostState *)user;
    (void)hRT; (void)hZ;
    hs->setRtCalls++;
    return 1;
}

static int test_tex_blt(void *user, uint32_t hDst, uint32_t hSrc,
                        int32_t dstX, int32_t dstY,
                        int32_t srcL, int32_t srcT, int32_t srcR, int32_t srcB) {
    HostState *hs = (HostState *)user;
    (void)hDst; (void)hSrc; (void)dstX; (void)dstY;
    (void)srcL; (void)srcT; (void)srcR; (void)srcB;
    hs->texBltCalls++;
    return 1;
}

static void emit_cmd(uint8_t *buf, uint32_t *pos, uint8_t op, uint16_t cnt) {
    buf[(*pos)++] = op;
    buf[(*pos)++] = 0;
    buf[(*pos)++] = (uint8_t)(cnt & 0xFFU);
    buf[(*pos)++] = (uint8_t)(cnt >> 8);
}

static void emit_u16(uint8_t *buf, uint32_t *pos, uint16_t v) {
    buf[(*pos)++] = (uint8_t)(v & 0xFFU);
    buf[(*pos)++] = (uint8_t)(v >> 8);
}

static void emit_u32(uint8_t *buf, uint32_t *pos, uint32_t v) {
    buf[(*pos)++] = (uint8_t)(v & 0xFFU);
    buf[(*pos)++] = (uint8_t)((v >> 8) & 0xFFU);
    buf[(*pos)++] = (uint8_t)((v >> 16) & 0xFFU);
    buf[(*pos)++] = (uint8_t)((v >> 24) & 0xFFU);
}

static void test_float_helpers(void) {
    assert(igfx_f32_to_fx(fbits(0.0f), 4, 16384 * 16) == 0);
    assert(igfx_f32_to_fx(fbits(10.5f), 4, 16384 * 16) == 168);
    assert(igfx_f32_to_fx(fbits(-10.5f), 4, 16384 * 16) == -168);
    assert(igfx_f32_to_fx(fbits(NAN), 4, 16384 * 16) == 0);
    assert(igfx_f32_to_fx(fbits(INFINITY), 4, 16384 * 16) == 16384 * 16);
    assert(igfx_f32_to_fx(fbits(-INFINITY), 4, 16384 * 16) == -16384 * 16);
    assert(igfx_f32_to_fx(fbits(1e20f), 4, 16384 * 16) == 16384 * 16);

    assert(igfx_f32_to_z24(fbits(-0.5f)) == 0U);
    assert(igfx_f32_to_z24(fbits(0.0f)) == 0U);
    assert(igfx_f32_to_z24(fbits(0.5f)) >= 0x7FFFF0U && igfx_f32_to_z24(fbits(0.5f)) <= 0x800010U);
    assert(igfx_f32_to_z24(fbits(1.0f)) == 0x00FFFFFFU);
    assert(igfx_f32_to_z24(fbits(2.0f)) == 0x00FFFFFFU);
    assert(igfx_f32_to_z16(fbits(1.0f)) == 0xFFFFU);
    printf("  [PASS] float32 fixed-point edge cases\n");
}

static void test_clear_16_32(void) {
    uint32_t fb32[64 * 64];
    uint16_t z16[64 * 64];
    uint16_t fb16[64 * 64];
    uint32_t z24[64 * 64];
    IGFX_D3D_SURF_DESC rt32 = { (uint8_t *)fb32, 64, 64, 64 * 4, 32, IGFX_PF_X8R8G8B8, 0 };
    IGFX_D3D_SURF_DESC zb16 = { (uint8_t *)z16, 64, 64, 64 * 2, 16, IGFX_PF_D16, 0xFFFFU };
    IGFX_D3D_SURF_DESC rt16 = { (uint8_t *)fb16, 64, 64, 64 * 2, 16, IGFX_PF_R5G6B5, 0 };
    IGFX_D3D_SURF_DESC zb24 = { (uint8_t *)z24, 64, 64, 64 * 4, 32, IGFX_PF_D24X8, 0x00FFFFFFU };
    IGFX_D3D_STATE st;

    memset(fb32, 0, sizeof(fb32));
    memset(z16, 0, sizeof(z16));
    igfx_d3d_state_init(&st, 64, 64, 1);
    igfx_d3d_clear(&st, &rt32, &zb16, 3U, 0xFF112233U, fbits(1.0f), NULL, 0);
    assert(fb32[0] == 0x00112233U && fb32[64 * 64 - 1] == 0x00112233U);
    assert(z16[0] == 0xFFFFU && z16[64 * 64 - 1] == 0xFFFFU);
    assert(st.dirtyValid && st.dirtyL == 0 && st.dirtyT == 0 && st.dirtyR == 64 && st.dirtyB == 64);

    memset(fb16, 0, sizeof(fb16));
    memset(z24, 0, sizeof(z24));
    igfx_d3d_state_init(&st, 64, 64, 1);
    igfx_d3d_clear(&st, &rt16, &zb24, 3U, 0xFF00FF00U, fbits(0.5f), NULL, 0);
    assert(fb16[100] == 0x07E0U);
    assert(z24[100] >= 0x7FFFF0U && z24[100] <= 0x800010U);
    printf("  [PASS] clear 16bpp/32bpp + D16/D24X8\n");
}

static void test_tris_cull_z_gouraud_alpha(void) {
    uint32_t fb[64 * 64];
    uint32_t zb[64 * 64];
    IGFX_D3D_SURF_DESC rt = { (uint8_t *)fb, 64, 64, 64 * 4, 32, IGFX_PF_X8R8G8B8, 0 };
    IGFX_D3D_SURF_DESC zd = { (uint8_t *)zb, 64, 64, 64 * 4, 32, IGFX_PF_D24X8, 0x00FFFFFFU };
    IGFX_D3D_STATE st;
    uint8_t cmd[512];
    uint32_t cpos = 0, err = 0;
    uint32_t rstates[256];
    Tlvtx verts[6];
    int32_t hr;

    memset(rstates, 0, sizeof(rstates));
    igfx_d3d_state_init(&st, 64, 64, 1);
    igfx_d3d_clear(&st, &rt, &zd, 3U, 0xFF000000U, fbits(1.0f), NULL, 0);

    /* CW front-facing red tri at z=0.5 */
    verts[0] = (Tlvtx){ 32.0f, 10.0f, 0.5f, 1.0f, 0xFFFF0000U, 0.0f, 0.0f };
    verts[1] = (Tlvtx){ 54.0f, 54.0f, 0.5f, 1.0f, 0xFFFF0000U, 0.0f, 0.0f };
    verts[2] = (Tlvtx){ 10.0f, 54.0f, 0.5f, 1.0f, 0xFFFF0000U, 0.0f, 0.0f };

    /* CW front-facing green tri at z=0.2 (closer => occludes red) */
    verts[3] = (Tlvtx){ 32.0f, 18.0f, 0.2f, 1.0f, 0xFF00FF00U, 0.0f, 0.0f };
    verts[4] = (Tlvtx){ 44.0f, 44.0f, 0.2f, 1.0f, 0xFF00FF00U, 0.0f, 0.0f };
    verts[5] = (Tlvtx){ 20.0f, 44.0f, 0.2f, 1.0f, 0xFF00FF00U, 0.0f, 0.0f };

    emit_cmd(cmd, &cpos, 18 /* TRIANGLELIST */, 2);
    emit_u16(cmd, &cpos, 0);
    hr = igfx_d3d_exec_dp2(&st, &rt, &zd, FVF_TLV, cmd, cpos,
                           (const uint8_t *)verts, sizeof(verts), rstates, NULL, NULL, &err);
    assert(hr == 0);
    assert(fb[35 * 64 + 32] == 0x0000FF00U); /* center: closer green */
    assert(fb[50 * 64 + 32] == 0x00FF0000U); /* bottom: red */

    /* CCW tri should be culled under default CULL_CCW */
    igfx_d3d_clear(&st, &rt, &zd, 3U, 0xFF000000U, fbits(1.0f), NULL, 0);
    verts[0] = (Tlvtx){ 32.0f, 10.0f, 0.5f, 1.0f, 0xFF0000FFU, 0.0f, 0.0f };
    verts[1] = (Tlvtx){ 10.0f, 54.0f, 0.5f, 1.0f, 0xFF0000FFU, 0.0f, 0.0f };
    verts[2] = (Tlvtx){ 54.0f, 54.0f, 0.5f, 1.0f, 0xFF0000FFU, 0.0f, 0.0f };
    cpos = 0;
    emit_cmd(cmd, &cpos, 18, 1);
    emit_u16(cmd, &cpos, 0);
    hr = igfx_d3d_exec_dp2(&st, &rt, &zd, FVF_TLV, cmd, cpos,
                           (const uint8_t *)verts, sizeof(Tlvtx) * 3, rstates, NULL, NULL, &err);
    assert(hr == 0);
    assert(fb[35 * 64 + 32] == 0x00000000U);

    /* Alpha blend 50% blue over red */
    igfx_d3d_clear(&st, &rt, &zd, 3U, 0xFFFF0000U, fbits(1.0f), NULL, 0);
    verts[0] = (Tlvtx){ 32.0f, 10.0f, 0.5f, 1.0f, 0x800000FFU, 0.0f, 0.0f };
    verts[1] = (Tlvtx){ 54.0f, 54.0f, 0.5f, 1.0f, 0x800000FFU, 0.0f, 0.0f };
    verts[2] = (Tlvtx){ 10.0f, 54.0f, 0.5f, 1.0f, 0x800000FFU, 0.0f, 0.0f };
    cpos = 0;
    emit_cmd(cmd, &cpos, 8 /* RENDERSTATE */, 3);
    emit_u32(cmd, &cpos, 27); emit_u32(cmd, &cpos, 1); /* ALPHABLENDENABLE */
    emit_u32(cmd, &cpos, 19); emit_u32(cmd, &cpos, 5); /* SRCALPHA */
    emit_u32(cmd, &cpos, 20); emit_u32(cmd, &cpos, 6); /* INVSRCALPHA */
    emit_cmd(cmd, &cpos, 18, 1);
    emit_u16(cmd, &cpos, 0);
    hr = igfx_d3d_exec_dp2(&st, &rt, &zd, FVF_TLV, cmd, cpos,
                           (const uint8_t *)verts, sizeof(Tlvtx) * 3, rstates, NULL, NULL, &err);
    assert(hr == 0 && rstates[27] == 1);
    {
        uint32_t px = fb[35 * 64 + 32];
        uint32_t r = (px >> 16) & 0xFFU;
        uint32_t b = px & 0xFFU;
        assert(r > 100 && r < 150);
        assert(b > 100 && b < 150);
    }

    /* Alpha test rejects alpha < 128 */
    igfx_d3d_clear(&st, &rt, &zd, 3U, 0xFF000000U, fbits(1.0f), NULL, 0);
    cpos = 0;
    emit_cmd(cmd, &cpos, 8, 4);
    emit_u32(cmd, &cpos, 27); emit_u32(cmd, &cpos, 0);
    emit_u32(cmd, &cpos, 15); emit_u32(cmd, &cpos, 1); /* ALPHATESTENABLE */
    emit_u32(cmd, &cpos, 25); emit_u32(cmd, &cpos, 5); /* GREATER */
    emit_u32(cmd, &cpos, 24); emit_u32(cmd, &cpos, 180); /* ALPHAREF */
    emit_cmd(cmd, &cpos, 18, 1);
    emit_u16(cmd, &cpos, 0);
    hr = igfx_d3d_exec_dp2(&st, &rt, &zd, FVF_TLV, cmd, cpos,
                           (const uint8_t *)verts, sizeof(Tlvtx) * 3, rstates, NULL, NULL, &err);
    assert(hr == 0);
    assert(fb[35 * 64 + 32] == 0x00000000U);

    printf("  [PASS] triangles, Z-test, culling, alpha blend & alpha test\n");
}

static void test_textured_quad_and_ops(void) {
    uint32_t fb[64 * 64];
    uint32_t tex[2 * 2] = {
        0xFFFF0000U, 0xFF00FF00U,
        0xFF0000FFU, 0xFFFFFF00U
    };
    IGFX_D3D_SURF_DESC rt = { (uint8_t *)fb, 64, 64, 64 * 4, 32, IGFX_PF_X8R8G8B8, 0 };
    IGFX_D3D_STATE st;
    HostState hs;
    IGFX_D3D_HOST_OPS ops = { test_resolve_surf, test_set_rt, test_tex_blt, NULL };
    Tlvtx quad[4] = {
        {  0.0f,  0.0f, 0.5f, 1.0f, 0xFFFFFFFFU, 0.0f, 0.0f },
        { 64.0f,  0.0f, 0.5f, 1.0f, 0xFFFFFFFFU, 1.0f, 0.0f },
        { 64.0f, 64.0f, 0.5f, 1.0f, 0xFFFFFFFFU, 1.0f, 1.0f },
        {  0.0f, 64.0f, 0.5f, 1.0f, 0xFFFFFFFFU, 0.0f, 1.0f },
    };
    uint8_t cmd[256];
    uint32_t cpos = 0, err = 0;
    int32_t hr;

    memset(&hs, 0, sizeof(hs));
    hs.tex = (IGFX_D3D_SURF_DESC){ (uint8_t *)tex, 2, 2, 2 * 4, 32, IGFX_PF_A8R8G8B8, 0 };
    igfx_d3d_state_init(&st, 64, 64, 0);
    igfx_d3d_clear(&st, &rt, NULL, 1U, 0xFF000000U, 0, NULL, 0);

    emit_cmd(cmd, &cpos, 25 /* TEXTURESTAGESTATE */, 3);
    emit_u16(cmd, &cpos, 0); emit_u16(cmd, &cpos, 0 /* TEXTUREMAP */); emit_u32(cmd, &cpos, 42U);
    emit_u16(cmd, &cpos, 0); emit_u16(cmd, &cpos, 1 /* COLOROP */);    emit_u32(cmd, &cpos, 4U /* MODULATE */);
    emit_u16(cmd, &cpos, 0); emit_u16(cmd, &cpos, 12 /* ADDRESS */);   emit_u32(cmd, &cpos, 3U /* CLAMP */);
    emit_cmd(cmd, &cpos, 21 /* TRIANGLEFAN */, 2);
    emit_u16(cmd, &cpos, 0);

    hr = igfx_d3d_exec_dp2(&st, &rt, NULL, FVF_TLV, cmd, cpos,
                           (const uint8_t *)quad, sizeof(quad), NULL, &ops, &hs, &err);
    assert(hr == 0);
    assert(fb[16 * 64 + 16] == 0x00FF0000U); /* TL: red */
    assert(fb[16 * 64 + 48] == 0x0000FF00U); /* TR: green */
    assert(fb[48 * 64 + 16] == 0x000000FFU); /* BL: blue */
    assert(fb[48 * 64 + 48] == 0x00FFFF00U); /* BR: yellow */

    /* Lines & points */
    igfx_d3d_clear(&st, &rt, NULL, 1U, 0xFF000000U, 0, NULL, 0);
    cpos = 0;
    emit_cmd(cmd, &cpos, 25, 1);
    emit_u16(cmd, &cpos, 0); emit_u16(cmd, &cpos, 0); emit_u32(cmd, &cpos, 0U);
    emit_cmd(cmd, &cpos, 15 /* LINELIST */, 1);
    emit_u16(cmd, &cpos, 0);
    emit_cmd(cmd, &cpos, 1 /* POINTS */, 1);
    emit_u16(cmd, &cpos, 1); emit_u16(cmd, &cpos, 3);
    quad[0] = (Tlvtx){ 4.0f, 4.0f, 0.5f, 1.0f, 0xFF00FFFFU, 0.0f, 0.0f };
    quad[1] = (Tlvtx){ 20.0f, 4.0f, 0.5f, 1.0f, 0xFF00FFFFU, 0.0f, 0.0f };
    quad[3] = (Tlvtx){ 40.0f, 40.0f, 0.5f, 1.0f, 0xFFFF00FFU, 0.0f, 0.0f };
    hr = igfx_d3d_exec_dp2(&st, &rt, NULL, FVF_TLV, cmd, cpos,
                           (const uint8_t *)quad, sizeof(quad), NULL, &ops, &hs, &err);
    assert(hr == 0);
    assert(fb[4 * 64 + 12] == 0x0000FFFFU);
    assert(fb[40 * 64 + 40] == 0x00FF00FFU);

    printf("  [PASS] textured quad, lines, points\n");
}

static void test_malformed_inputs(void) {
    uint32_t fb[16 * 16];
    IGFX_D3D_SURF_DESC rt = { (uint8_t *)fb, 16, 16, 16 * 4, 32, IGFX_PF_X8R8G8B8, 0 };
    IGFX_D3D_STATE st;
    uint8_t bad1[2] = { 18, 0 }; /* truncated header */
    uint8_t bad2[8] = { 8, 0, 10, 0, 0, 0, 0, 0 }; /* truncated RENDERSTATE payload */
    uint8_t bad3[12] = { 3, 0, 1, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0 }; /* OOB vertex idx */
    uint8_t bad4[4] = { 99, 0, 0, 0 }; /* unknown opcode */
    uint32_t err = 0;

    igfx_d3d_state_init(&st, 16, 16, 0);
    assert(igfx_d3d_exec_dp2(&st, &rt, NULL, FVF_TLV, bad1, sizeof(bad1), NULL, 0, NULL, NULL, NULL, &err) != 0);
    assert(igfx_d3d_exec_dp2(&st, &rt, NULL, FVF_TLV, bad2, sizeof(bad2), NULL, 0, NULL, NULL, NULL, &err) != 0);
    assert(igfx_d3d_exec_dp2(&st, &rt, NULL, FVF_TLV, bad3, sizeof(bad3), NULL, 0, NULL, NULL, NULL, &err) == 0);
    assert(igfx_d3d_exec_dp2(&st, &rt, NULL, FVF_TLV, bad4, sizeof(bad4), NULL, 0, NULL, NULL, NULL, &err) == (int32_t)0x88760384U);

    printf("  [PASS] malformed / truncated / OOB DP2 inputs safely rejected\n");
}

int main(void) {
    printf("=== igfx_d3d_rast host unit tests ===\n");
    test_float_helpers();
    test_clear_16_32();
    test_tris_cull_z_gouraud_alpha();
    test_textured_quad_and_ops();
    test_malformed_inputs();
    printf("ALL TESTS PASSED\n");
    return 0;
}
