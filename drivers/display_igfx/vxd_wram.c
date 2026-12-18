/*****************************************************************************

Copyright (c) 2025 Jaroslav Hensl <emulator@emulace.cz>

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.

*****************************************************************************/

#include "winhack.h"
#include "vmm.h"
#include "vxd.h"

#include "vxd_lib.h"
#include "3d_accel.h"
#include "vxd_halloc.h"

#include "code32.h"

#include "wram.h"

wram_t *wram = NULL;

BOOL wram_init(DWORD bytes)
{
	DWORD x;
	DWORD pages = RoundToPages(bytes);

	if(pages < 16) return FALSE;

	wram = (wram_t*)_PageAllocate(pages, PG_SYS, 0, 0, PAGE_ALLOC_MIN, PAGE_ALLOC_MAX, NULL, PAGEFIXED|PAGEUSEALIGN);

	if(wram == NULL)
	{
		dbg_printf("wram_init: _PageAllocate FAILURE\n");
		return FALSE;
	}

	memset(wram, 0, WRAM_FB_TOP); // clear first 3 pages
	
	for(x = 0; x < 256; x++)
	{
		wram->gamma.red[x]   = x;
		wram->gamma.green[x] = x;
		wram->gamma.blue[x]  = x;
		wram->palette[x].dw  = ((x << 16) | (x << 8) | x);
	}

	/* default screen */
	wram->regs.s.fbstart = WRAM_FB_TOP;
	wram->regs.s.size    = bytes;
	wram->regs.s.width   = 640;
	wram->regs.s.height  = 480;
	wram->regs.s.mode    = MODE_32;
	wram->regs.s.pitch   = wram->regs.s.width*4;
	wram->regs.s.cursor_visible = 0;
	wram->regs.s.cursor_x = 0;
	wram->regs.s.cursor_y = 0;
	wram->regs.s.cursor_w = 0;
	wram->regs.s.cursor_h = 0;
	wram->regs.s.gamma_enable = 0;
	wram->regs.s.fbmin    = WRAM_FB_TOP;
	wram->regs.s.fbmax    = pages * P_SIZE;

	dbg_printf("WRAM init SUCCESS (regs.s.size=%ld)\n", wram->regs.s.size);

	return TRUE;
}

void wram_free(void)
{
	if(wram != NULL)
	{
		_PageFree(wram, 0);
		wram = NULL;
	}
}

static DWORD readpx8(DWORD x, DWORD y)
{
	BYTE index = ((BYTE*)wram)[wram->regs.s.fbstart + wram->regs.s.pitch*y + x];
	return wram->palette[index].dw;
}

static DWORD readpx32(DWORD x, DWORD y)
{
	DWORD *ptr32 = (DWORD*)(&(((BYTE*)wram)[wram->regs.s.fbstart + wram->regs.s.pitch*y]));
	return ptr32[x];
}

static DWORD readpx24(DWORD x, DWORD y)
{
	DWORD *ptr32 = (DWORD*)(&(((BYTE*)wram)[wram->regs.s.fbstart + wram->regs.s.pitch*y + x*3]));
	return (*ptr32) & 0x00FFFFFF; /* little endian only */
}

static DWORD readpx16(DWORD x, DWORD y)
{
	WORD px16 = ((WORD*)(&(((BYTE*)wram)[wram->regs.s.fbstart + wram->regs.s.pitch*y])))[x];
	return ((px16 & 0xF800) << 8) | ((px16 & 0x07E0) << 5) | ((px16 & 0x001F) << 3);
}

static DWORD readpx15(DWORD x, DWORD y)
{
	WORD px16 = ((WORD*)(&(((BYTE*)wram)[wram->regs.s.fbstart + wram->regs.s.pitch*y])))[x];
	return ((px16 & 0x7C00) << 9) | ((px16 & 0x03E0) << 6) | ((px16 & 0x001F) << 3);
}

static void writepx32(blit_t *blit, DWORD x, DWORD y, DWORD px32)
{
	((DWORD*)&(blit->dst[0].px8[blit->dst_pitch * y]))[x] = px32;
}

static void writepx16(blit_t *blit, DWORD x, DWORD y, DWORD px32)
{
	WORD px16 = ((px32 & 0xF80000) >> 8) | ((px32 & 0xFC00) >> 5) | ((px32 & 0xF8) >> 3);
	((WORD*)&(blit->dst[0].px8[blit->dst_pitch * y]))[x] = px16;
}

static void writepx15(blit_t *blit, DWORD x, DWORD y, DWORD px32)
{
	WORD px15 = ((px32 & 0xF80000) >> 9) | ((px32 & 0xF800) >> 6) | ((px32 & 0xF8) >> 3);
	((WORD*)&(blit->dst[0].px8[blit->dst_pitch * y]))[x] = px15;
}

static void writepx24(blit_t *blit, DWORD x, DWORD y, DWORD px32)
{
	BYTE *ptr8 = &blit->dst[0].px8[blit->dst_pitch * y + x * 3];
	ptr8[0] = (BYTE)(px32 & 0xFF);
	ptr8[1] = (BYTE)((px32 >> 8) & 0xFF);
	ptr8[2] = (BYTE)((px32 >> 16) & 0xFF);
}

typedef DWORD (*readfn_h)(DWORD x, DWORD y);
typedef void (*writefn_h)(blit_t *blit, DWORD x, DWORD y, DWORD px32);

#define SWAP_RB32(_px) ((((_px) & 0x0000FFUL) << 16) | ((_px) & 0x00FF00UL) | \
	(((_px) >> 16) & 0x0000FFUL) | ((_px) & 0xFF000000UL))

#define WRAM_ROW_BUF_PX 2048UL
static DWORD wram_row_buf[WRAM_ROW_BUF_PX];

static void copy_row32(DWORD *dst, const DWORD *src, DWORD cnt, DWORD swap_rb)
{
	if(!swap_rb)
	{
		memcpy(dst, src, cnt * 4);
	}
	else
	{
		DWORD i;
		for(i = 0; i < cnt; i++)
		{
			DWORD p = src[i];
			dst[i] = SWAP_RB32(p);
		}
	}
}

void wram_blit(blit_t *blit)
{
	readfn_h readfn = NULL;
	writefn_h writefn = NULL;
	DWORD x, y, sx, sy;
	pixel_32_t px;
	LONG cursor_ex = wram->regs.s.cursor_x + wram->regs.s.cursor_w;
	LONG cursor_ey = wram->regs.s.cursor_y + wram->regs.s.cursor_h;
	DWORD scans = blit->dst_scans;
	DWORD row_px;

	if(blit->src_sx >= blit->src_ex || blit->src_sy >= blit->src_ey) return;
	if(scans == 0) scans = 1;
	row_px = blit->src_ex - blit->src_sx;

	/* Fast scanline path: 32bpp -> 32bpp unscaled without gamma (typical GOP 1920x1080x32).
	 * Honors arbitrary hardware BytesPerScanLine (blit->dst_pitch) and optional RGB swap.
	 */
	if(wram->regs.s.mode == MODE_32 && blit->dst_mode == MODE_32 &&
		scans == 1 && !wram->regs.s.gamma_enable)
	{
		BYTE *src_base = &(((BYTE*)wram)[wram->regs.s.fbstart]);
		BYTE *dst_base = blit->dst[0].px8;
		DWORD src_pitch = wram->regs.s.pitch;
		DWORD dst_pitch = blit->dst_pitch;

		for(y = blit->src_sy; y < blit->src_ey; y++)
		{
			DWORD *src_row = ((DWORD*)(src_base + src_pitch * y)) + blit->src_sx;
			DWORD *dst_row = ((DWORD*)(dst_base + dst_pitch * (blit->dst_pady + y))) + (blit->dst_padx + blit->src_sx);

			if(!wram->regs.s.cursor_visible ||
				(LONG)y < wram->regs.s.cursor_y || (LONG)y >= cursor_ey)
			{
				copy_row32(dst_row, src_row, row_px, blit->dst_rgb_swap);
			}
			else
			{
				LONG scx0 = (wram->regs.s.cursor_x > (LONG)blit->src_sx) ? wram->regs.s.cursor_x : (LONG)blit->src_sx;
				LONG scx1 = (cursor_ex < (LONG)blit->src_ex) ? cursor_ex : (LONG)blit->src_ex;

				if(scx0 >= scx1)
				{
					copy_row32(dst_row, src_row, row_px, blit->dst_rgb_swap);
				}
				else
				{
					DWORD cx0 = (DWORD)scx0;
					DWORD cx1 = (DWORD)scx1;
					DWORD left_px = cx0 - blit->src_sx;
					DWORD cur_row_off = (y - wram->regs.s.cursor_y) * CURSOR_DMAX;
					if(left_px > 0)
					{
						copy_row32(dst_row, src_row, left_px, blit->dst_rgb_swap);
					}
					for(x = cx0; x < cx1; x++)
					{
						DWORD idx = x - blit->src_sx;
						DWORD cp = cur_row_off + (x - wram->regs.s.cursor_x);
						DWORD val = src_row[idx];
						val &= wram->cursor.andmask[cp];
						val ^= wram->cursor.xormask[cp];
						dst_row[idx] = blit->dst_rgb_swap ? SWAP_RB32(val) : val;
					}
					if(cx1 < blit->src_ex)
					{
						DWORD right_off = cx1 - blit->src_sx;
						copy_row32(dst_row + right_off, src_row + right_off, blit->src_ex - cx1, blit->dst_rgb_swap);
					}
				}
			}
		}
		return;
	}

	/* Fast row-buffered path into 32bpp WC VRAM (handles scaled 32bpp and 8/15/16bpp).
	 * Converts and scales one full scanline in WB cache, then blasts sequential rows via rep movsd.
	 */
	if(blit->dst_mode == MODE_32 && !wram->regs.s.gamma_enable &&
		((wram->regs.s.mode == MODE_32 && scans >= 2) ||
		 wram->regs.s.mode == MODE_16 || wram->regs.s.mode == MODE_15 ||
		 wram->regs.s.mode == MODE_8) &&
		row_px <= WRAM_ROW_BUF_PX && scans <= (WRAM_ROW_BUF_PX / row_px))
	{
		BYTE *src_base = &(((BYTE*)wram)[wram->regs.s.fbstart]);
		BYTE *dst_base = blit->dst[0].px8;
		DWORD src_pitch = wram->regs.s.pitch;
		DWORD dst_pitch = blit->dst_pitch;
		DWORD src_mode = wram->regs.s.mode;
		DWORD swap_rb = blit->dst_rgb_swap;
		DWORD dst_row_bytes = row_px * scans * 4UL;
		DWORD dst_x_off = (blit->dst_padx + blit->src_sx * scans) * 4UL;

		for(y = blit->src_sy; y < blit->src_ey; y++)
		{
			BYTE *src_row = src_base + src_pitch * y;
			DWORD *outp = wram_row_buf;
			DWORD cur_row = (wram->regs.s.cursor_visible &&
			                 (LONG)y >= wram->regs.s.cursor_y && (LONG)y < cursor_ey) ? 1UL : 0UL;
			DWORD cur_row_off = cur_row ? ((DWORD)((LONG)y - wram->regs.s.cursor_y) * CURSOR_DMAX) : 0UL;
			DWORD dy0;

			if(src_mode == MODE_32)
			{
				const DWORD *s32 = (const DWORD *)src_row;
				for(x = blit->src_sx; x < blit->src_ex; x++)
				{
					DWORD val = s32[x];
					if(cur_row && (LONG)x >= wram->regs.s.cursor_x && (LONG)x < cursor_ex)
					{
						DWORD cp = cur_row_off + (DWORD)((LONG)x - wram->regs.s.cursor_x);
						val &= wram->cursor.andmask[cp];
						val ^= wram->cursor.xormask[cp];
					}
					if(swap_rb) val = SWAP_RB32(val);
					for(sx = 0; sx < scans; sx++) *outp++ = val;
				}
			}
			else if(src_mode == MODE_16)
			{
				const WORD *s16 = (const WORD *)src_row;
				for(x = blit->src_sx; x < blit->src_ex; x++)
				{
					DWORD px16 = s16[x];
					DWORD val = ((px16 & 0xF800UL) << 8) | ((px16 & 0x07E0UL) << 5) | ((px16 & 0x001FUL) << 3);
					if(cur_row && (LONG)x >= wram->regs.s.cursor_x && (LONG)x < cursor_ex)
					{
						DWORD cp = cur_row_off + (DWORD)((LONG)x - wram->regs.s.cursor_x);
						val &= wram->cursor.andmask[cp];
						val ^= wram->cursor.xormask[cp];
					}
					if(swap_rb) val = SWAP_RB32(val);
					for(sx = 0; sx < scans; sx++) *outp++ = val;
				}
			}
			else if(src_mode == MODE_15)
			{
				const WORD *s15 = (const WORD *)src_row;
				for(x = blit->src_sx; x < blit->src_ex; x++)
				{
					DWORD px15 = s15[x];
					DWORD val = ((px15 & 0x7C00UL) << 9) | ((px15 & 0x03E0UL) << 6) | ((px15 & 0x001FUL) << 3);
					if(cur_row && (LONG)x >= wram->regs.s.cursor_x && (LONG)x < cursor_ex)
					{
						DWORD cp = cur_row_off + (DWORD)((LONG)x - wram->regs.s.cursor_x);
						val &= wram->cursor.andmask[cp];
						val ^= wram->cursor.xormask[cp];
					}
					if(swap_rb) val = SWAP_RB32(val);
					for(sx = 0; sx < scans; sx++) *outp++ = val;
				}
			}
			else
			{
				const BYTE *s8 = src_row;
				for(x = blit->src_sx; x < blit->src_ex; x++)
				{
					DWORD val = wram->palette[s8[x]].dw;
					if(cur_row && (LONG)x >= wram->regs.s.cursor_x && (LONG)x < cursor_ex)
					{
						DWORD cp = cur_row_off + (DWORD)((LONG)x - wram->regs.s.cursor_x);
						val &= wram->cursor.andmask[cp];
						val ^= wram->cursor.xormask[cp];
					}
					if(swap_rb) val = SWAP_RB32(val);
					for(sx = 0; sx < scans; sx++) *outp++ = val;
				}
			}

			dy0 = blit->dst_pady + y * scans;
			for(sy = 0; sy < scans; sy++)
			{
				memcpy(dst_base + dst_pitch * (dy0 + sy) + dst_x_off, wram_row_buf, dst_row_bytes);
			}
		}
		return;
	}

	/* Direct 8bpp -> 8bpp path (for 8bpp-only VBE hardware modes) */
	if(wram->regs.s.mode == MODE_8 && blit->dst_mode == MODE_8)
	{
		BYTE *src_base = &(((BYTE*)wram)[wram->regs.s.fbstart]);
		BYTE *dst_base = blit->dst[0].px8;
		DWORD src_pitch = wram->regs.s.pitch;
		DWORD dst_pitch = blit->dst_pitch;

		for(y = blit->src_sy; y < blit->src_ey; y++)
		{
			BYTE *src_row = src_base + src_pitch * y;
			if(scans == 1)
			{
				BYTE *dst_row = dst_base + dst_pitch * (blit->dst_pady + y) + blit->dst_padx + blit->src_sx;
				memcpy(dst_row, src_row + blit->src_sx, blit->src_ex - blit->src_sx);
			}
			else
			{
				for(x = blit->src_sx; x < blit->src_ex; x++)
				{
					BYTE idx8 = src_row[x];
					for(sy = 0; sy < scans; sy++)
					{
						BYTE *dst_row = dst_base + dst_pitch * (blit->dst_pady + y * scans + sy) + blit->dst_padx + x * scans;
						for(sx = 0; sx < scans; sx++)
						{
							dst_row[sx] = idx8;
						}
					}
				}
			}
		}
		return;
	}

	switch(wram->regs.s.mode)
	{
		case MODE_32: readfn = readpx32; break;
		case MODE_24: readfn = readpx24; break;
		case MODE_16: readfn = readpx16; break;
		case MODE_15: readfn = readpx15; break;
		case MODE_8:  readfn = readpx8;  break;
	}

	switch(blit->dst_mode)
	{
		case MODE_32: writefn = writepx32; break;
		case MODE_24: writefn = writepx24; break;
		case MODE_16: writefn = writepx16; break;
		case MODE_15: writefn = writepx15; break;
	}

	if(readfn == NULL || writefn == NULL) return;

	//dbg_printf("wram_blit, mode=%d -> mode=%d, dst=%lX\n", wram->regs.s.mode, blit->dst_mode, blit->dst[0].flat.dw);

	for(y = blit->src_sy; y < blit->src_ey; y++)
	{
		for(x = blit->src_sx; x < blit->src_ex; x++)
		{
			px.dw = readfn(x, y);
			if(wram->regs.s.gamma_enable)
			{
				px.c.r = wram->gamma.red[px.c.r];
				px.c.g = wram->gamma.green[px.c.g];
				px.c.b = wram->gamma.blue[px.c.b];
			}
			if(wram->regs.s.cursor_visible)
			{
				if((LONG)x >= wram->regs.s.cursor_x && (LONG)x < cursor_ex)
				{
					if((LONG)y >= wram->regs.s.cursor_y && (LONG)y < cursor_ey)
					{
						DWORD cp = ((y - wram->regs.s.cursor_y)*CURSOR_DMAX) + (x - wram->regs.s.cursor_x);
						px.dw &= wram->cursor.andmask[cp];
						px.dw ^= wram->cursor.xormask[cp];
					}
				}
			}
			if(blit->dst_rgb_swap)
			{
				BYTE tmp = px.c.r;
				px.c.r = px.c.b;
				px.c.b = tmp;
			}

			for(sy = 0; sy < scans; sy++)
			{
				for(sx = 0; sx < scans; sx++)
				{
					writefn(blit,
						blit->dst_padx + x*scans + sx,
						blit->dst_pady + y*scans + sy,
						px.dw);
				}
			}
		}
	}
}

void wram_clear_target(blit_t *blit)
{
	DWORD y;
	DWORD bytes_per_px = 0;
	DWORD row_bytes;

	switch(blit->dst_mode)
	{
		case MODE_32: bytes_per_px = 4; break;
		case MODE_24: bytes_per_px = 3; break;
		case MODE_16: bytes_per_px = 2; break;
		case MODE_15: bytes_per_px = 2; break;
		case MODE_8:  bytes_per_px = 1; break;
	}

	if(bytes_per_px == 0 || blit->dst[0].px8 == NULL) return;

	row_bytes = blit->dst_w * bytes_per_px;
	if(row_bytes > blit->dst_pitch)
	{
		row_bytes = blit->dst_pitch;
	}

	for(y = 0; y < blit->dst_h; y++)
	{
		memset(&blit->dst[0].px8[blit->dst_pitch * y], 0, row_bytes);
	}
}

void wram_clear()
{
	BYTE *ptr = &(((BYTE*)wram)[wram->regs.s.fbstart]);	
	memset(ptr, 0, wram->regs.s.pitch * wram->regs.s.height);
}

BOOL wram_swap(void *virtptr, blit_t *blit)
{
	flat_t flat_wram;
	flat_t flat_ptr;
	DWORD frame_size;

	flat_wram.ptr = wram;
	flat_ptr.ptr = virtptr;
	frame_size = wram->regs.s.pitch * wram->regs.s.height;

	if(flat_ptr.dw >= (flat_wram.dw + WRAM_FB_TOP) &&
		frame_size <= wram->regs.s.size &&
		(flat_ptr.dw - flat_wram.dw) <= (wram->regs.s.size - frame_size))
	{
		wram->regs.s.fbstart = flat_ptr.dw - flat_wram.dw;
		
		if(blit != NULL)
		{
			blit->num_changes = 1;
			blit->src_sx = 0;
			blit->src_sy = 0;
			blit->src_ex = wram->regs.s.width;
			blit->src_ey = wram->regs.s.height;
			blit->num_rects = 1;
			blit->rects[0].sx = 0;
			blit->rects[0].sy = 0;
			blit->rects[0].ex = wram->regs.s.width;
			blit->rects[0].ey = wram->regs.s.height;
		}
		
		return TRUE;
	}

	return FALSE;
}

#define SWAP_DW(_a, _b) do{\
	DWORD swtmp = _a; \
	_a = _b; \
	_b = swtmp;}while(0)

void wram_changes(blit_t *blit, DWORD sx, DWORD sy, DWORD ex, DWORD ey)
{
	DWORD w = wram->regs.s.width;
	DWORD h = wram->regs.s.height;
	DWORD i;
	DWORD merged = 0;

	if(sx > ex)
	{
		SWAP_DW(sx, ex);
	}

	if(sy > ey)
	{
		SWAP_DW(sy, ey);
	}

	if(sx >= w) sx = w ? (w - 1) : 0;
	if(ex >  w) ex = w;
	if(sy >= h) sy = h ? (h - 1) : 0;
	if(ey >  h) ey = h;

	if(sx >= ex || sy >= ey) return;

	if(blit->num_changes == 0)
	{
		blit->src_sx = sx;
		blit->src_ex = ex;
		blit->src_sy = sy;
		blit->src_ey = ey;
	}
	else
	{
		if(sx < blit->src_sx) blit->src_sx = sx;
		if(sy < blit->src_sy) blit->src_sy = sy;
		if(ex > blit->src_ex) blit->src_ex = ex;
		if(ey > blit->src_ey) blit->src_ey = ey;
	}

	if(blit->num_rects == 0)
	{
		blit->rects[0].sx = sx;
		blit->rects[0].sy = sy;
		blit->rects[0].ex = ex;
		blit->rects[0].ey = ey;
		blit->num_rects = 1;
	}
	else
	{
		for(i = 0; i < blit->num_rects; i++)
		{
			blit_rect_t *r = &blit->rects[i];
			if(sx <= (r->ex + 16UL) && (ex + 16UL) >= r->sx &&
			   sy <= (r->ey + 16UL) && (ey + 16UL) >= r->sy)
			{
				if(sx < r->sx) r->sx = sx;
				if(sy < r->sy) r->sy = sy;
				if(ex > r->ex) r->ex = ex;
				if(ey > r->ey) r->ey = ey;
				merged = 1;
				break;
			}
		}
		if(!merged)
		{
			if(blit->num_rects < BLIT_MAX_RECTS)
			{
				blit_rect_t *r = &blit->rects[blit->num_rects++];
				r->sx = sx;
				r->sy = sy;
				r->ex = ex;
				r->ey = ey;
			}
			else
			{
				blit->rects[0].sx = blit->src_sx;
				blit->rects[0].sy = blit->src_sy;
				blit->rects[0].ex = blit->src_ex;
				blit->rects[0].ey = blit->src_ey;
				blit->num_rects = 1;
			}
		}
	}

	blit->num_changes++;
}
