/*
 * test_rebios_mtrr.c - Host ASan+UBSan unit test suite for common/rebios_mtrr.h.
 *
 * Models x86 / ReBIOS EPT MTRR evaluation and verifies that every generated plan:
 *   - Fits within var_cnt with valid power-of-two naturally-aligned ranges
 *   - Never sets reserved address/mask bits above phys_bits
 *   - Keeps [0, tolud) as MT_WB, [fb_base, fb_base+cov) as MT_WC,
 *     PCI MMIO holes as MT_UC, and ALL high RAM [4 GiB, high_end_4g * 4 GiB) as MT_WB
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rebios_mtrr.h"

static uint64_t phys_mask_for_bits(uint32_t phys_bits) {
    return (phys_bits >= 64U) ? ~0ULL : ((1ULL << phys_bits) - 1ULL);
}

static int is_pow2_u64(uint64_t v) {
    return v != 0ULL && (v & (v - 1ULL)) == 0ULL;
}

static void validate_plan(const rebios_mtrr_plan_t *p, unsigned long var_cnt, uint32_t phys_bits) {
    unsigned long phys_mask_hi = (phys_bits > 32U) ? ((1UL << (phys_bits - 32U)) - 1UL) : 0UL;
    unsigned long i;

    assert(p->count <= var_cnt);
    assert(p->def_type == REBIOS_MTRR_TYPE_UC || p->def_type == REBIOS_MTRR_TYPE_WB);

    for (i = 0UL; i < p->count; i++) {
        uint64_t base = ((uint64_t)p->base_hi[i] << 32) | (uint64_t)(p->base[i] & 0xFFFFFFFFUL);
        uint64_t size = ((uint64_t)p->size_hi[i] << 32) | (uint64_t)(p->size[i] & 0xFFFFFFFFUL);
        unsigned long mask_lo = rebios_mtrr_entry_mask_lo(p, i);
        unsigned long mask_hi = rebios_mtrr_entry_mask_hi(p, i, phys_mask_hi);
        uint64_t full_mask = ((uint64_t)mask_hi << 32) | (uint64_t)(mask_lo & 0xFFFFF000UL);
        uint64_t phys_mask = phys_mask_for_bits(phys_bits);

        assert(p->type[i] == REBIOS_MTRR_TYPE_UC ||
               p->type[i] == REBIOS_MTRR_TYPE_WC ||
               p->type[i] == REBIOS_MTRR_TYPE_WB);
        assert((mask_lo & REBIOS_MTRR_MASK_VALID) != 0UL);
        assert(size >= 0x1000ULL);
        assert(is_pow2_u64(size));
        assert((base & (size - 1ULL)) == 0ULL);
        /* No reserved bits above phys_bits */
        assert((p->base_hi[i] & ~phys_mask_hi) == 0UL);
        assert((mask_hi & ~phys_mask_hi) == 0UL);
        assert((base & ~phys_mask) == 0ULL);
        assert((full_mask & ~phys_mask) == 0ULL);
        /* MSR mask must match size exactly */
        assert(full_mask == (phys_mask & ~(size - 1ULL)));
    }
}

/* Exact model of ReBIOS mtrr_type() precedence (UC > WC > WB > def_type). */
static unsigned long eval_mtrr_type(
    uint64_t addr,
    const rebios_mtrr_plan_t *p,
    uint32_t phys_bits)
{
    unsigned long phys_mask_hi = (phys_bits > 32U) ? ((1UL << (phys_bits - 32U)) - 1UL) : 0UL;
    unsigned long i;
    int matched = 0;
    int saw_uc = 0;
    int saw_wc = 0;
    int saw_wb = 0;

    for (i = 0UL; i < p->count; i++) {
        uint64_t base = ((uint64_t)p->base_hi[i] << 32) | (uint64_t)(p->base[i] & 0xFFFFFFFFUL);
        unsigned long mask_lo = rebios_mtrr_entry_mask_lo(p, i);
        unsigned long mask_hi = rebios_mtrr_entry_mask_hi(p, i, phys_mask_hi);
        uint64_t mask = ((uint64_t)mask_hi << 32) | (uint64_t)(mask_lo & 0xFFFFF000UL);

        if ((addr & mask) == (base & mask)) {
            matched = 1;
            if (p->type[i] == REBIOS_MTRR_TYPE_UC) saw_uc = 1;
            else if (p->type[i] == REBIOS_MTRR_TYPE_WC) saw_wc = 1;
            else if (p->type[i] == REBIOS_MTRR_TYPE_WB) saw_wb = 1;
        }
    }
    if (!matched) return p->def_type;
    if (saw_uc) return REBIOS_MTRR_TYPE_UC;
    if (saw_wc) return REBIOS_MTRR_TYPE_WC;
    if (saw_wb) return REBIOS_MTRR_TYPE_WB;
    return p->def_type;
}

static void check_region_type(
    const rebios_mtrr_plan_t *p,
    uint32_t phys_bits,
    uint64_t start,
    uint64_t end,
    unsigned long expected)
{
    uint64_t step = 0x100000ULL; /* 1 MiB */
    uint64_t a;
    if (end <= start) return;
    if (end - start > 0x100000000ULL) {
        step = 0x10000000ULL; /* 256 MiB for huge >4G sweeps */
    }
    for (a = start; a < end; a += step) {
        assert(eval_mtrr_type(a, p, phys_bits) == expected);
    }
    assert(eval_mtrr_type(end - 0x1000ULL, p, phys_bits) == expected);
}

static void check_full_layout(
    const rebios_mtrr_plan_t *p,
    unsigned long var_cnt,
    uint32_t phys_bits,
    unsigned long tolud,
    unsigned long fb_base,
    unsigned long cov,
    unsigned long high_end_4g)
{
    uint64_t fb_end = (uint64_t)fb_base + (uint64_t)cov;
    unsigned long g;

    validate_plan(p, var_cnt, phys_bits);
    check_region_type(p, phys_bits, 0ULL, (uint64_t)tolud, REBIOS_MTRR_TYPE_WB);
    check_region_type(p, phys_bits, (uint64_t)tolud, (uint64_t)fb_base, REBIOS_MTRR_TYPE_UC);
    check_region_type(p, phys_bits, (uint64_t)fb_base, fb_end, REBIOS_MTRR_TYPE_WC);
    if (fb_end < 0x100000000ULL) {
        check_region_type(p, phys_bits, fb_end, 0x100000000ULL, REBIOS_MTRR_TYPE_UC);
    }
    for (g = 1UL; g < high_end_4g; g++) {
        uint64_t gs = (uint64_t)g << 32;
        uint64_t ge = gs + 0x100000000ULL;
        check_region_type(p, phys_bits, gs, ge, REBIOS_MTRR_TYPE_WB);
    }
}

static void test_lattepanda_iota_configs(void) {
    static const unsigned long fb_sizes[] = { 0x01000000UL, 0x02000000UL, 0x04000000UL, 0x08000000UL };
    static const unsigned long high_ends[] = { 0UL, 1UL, 3UL, 5UL, 9UL, 17UL };
    static const unsigned long var_cnts[] = { 8UL, 10UL };
    static const uint32_t phys_bits_arr[] = { 36U, 39U };
    size_t i, j, k, m;

    for (m = 0; m < sizeof(phys_bits_arr) / sizeof(phys_bits_arr[0]); m++) {
        uint32_t pb = phys_bits_arr[m];
        unsigned long mask_hi = (pb > 32U) ? ((1UL << (pb - 32U)) - 1UL) : 0UL;
        for (k = 0; k < sizeof(var_cnts) / sizeof(var_cnts[0]); k++) {
            for (i = 0; i < sizeof(fb_sizes) / sizeof(fb_sizes[0]); i++) {
                for (j = 0; j < sizeof(high_ends) / sizeof(high_ends[0]); j++) {
                    rebios_mtrr_plan_t plan;
                    unsigned long cov = 0UL;
                    int ok;
                    /* 64 GiB (high_end_4g=17) needs 39-bit phys_bits (max 512 GiB) */
                    if (pb == 36U && high_ends[j] > 16UL) continue;
                    memset(&plan, 0, sizeof(plan));
                    ok = rebios_mtrr_solve_with_fallback_ex(
                        0xE0000000UL, 0xF8000000UL, fb_sizes[i], 0x00800000UL,
                        var_cnts[k], high_ends[j], mask_hi, &plan, &cov);
                    assert(ok == 1);
                    assert(cov == fb_sizes[i]);
                    /* LattePanda Iota 16 MiB FB at 0xF8000000 MUST select Plan 3 (DEF_TYPE=WB) */
                    if (fb_sizes[i] == 0x01000000UL) {
                        assert(plan.def_type == REBIOS_MTRR_TYPE_WB);
                    }
                    check_full_layout(&plan, var_cnts[k], pb, 0xE0000000UL, 0xF8000000UL, cov, high_ends[j]);
                }
            }
        }
    }
    printf("  [PASS] LattePanda Iota configs (32-bit, 8/16/32/64 GiB, 36/39-bit phys)\n");
}

static void test_plan1_plan2_high_wb_fallback(void) {
    /* Force DEF_TYPE=UC (Plan 1 / Plan 2) by choosing var_cnt tight enough
     * that Plan 3 hole-splitting cannot fit, and verify high RAM stays MT_WB. */
    static const struct {
        unsigned long tolud;
        unsigned long fb_base;
        unsigned long fb_size;
        unsigned long var_cnt;
        unsigned long high_end_4g;
        uint32_t phys_bits;
    } cases[] = {
        { 0xE0000000UL, 0xF5000000UL, 0x00800000UL, 6UL, 3UL, 36U }, /* 8 GiB, Plan 3 needs 7, Plan 1 fits in 6 (3+1+2) */
        { 0xE0000000UL, 0xF5400000UL, 0x00400000UL, 7UL, 5UL, 36U }, /* 16 GiB, Plan 3 needs 8, Plan 1 fits in 7 (3+1+3) */
        { 0xB8000000UL, 0xF8000000UL, 0x01000000UL, 6UL, 3UL, 36U }, /* 8 GiB, Plan 3 needs 8, Plan 1 needs 7, Plan 2 fits in 6 (2+1+1+2) */
        { 0xB8000000UL, 0xF8000000UL, 0x01000000UL, 7UL, 5UL, 36U }, /* 16 GiB, Plan 3 needs 8, Plan 1 needs 8, Plan 2 fits in 7 (2+1+1+3) */
        { 0xDC000000UL, 0xF8000000UL, 0x01000000UL, 8UL, 5UL, 36U }, /* 16 GiB, awkward TOLUD */
        { 0xE0000000UL, 0xF8000000UL, 0x02000000UL, 5UL, 9UL, 39U }, /* 32 GiB, Plan 3 fits in 5 */
        { 0xC0000000UL, 0xF5400000UL, 0x00400000UL, 7UL, 9UL, 39U }, /* 32 GiB, Plan 3 needs 9, Plan 1 fits in 7 (2+1+4) */
    };
    size_t i;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        rebios_mtrr_plan_t plan;
        unsigned long mask_hi = (1UL << (cases[i].phys_bits - 32U)) - 1UL;
        int ok;
        memset(&plan, 0, sizeof(plan));
        ok = rebios_mtrr_solve_ex(
            cases[i].tolud, cases[i].fb_base, cases[i].fb_size,
            cases[i].var_cnt, cases[i].high_end_4g, mask_hi, &plan);
        assert(ok == 1);
        check_full_layout(&plan, cases[i].var_cnt, cases[i].phys_bits,
                          cases[i].tolud, cases[i].fb_base, cases[i].fb_size,
                          cases[i].high_end_4g);
    }

    /* Confirm 8 GiB, 16 GiB, and 32 GiB specifically exercised DEF_TYPE=UC + high WB */
    {
        rebios_mtrr_plan_t plan;
        unsigned long mask_hi36 = (1UL << (36U - 32U)) - 1UL;
        unsigned long mask_hi39 = (1UL << (39U - 32U)) - 1UL;

        /* Plan 1 + 8 GiB */
        memset(&plan, 0, sizeof(plan));
        assert(rebios_mtrr_solve_ex(0xE0000000UL, 0xF5000000UL, 0x00800000UL, 6UL, 3UL, mask_hi36, &plan) == 1);
        assert(plan.def_type == REBIOS_MTRR_TYPE_UC);
        assert(plan.count <= 6UL);
        check_full_layout(&plan, 6UL, 36U, 0xE0000000UL, 0xF5000000UL, 0x00800000UL, 3UL);

        /* Plan 2 + 16 GiB */
        memset(&plan, 0, sizeof(plan));
        assert(rebios_mtrr_solve_ex(0xB8000000UL, 0xF8000000UL, 0x01000000UL, 7UL, 5UL, mask_hi36, &plan) == 1);
        assert(plan.def_type == REBIOS_MTRR_TYPE_UC);
        assert(plan.count <= 7UL);
        check_full_layout(&plan, 7UL, 36U, 0xB8000000UL, 0xF8000000UL, 0x01000000UL, 5UL);

        /* Plan 1 + 32 GiB */
        memset(&plan, 0, sizeof(plan));
        assert(rebios_mtrr_solve_ex(0xC0000000UL, 0xF5400000UL, 0x00400000UL, 7UL, 9UL, mask_hi39, &plan) == 1);
        assert(plan.def_type == REBIOS_MTRR_TYPE_UC);
        assert(plan.count <= 7UL);
        check_full_layout(&plan, 7UL, 39U, 0xC0000000UL, 0xF5400000UL, 0x00400000UL, 9UL);
    }
    printf("  [PASS] Plan 1/2 DEF_TYPE=UC fallback preserves >4 GiB WB RAM\n");
}

static void test_coverage_fallback_and_edge_cases(void) {
    rebios_mtrr_plan_t plan;
    unsigned long cov = 0UL;

    /* 16 MiB at 0xF8000000 with tight var_cnt=4 -> falls back or fails cleanly */
    memset(&plan, 0, sizeof(plan));
    if (rebios_mtrr_solve_with_fallback_ex(0xE0000000UL, 0xF8000000UL, 0x01300000UL, 0x00800000UL,
                                           6UL, 5UL, 0xFUL, &plan, &cov)) {
        assert(cov >= 0x00800000UL && cov <= 0x01300000UL);
        check_full_layout(&plan, 6UL, 36U, 0xE0000000UL, 0xF8000000UL, cov, 5UL);
    }

    /* Non-power-of-two full size (20 MiB) fails (Plan 3 needs 8, Plan 1 needs 7),
     * 2 MiB-aligned fb_min_size fallback succeeds with 8 MiB in 6 MTRRs (DEF_TYPE=UC). */
    memset(&plan, 0, sizeof(plan));
    assert(rebios_mtrr_solve_with_fallback_ex(0xE0000000UL, 0xF8000000UL, 0x01400000UL, 0x00800000UL,
                                              6UL, 3UL, 0xFUL, &plan, &cov) == 1);
    assert(cov == 0x00800000UL);
    check_full_layout(&plan, 6UL, 36U, 0xE0000000UL, 0xF8000000UL, cov, 3UL);

    /* Top-of-4GiB wrap: fb_base=0xFF000000, cov=0x01000000 (fb_end == 0) */
    memset(&plan, 0, sizeof(plan));
    assert(rebios_mtrr_solve_ex(0xE0000000UL, 0xFF000000UL, 0x01000000UL, 8UL, 5UL, 0xFUL, &plan) == 1);
    assert(plan.def_type == REBIOS_MTRR_TYPE_WB);
    check_full_layout(&plan, 8UL, 36U, 0xE0000000UL, 0xFF000000UL, 0x01000000UL, 5UL);

    /* Mask helper round-trip */
    assert(rebios_mtrr_mask_to_size(rebios_mtrr_size_to_mask_lo(0x01000000UL)) == 0x01000000UL);
    assert(rebios_mtrr_mask_to_size(rebios_mtrr_size_to_mask_lo(0x00200000UL)) == 0x00200000UL);
    assert(rebios_mtrr_mask_to_size(rebios_mtrr_size_to_mask_lo(0x80000000UL)) == 0x80000000UL);

    /* Invalid inputs rejected cleanly */
    assert(rebios_mtrr_solve_ex(0xE0000000UL, 0xD0000000UL, 0x01000000UL, 8UL, 5UL, 0xFUL, &plan) == 0);
    assert(rebios_mtrr_solve_ex(0xE0000000UL, 0xF8000000UL, 0x00000800UL, 8UL, 5UL, 0xFUL, &plan) == 0);
    assert(rebios_mtrr_solve_ex(0xE0000000UL, 0xFF000000UL, 0x02000000UL, 8UL, 5UL, 0xFUL, &plan) == 0);

    printf("  [PASS] coverage fallback, top-of-4GiB wrap, mask round-trip, invalid inputs\n");
}

static void test_legacy_32bit_wrappers(void) {
    rebios_mtrr_plan_t plan;
    unsigned long cov = 0UL;

    memset(&plan, 0, sizeof(plan));
    assert(rebios_mtrr_solve(0xE0000000UL, 0xF8000000UL, 0x01000000UL, 8UL, &plan) == 1);
    check_full_layout(&plan, 8UL, 36U, 0xE0000000UL, 0xF8000000UL, 0x01000000UL, 0UL);

    memset(&plan, 0, sizeof(plan));
    assert(rebios_mtrr_solve_with_fallback(0xE0000000UL, 0xF8000000UL, 0x01400000UL, 0x00800000UL,
                                           4UL, &plan, &cov) == 1);
    assert(cov == 0x00800000UL);
    check_full_layout(&plan, 4UL, 36U, 0xE0000000UL, 0xF8000000UL, cov, 0UL);

    printf("  [PASS] legacy 32-bit wrappers\n");
}

int main(void) {
    printf("=== rebios_mtrr host unit tests ===\n");
    test_lattepanda_iota_configs();
    test_plan1_plan2_high_wb_fallback();
    test_coverage_fallback_and_edge_cases();
    test_legacy_32bit_wrappers();
    printf("ALL TESTS PASSED\n");
    return 0;
}
