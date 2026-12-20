/*
 * rebios_mtrr.h - Shared ReBIOS Write-Combining (MT_WC) MTRR Solver
 *
 * Pure freestanding C89 header shared by:
 *   - Windows 98 / 98SE MiniVDD: drivers/display_igfx/vxd_vesa.c (OpenWatcom v2)
 *   - Windows 2000 Video Miniport: drivers/display_igfx2k/igfx2k.c (MinGW-w64)
 *
 * Converts ReBIOS's default DEF_TYPE=WB + MT_UC PCI-hole MTRRs into a valid
 * <= var_cnt configuration that assigns MT_WB to [0, tolud), MT_WC to the
 * linear framebuffer, and MT_UC to the rest of the PCI hole so ReBIOS EPT
 * flips the framebuffer leaves to MT_WC (~50x-150x write speedup).
 */

#ifndef _REBIOS_MTRR_H_
#define _REBIOS_MTRR_H_

#define REBIOS_MSR_MTRRCAP     0x000000FEUL
#define REBIOS_MSR_MTRR_DEF    0x000002FFUL
#define REBIOS_MSR_MTRR_BASE0  0x00000200UL

#define REBIOS_MTRR_TYPE_UC    0UL
#define REBIOS_MTRR_TYPE_WC    1UL
#define REBIOS_MTRR_TYPE_WB    6UL

#define REBIOS_MTRR_DEF_FE     (1UL << 10)
#define REBIOS_MTRR_DEF_E      (1UL << 11)
#define REBIOS_MTRR_MASK_VALID (1UL << 11)

typedef struct _rebios_mtrr_plan_t
{
	unsigned long base[16];
	unsigned long base_hi[16];
	unsigned long size[16];
	unsigned long size_hi[16];
	unsigned long type[16];
	unsigned long count;
	unsigned long def_type;
} rebios_mtrr_plan_t;

static __inline unsigned long rebios_mtrr_mask_to_size(unsigned long mask_lo)
{
	return (0UL - (mask_lo & 0xFFFFF000UL)) & 0xFFFFFFFFUL;
}

static __inline unsigned long rebios_mtrr_size_to_mask_lo(unsigned long size)
{
	return ((~(size - 1UL)) & 0xFFFFF000UL) | REBIOS_MTRR_MASK_VALID;
}

static __inline unsigned long rebios_mtrr_entry_mask_lo(
	const rebios_mtrr_plan_t *p,
	unsigned long idx)
{
	if (p->size_hi[idx] != 0UL)
	{
		return REBIOS_MTRR_MASK_VALID;
	}
	return rebios_mtrr_size_to_mask_lo(p->size[idx]);
}

static __inline unsigned long rebios_mtrr_entry_mask_hi(
	const rebios_mtrr_plan_t *p,
	unsigned long idx,
	unsigned long phys_mask_hi)
{
	if (p->size_hi[idx] != 0UL)
	{
		return (~(p->size_hi[idx] - 1UL)) & phys_mask_hi;
	}
	return phys_mask_hi;
}

static int rebios_mtrr_append_range(
	unsigned long start,
	unsigned long end,
	unsigned long type,
	rebios_mtrr_plan_t *p,
	unsigned long max_cnt)
{
	unsigned long cur = start & 0xFFFFFFFFUL;
	end &= 0xFFFFFFFFUL;

	if (cur == end)
	{
		return 1;
	}
	if (end != 0UL && end < cur)
	{
		return 0;
	}
	for (;;)
	{
		unsigned long blk = 0x80000000UL;
		if (!(end == 0UL && cur == 0UL))
		{
			unsigned long rem = (end == 0UL) ? (((~cur) & 0xFFFFFFFFUL) + 1UL) : (end - cur);
			while (blk > rem || (cur & (blk - 1UL)) != 0UL)
			{
				blk >>= 1;
			}
		}
		if (blk < 0x1000UL || p->count >= max_cnt)
		{
			return 0;
		}
		p->base[p->count] = cur;
		p->base_hi[p->count] = 0UL;
		p->size[p->count] = blk;
		p->size_hi[p->count] = 0UL;
		p->type[p->count] = type;
		p->count++;
		cur = (cur + blk) & 0xFFFFFFFFUL;
		if (end == 0UL)
		{
			if (cur == 0UL) break;
		}
		else if (cur >= end)
		{
			break;
		}
	}
	return 1;
}

static int rebios_mtrr_append_high_wb(
	unsigned long high_end_4g,
	unsigned long phys_mask_hi,
	rebios_mtrr_plan_t *p,
	unsigned long max_cnt)
{
	unsigned long cur;

	if (high_end_4g <= 1UL)
	{
		return 1;
	}
	if (phys_mask_hi == 0UL)
	{
		return 0;
	}
	cur = 1UL;
	while (cur < high_end_4g)
	{
		unsigned long blk = cur & (((~cur) & 0xFFFFFFFFUL) + 1UL);
		while (blk > 1UL && (cur | (blk - 1UL)) > phys_mask_hi)
		{
			blk >>= 1;
		}
		if (cur > phys_mask_hi || (cur | (blk - 1UL)) > phys_mask_hi || p->count >= max_cnt)
		{
			return 0;
		}
		p->base[p->count] = 0UL;
		p->base_hi[p->count] = cur;
		p->size[p->count] = 0UL;
		p->size_hi[p->count] = blk;
		p->type[p->count] = REBIOS_MTRR_TYPE_WB;
		p->count++;
		if (((cur + blk) & 0xFFFFFFFFUL) <= cur)
		{
			break;
		}
		cur = (cur + blk) & 0xFFFFFFFFUL;
	}
	return 1;
}

static int rebios_mtrr_solve_ex(
	unsigned long tolud,
	unsigned long fb_base,
	unsigned long cov,
	unsigned long var_cnt,
	unsigned long high_end_4g,
	unsigned long phys_mask_hi,
	rebios_mtrr_plan_t *best)
{
	unsigned long fb_end;
	unsigned long align;
	int have_best = 0;
	rebios_mtrr_plan_t cand;

	if (cov < 0x1000UL || fb_base < tolud)
	{
		return 0;
	}
	fb_end = (fb_base + cov) & 0xFFFFFFFFUL;
	if (fb_base > (0xFFFFFFFFUL - cov) && fb_end != 0UL)
	{
		return 0;
	}

	/* Priority 1 (Plan 3): Subtractive hole-splitting with DEF_TYPE = WB.
	 * Preserves ReBIOS's WB default for all RAM >= 4 GiB with zero extra MTRRs. */
	cand.count = 0UL;
	cand.def_type = REBIOS_MTRR_TYPE_WB;
	if (rebios_mtrr_append_range(tolud, fb_base, REBIOS_MTRR_TYPE_UC, &cand, var_cnt) &&
	    rebios_mtrr_append_range(fb_base, fb_end, REBIOS_MTRR_TYPE_WC, &cand, var_cnt) &&
	    (fb_end == 0UL || rebios_mtrr_append_range(fb_end, 0UL, REBIOS_MTRR_TYPE_UC, &cand, var_cnt)))
	{
		*best = cand;
		return 1;
	}

	/* Priority 2 (Plan 1): Additive WB [0, tolud) + WC [fb_base, fb_end) + high WB, DEF_TYPE = UC */
	cand.count = 0UL;
	cand.def_type = REBIOS_MTRR_TYPE_UC;
	if (rebios_mtrr_append_range(0UL, tolud, REBIOS_MTRR_TYPE_WB, &cand, var_cnt) &&
	    rebios_mtrr_append_range(fb_base, fb_end, REBIOS_MTRR_TYPE_WC, &cand, var_cnt) &&
	    rebios_mtrr_append_high_wb(high_end_4g, phys_mask_hi, &cand, var_cnt))
	{
		*best = cand;
		have_best = 1;
	}

	/* Priority 2 (Plan 2): Additive WB [0, wb_top) + subtractive UC [tolud, wb_top) + WC [fb_base, fb_end) + high WB, DEF_TYPE = UC */
	for (align = 0x01000000UL; align <= 0x40000000UL; align <<= 1)
	{
		unsigned long wb_top = ((tolud + (align - 1UL)) & ~(align - 1UL)) & 0xFFFFFFFFUL;
		if (wb_top > tolud && wb_top <= fb_base)
		{
			cand.count = 0UL;
			cand.def_type = REBIOS_MTRR_TYPE_UC;
			if (rebios_mtrr_append_range(0UL, wb_top, REBIOS_MTRR_TYPE_WB, &cand, var_cnt) &&
			    rebios_mtrr_append_range(tolud, wb_top, REBIOS_MTRR_TYPE_UC, &cand, var_cnt) &&
			    rebios_mtrr_append_range(fb_base, fb_end, REBIOS_MTRR_TYPE_WC, &cand, var_cnt) &&
			    rebios_mtrr_append_high_wb(high_end_4g, phys_mask_hi, &cand, var_cnt))
			{
				if (!have_best || cand.count < best->count)
				{
					*best = cand;
					have_best = 1;
				}
			}
		}
	}

	return have_best;
}

static int rebios_mtrr_solve(
	unsigned long tolud,
	unsigned long fb_base,
	unsigned long cov,
	unsigned long var_cnt,
	rebios_mtrr_plan_t *best)
{
	return rebios_mtrr_solve_ex(tolud, fb_base, cov, var_cnt, 0UL, 0UL, best);
}

static int rebios_mtrr_solve_with_fallback_ex(
	unsigned long tolud,
	unsigned long fb_base,
	unsigned long fb_size,
	unsigned long fb_min_size,
	unsigned long var_cnt,
	unsigned long high_end_4g,
	unsigned long phys_mask_hi,
	rebios_mtrr_plan_t *best,
	unsigned long *chosen_cov_out)
{
	unsigned long full_cov = fb_size & ~0xFFFUL;

	if (rebios_mtrr_solve_ex(tolud, fb_base, full_cov, var_cnt, high_end_4g, phys_mask_hi, best))
	{
		if (chosen_cov_out) *chosen_cov_out = full_cov;
		return 1;
	}
	if (fb_min_size > 0UL && fb_min_size <= 0xFFE00000UL)
	{
		unsigned long cov2 = (fb_min_size + 0x1FFFFFUL) & ~0x1FFFFFUL;
		if (cov2 > full_cov) cov2 = full_cov;
		if (rebios_mtrr_solve_ex(tolud, fb_base, cov2, var_cnt, high_end_4g, phys_mask_hi, best))
		{
			if (chosen_cov_out) *chosen_cov_out = cov2;
			return 1;
		}
	}
	if (fb_min_size > 0UL && fb_min_size <= 0xFFF00000UL)
	{
		unsigned long cov3 = (fb_min_size + 0xFFFFFUL) & ~0xFFFFFUL;
		if (cov3 > full_cov) cov3 = full_cov;
		if (rebios_mtrr_solve_ex(tolud, fb_base, cov3, var_cnt, high_end_4g, phys_mask_hi, best))
		{
			if (chosen_cov_out) *chosen_cov_out = cov3;
			return 1;
		}
	}
	return 0;
}

static int rebios_mtrr_solve_with_fallback(
	unsigned long tolud,
	unsigned long fb_base,
	unsigned long fb_size,
	unsigned long fb_min_size,
	unsigned long var_cnt,
	rebios_mtrr_plan_t *best,
	unsigned long *chosen_cov_out)
{
	return rebios_mtrr_solve_with_fallback_ex(
		tolud, fb_base, fb_size, fb_min_size, var_cnt, 0UL, 0UL, best, chosen_cov_out);
}

#endif /* _REBIOS_MTRR_H_ */
