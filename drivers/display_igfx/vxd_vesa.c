/**************************************************************************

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
#ifndef VESA
#define VESA
#endif

#include "winhack.h"
#include "vmm.h"
#include "vxd.h"

#include "wram.h"
#include "async.h"

#include "vxd_lib.h"
#include "3d_accel.h"

#include "boxvint.h" /* VGA regitry */

#include "vesa.h"
#include "mtrr.h"

#define IO_IN8
#define IO_OUT8
#include "io32.h"

#include "vxd_terror.h"

#include "code32.h"

#define CHOOSE_SCREEN_FREQ

#define ISA_LFB 0xE0000000UL
#define V86_PAGE 0xB0 /* Is this OK? Any collisions? */

extern FBHDA_t *hda;
extern LONG fb_lock_cnt;
extern DWORD ThisVM;
extern ULONG hda_sem;

static char vesa_vxd_name[] = "igfx98.vxd";

#define VESA_MODE_MAX_FREQS 16

typedef struct vesa_mode
{
	DWORD width;
	DWORD height;
	DWORD bpp;
	DWORD pitch;
	DWORD phy;
	WORD  mode_id;
	WORD  flags;
	BYTE  rgb_swap;
	WORD  freqs[VESA_MODE_MAX_FREQS];
} vesa_mode_t;

static vesa_mode_t *vesa_modes = NULL;
static DWORD vesa_modes_cnt = 0;
WORD vesa_version = 0;
static DWORD vesa_caps = 0;
static int act_mode = -1;
static DWORD video_bpp;
static DWORD video_pitch;
static BOOL vga_mode = TRUE;
static BOOL mttr_was_set = FALSE;
static BOOL timer_set = FALSE;
static BOOL rebios_detected = FALSE;
static int  rebios_native_mode = -1;
static BOOL rebios_direct_active = FALSE;
static BYTE *rebios_ica_page = NULL;

#define REBIOS_ICA_OFFSET 0x4F0UL
#define REBIOS_ICA_SIG0   0x58464749UL /* "IGFX" */
#define REBIOS_ICA_SIG1   0x52494452UL /* "RDIR" */

static blit_t wblit;
static volatile LONG vesa_mode_busy = 0;
static volatile LONG vesa_draw_busy = 0;
static volatile DWORD swap_seq = 0;

static DWORD vesa_irq_save(void)
{
	DWORD flags = 0;
	_asm {
		pushfd
		pop eax
		cli
		mov [flags], eax
	}
	return flags;
}

static void vesa_irq_restore(DWORD flags)
{
	_asm {
		mov eax, [flags]
		push eax
		popfd
	}
}

static void VESA_draw(blit_t *blit);

/* from gtf.c */
void gtf_calc(DWORD w, DWORD h, DWORD freq, vesa_crtc_info_t *crtc_info);
void gtf_update_pclk(vesa_crtc_info_t *crtc_info, long pclk);

/* vxd_mouse.vxd */
BOOL mouse_get_rect(DWORD *ptr_left, DWORD *ptr_top,
	DWORD *ptr_right, DWORD *ptr_bottom);

static CRS_32 reg_state;

/* Call VBIOS in V86 mode */
void vesa_bios_V86(CRS_32 *V86regs)
{
	CRS_32 *pstate = &reg_state;
	
	_asm    push      ebx
	_asm    push      edi
	_asm    push      esi
	// sizeof(CRS_32) = 108
	_asm    mov       ebx, [ThisVM]
	_asm    mov       ecx, [V86regs]
	_asm    mov       edi, [pstate]
  /* save state */
	//_asm    sub       esp, 128
	//_asm    mov       edi, esp
	VMMCall(Save_Client_State);
	/* switch to V86regs */
	_asm   mov        esi, ecx
	VMMCall(Restore_Client_State)
	/* V86 INT */
	VMMCall(Begin_Nest_V86_Exec);
	_asm    mov       eax, 10h
	VMMCall(Exec_Int);
	VMMCall(End_Nest_Exec);
	/* copy result state to V86regs */
	_asm   mov       edi, [V86regs]
	VMMCall(Save_Client_State);
	/* restore state regs */
	//_asm    mov       esi, esp
	_asm   mov       esi, [pstate]
	VMMCall(Restore_Client_State)
	_asm   pop       esi
	_asm   pop       edi
	_asm   pop       ebx
	//_asm    add       esp, 128
}

/* Call VBIOS in PM16 mode, but without ability of change segment  */
void vesa_bios(CRS_32 *V86regs)
{
	DWORD ret_esi = 0;
	_asm
	{
		pushad
		mov esi, [V86regs]
		mov eax, [esi+0x1C]
		mov ebx, [esi+0x10]
		mov ecx, [esi+0x18]
		mov edx, [esi+0x14]
		mov edi, [esi+0x00]
		mov esi, [esi+0x04]
		push dword ptr 10h
	};
	VMMCall(Exec_VxD_Int);
	//VMMCall(_ExecVxDIntMustComplete);
	_asm
	{
		mov [ret_esi], esi
		mov esi, [V86regs]
		mov [esi+0x1C], eax
		mov [esi+0x10], ebx
		mov [esi+0x18], ecx
		mov [esi+0x14], edx
		mov [esi+0x00], edi
		mov eax, [ret_esi]
		mov [esi+0x04], eax
		popad
	};
}

void load_client_state(CRS_32 *V86regs)
{
//	_asm   mov       edi, [V86regs]
//	VMMCall(Save_Client_State);

//	VMCB_t *vm = (VMCB_t*)ThisVM;
//	memcpy(V86regs, vm->CB_Client_Pointer, sizeof(CRS_32));
//	V86regs->Client_EBP = ThisVM;
/*
 * DDK: Note: If the mini-VDD needs to make calls to Exec_Int or Exec_VxD_Int
 * in order to set the hardware from hi-res mode back to VGA mode during
 * a PRE_HIRES_TO_VGA call, it should make sure that EBP points to client
 * registers for the Current VM. The Main VDD does not guarantee this when
 * it calls the mini-VDD. Since all calls to Exec_Int and Exec_VxD_Int happen
 * in the context of the current VM, you must make the call to the function
 * Get_Cur_VM_Handle and then establish EBP to point to the client registers
 * for that VM before making any calls to the BIOS. 
 */
 
	VMCB_t *vm = (VMCB_t*)Get_Cur_VM_Handle();
	memcpy(V86regs, vm->CB_Client_Pointer, sizeof(CRS_32));
	V86regs->Client_EBP = (DWORD)vm;
}

static DWORD vesa_buf_v86;
static void *vesa_buf;
static DWORD vesa_buf_phy;
static vesa_palette_entry_t *vesa_pal;
static int vesa_pal_bits = 6;

//static DWORD vesa_buf_pm16 = 0;

static BOOL vesa_valid = FALSE;

static DWORD conf_dos_window = 0;
static DWORD conf_hw_double_buf = 0;
static DWORD conf_mtrr = 1;

#define MODE_OFFSET 1024
#define CRTC_OFFSET 2048
#define PAL_OFFSET  3072 // pal size = 4*256

#ifdef CHOOSE_SCREEN_FREQ
static DWORD clock_to_test[] = {120, 110, 100, 85, 75, 72, 70, 60, 50, 0}; // 30 and 25 not usable by GTF
#endif

#define V86_SEG(_lin) ((_lin) >> 4)
#define V86_OFF(_lin) ((_lin) & 0xF)

#define LIN_FROM_V86(_flatptr) ((((_flatptr) >> 12) & 0xFFFF0UL) + ((_flatptr) & 0xFFFFUL))

#define VESA_SUCC(_r) (((_r).Client_EAX & 0xFFFF)==0x004F)

static void offset_calc(DWORD offset, DWORD *ox, DWORD *oy)
{
	DWORD ps = ((video_bpp+7)/8);
	if(video_pitch == 0 || ps == 0)
	{
		*ox = 0;
		*oy = 0;
		return;
	}
	*oy = offset/video_pitch;
	*ox = (offset % video_pitch)/ps;
}

static void alloc_modes_info(DWORD cnt)
{
	DWORD vesa_modes_pages = ((sizeof(vesa_mode_t) * cnt) + P_SIZE - 1) / P_SIZE;
	vesa_modes = (vesa_mode_t*)_PageAllocate(vesa_modes_pages, PG_SYS, 0, 0x0, PAGE_ALLOC_MIN, PAGE_ALLOC_MAX, NULL, PAGEZEROINIT);
	dbg_printf("vesa_modes = %lX\n", vesa_modes);
	vesa_modes_cnt = 0;
}

static DWORD VESA_pitch(DWORD width, DWORD bpp)
{
	DWORD bp = (bpp + 7) / 8;
	return (bp * width + (FBHDA_ROW_ALIGN-1)) & (~((DWORD)FBHDA_ROW_ALIGN-1));
}

#define DSWAP(_a, _i, _j) {WORD tmp = _a[_i]; _a[_i] = _a[_j]; _a[_j] = tmp;}

#ifdef CHOOSE_SCREEN_FREQ
/* begin mode list with 60 Hz, 50 Hz and the higher freqs */
static void mode_sort_freqs(int m)
{
	int k = 0;
	int f60 = -1;
	int f50 = -1;

	while(vesa_modes[m].freqs[k] != 0)
	{
		if(vesa_modes[m].freqs[k] == 50)	f50 = k;
		if(vesa_modes[m].freqs[k] == 60)	f60 = k;
		k++;
	}
	
	k = 0;
	if(f60 >= 0)
	{
		DSWAP(vesa_modes[m].freqs, k, f60);
		k++;
	}
	
	if(f50 >= 0)
	{
		DSWAP(vesa_modes[m].freqs, k, f50);
		k++;
	}
}

#endif

DWORD vram_phy = 0;

extern const char reg_path[];
static const char VESA_conf_path[] = "Software\\vmdisp9x\\vesa";
#ifdef DBGPRINT
static BYTE *first_mb;
#endif

static BOOL vesa_str_has_rebios(DWORD v86_far_ptr)
{
	DWORD lin = LIN_FROM_V86(v86_far_ptr);
	const BYTE *s;
	DWORD i;

	if(lin < 0xC0000UL || lin >= 0xFFFF0UL)
	{
		return FALSE;
	}
	s = (const BYTE *)lin;
	for(i = 0; i < 48UL && s[i] != 0; i++)
	{
		if(s[i] == 'R' && s[i + 1] == 'e' && s[i + 2] == 'B' &&
		   s[i + 3] == 'I' && s[i + 4] == 'O' && s[i + 5] == 'S')
		{
			return TRUE;
		}
	}
	return FALSE;
}

static void rebios_set_ica_marker(BOOL active, DWORD w, DWORD h)
{
	volatile DWORD *ica;

	if(rebios_ica_page == NULL)
	{
		BYTE *p = (BYTE *)_MapPhysToLinear(0, 0x1000UL, 0);
		if(p == NULL || p == INVALID_FLAT_ADDRESS)
		{
			return;
		}
		rebios_ica_page = p;
	}
	ica = (volatile DWORD *)(rebios_ica_page + REBIOS_ICA_OFFSET);
	if(active)
	{
		ica[2] = w;
		ica[3] = h;
		ica[1] = REBIOS_ICA_SIG1;
		ica[0] = REBIOS_ICA_SIG0;
	}
	else
	{
		ica[0] = 0;
		ica[1] = 0;
		ica[2] = 0;
		ica[3] = 0;
	}
}

void VESA_load_vbios_pm();

BOOL VESA_init_hw()
{
	DWORD flat;
	DWORD conf_vram_limit = 32;
	DWORD wram_size = 32;
	
	dbg_printf("VESA init begin...\n");

	RegReadConf(HKEY_LOCAL_MACHINE, reg_path,       "WRAMSize",         &wram_size);
	RegReadConf(HKEY_LOCAL_MACHINE, VESA_conf_path, "VRAMLimit",        &conf_vram_limit);
	RegReadConf(HKEY_LOCAL_MACHINE, VESA_conf_path, "MTRR",             &conf_mtrr);
	RegReadConf(HKEY_LOCAL_MACHINE, VESA_conf_path, "DosWindowSetMode", &conf_dos_window);
	RegReadConf(HKEY_LOCAL_MACHINE, VESA_conf_path, "HWDoubleBuffer",   &conf_hw_double_buf);

	if(wram_size < WRAM_MIN_MB)
	{
		wram_size = WRAM_MIN_MB;
	}

	flat = _PageAllocate(1, PG_SYS, 0, 0x0, PAGE_ALLOC_MIN, PAGE_ALLOC_MAX, &vesa_buf_phy, PAGEUSEALIGN | PAGECONTIG | PAGEFIXED);
	vesa_buf = (void*)flat;

	if(vesa_buf)
	{
		DWORD modes_count = 0;
		
		//vesa_buf_pm16 = map_pm16(ThisVM, flat, P_SIZE);

		if(_PhysIntoV86(vesa_buf_phy >> 12, ThisVM, V86_PAGE, 1, 0))
		{
			vesa_buf_v86 = V86_PAGE*4096;
		}
		dbg_printf("VESA V86 addr=0x%lX, phy=0x%lX\n", vesa_buf_v86, vesa_buf_phy);

		if(vesa_buf_v86)
		{
			DWORD i;
			DWORD fb_phy = 0xFFFFFFFFUL;
			DWORD max_mode_mem = 0;
			CRS_32 regs;
			vesa_info_block_t *info = vesa_buf;
			vesa_mode_info_t *modeinfo = (vesa_mode_info_t*)((char*)vesa_buf + MODE_OFFSET);

			memset(info,     0, sizeof(vesa_info_block_t));
			memset(modeinfo, 0, sizeof(vesa_mode_info_t));
			memcpy(&info->VESASignature[0], "VBE2", 4);

			load_client_state(&regs);
			regs.Client_EAX = VESA_CMD_ADAPTER_INFO;
			regs.Client_ES  = V86_SEG(vesa_buf_v86);
			regs.Client_EDI = V86_OFF(vesa_buf_v86);

			vesa_bios_V86(&regs);

			if((regs.Client_EAX & 0xFFFF) == 0x004F &&
				memcmp(info->VESASignature, "VESA", 4) == 0)
			{
				WORD *modes = NULL;
				DWORD vram_size = 0;
				DWORD vram_limit_bytes = conf_vram_limit * 1024UL * 1024UL;
				void  *vram_lin = NULL;
				BOOL   wram_ok = FALSE;

				dbg_printf("VESA bios result=%X, vesa_version=%X, modes_ptr=%lX vesa_caps=%lX\n",
					regs.Client_EAX & 0xFFFF, info->VESAVersion, info->VideoModePtr, info->Capabilities);

				if(info->VESAVersion < VESA_VBE_2_0)
				{
					dbg_printf("VBE 2.0 minimum required, found 0x%X\n", info->VESAVersion);
					goto fail;
				}

				rebios_detected = vesa_str_has_rebios(info->OEMStringPtr) ||
				                  vesa_str_has_rebios(info->OemVendorNamePtr);
				rebios_native_mode = -1;
				rebios_direct_active = FALSE;

				modes = (WORD*)LIN_FROM_V86(info->VideoModePtr);
				if(modes != NULL)
				{
					while(*modes != 0xFFFF && modes_count < 1024)
					{
						modes++;
						modes_count++;
					}
				}

				if(modes_count == 0)
				{
					dbg_printf("No VBE modes listed in VideoModePtr\n");
					goto fail;
				}

				alloc_modes_info(modes_count);
				if(vesa_modes == NULL)
				{
					dbg_printf("Failed to allocate vesa_modes table\n");
					goto fail;
				}

				modes = (WORD*)LIN_FROM_V86(info->VideoModePtr);

				for(i = 0; i < modes_count; i++)
				{
					memset(modeinfo, 0, sizeof(vesa_mode_info_t));
					load_client_state(&regs);
					regs.Client_EAX = VESA_CMD_MODE_INFO;
					regs.Client_ECX = modes[i];
					regs.Client_ES  = V86_SEG(vesa_buf_v86+MODE_OFFSET);
					regs.Client_EDI = V86_OFF(vesa_buf_v86+MODE_OFFSET);
					vesa_bios_V86(&regs);

					if(VESA_SUCC(regs))
					{
						if((modeinfo->ModeAttributes &
							(VESA_MODE_HW_SUPPORTED | VESA_MODE_COLOR | VESA_MODE_GRAPHICS | VESA_MODE_LFB)) ==
							(VESA_MODE_HW_SUPPORTED | VESA_MODE_COLOR | VESA_MODE_GRAPHICS | VESA_MODE_LFB))
						{
							DWORD bpp = modeinfo->BitsPerPixel;
							DWORD pitch;
							DWORD mode_mem;
							BYTE rsize, rpos, gsize, gpos, bsize, bpos;
							BYTE rgb_swap = 0;

							/* Accept packed-pixel (4) and direct-color (6) LFB modes with valid geometry & LFB */
							if(modeinfo->XResolution == 0 || modeinfo->YResolution == 0 || modeinfo->PhysBasePtr == 0)
							{
								continue;
							}
							if(modeinfo->MemoryModel != 4 && modeinfo->MemoryModel != 6)
							{
								continue;
							}
							if(bpp != 8 && bpp != 15 && bpp != 16 && bpp != 24 && bpp != 32)
							{
								continue;
							}

							/* Honor VBE 3.0 LinBytesPerScanLine when present, else BytesPerScanLine */
							if(info->VESAVersion >= VESA_VBE_3_0 && modeinfo->LinBytesPerScanLine != 0)
							{
								pitch = modeinfo->LinBytesPerScanLine;
							}
							else
							{
								pitch = modeinfo->BytesPerScanLine;
							}
							if(pitch == 0)
							{
								pitch = (DWORD)modeinfo->XResolution * ((bpp + 7) / 8);
							}

							if(bpp > 8)
							{
								if(info->VESAVersion >= VESA_VBE_3_0 &&
								   (modeinfo->LinRedMaskSize || modeinfo->LinGreenMaskSize || modeinfo->LinBlueMaskSize))
								{
									rsize = modeinfo->LinRedMaskSize;
									rpos  = modeinfo->LinRedFieldPosition;
									gsize = modeinfo->LinGreenMaskSize;
									gpos  = modeinfo->LinGreenFieldPosition;
									bsize = modeinfo->LinBlueMaskSize;
									bpos  = modeinfo->LinBlueFieldPosition;
								}
								else
								{
									rsize = modeinfo->RedMaskSize;
									rpos  = modeinfo->RedFieldPosition;
									gsize = modeinfo->GreenMaskSize;
									gpos  = modeinfo->GreenFieldPosition;
									bsize = modeinfo->BlueMaskSize;
									bpos  = modeinfo->BlueFieldPosition;
								}

								if(bpp == 16 && gsize == 5)
								{
									bpp = 15;
								}

								if(rsize == 0 && bsize == 0)
								{
									rgb_swap = 0;
								}
								else if(bpp == 24 || bpp == 32)
								{
									if(rpos == 16 && gpos == 8 && bpos == 0)
										rgb_swap = 0;
									else if(rpos == 0 && gpos == 8 && bpos == 16)
										rgb_swap = 1;
									else
										continue;
								}
								else if(bpp == 16)
								{
									if(rpos == 11 && gpos == 5 && bpos == 0)
										rgb_swap = 0;
									else if(rpos == 0 && gpos == 5 && bpos == 11)
										rgb_swap = 1;
									else
										continue;
								}
								else if(bpp == 15)
								{
									if(rpos == 10 && gpos == 5 && bpos == 0)
										rgb_swap = 0;
									else if(rpos == 0 && gpos == 5 && bpos == 10)
										rgb_swap = 1;
									else
										continue;
								}
							}

							{
								vesa_mode_t *m = &vesa_modes[vesa_modes_cnt];
								m->width    = modeinfo->XResolution;
								m->height   = modeinfo->YResolution;
								m->bpp      = bpp;
								m->pitch    = pitch;
								m->phy      = modeinfo->PhysBasePtr;
								m->mode_id  = modes[i];
								m->flags    = modeinfo->ModeAttributes;
								m->rgb_swap = rgb_swap;

								if(m->phy < fb_phy)
								{
									fb_phy = m->phy;
								}

								mode_mem = m->pitch * m->height;
								if(mode_mem > max_mode_mem)
								{
									max_mode_mem = mode_mem;
								}

								dbg_printf("Mode 0x%X = (%ld x %ld x %ld, pitch=%ld) = phy:%lX\n",
									m->mode_id, m->width, m->height, m->bpp, m->pitch, m->phy);

#ifdef CHOOSE_SCREEN_FREQ
								if(info->VESAVersion >= VESA_VBE_3_0 && modeinfo->MaxPixelClock > 0)
								{
									vesa_crtc_info_t crtc_test;
									int k = 0;
									DWORD *pfreq = clock_to_test;
									while(*pfreq != 0)
									{
										gtf_calc(m->width, m->height, *pfreq, &crtc_test);
										if(crtc_test.PixelClock <= modeinfo->MaxPixelClock)
										{
											m->freqs[k] = *pfreq;
											k++;
										}
										else
										{
											dbg_printf("\t@%ld = ", *pfreq);
											dbg_printf("above max clock %ld > %ld\n", crtc_test.PixelClock, modeinfo->MaxPixelClock);
										}
										
										pfreq++;
									}
									m->freqs[k] = 0;
									mode_sort_freqs(vesa_modes_cnt);
								}
								else
#endif
								{
									m->freqs[0] = 0;
								}
								
								vesa_modes_cnt++;
							}
						}	// mode OK
					} // VESA succ
				} // for

				if(vesa_modes_cnt == 0 || fb_phy == 0xFFFFFFFFUL)
				{
					dbg_printf("No usable LFB VESA modes found\n");
					goto fail;
				}

				vesa_version = info->VESAVersion;
				vesa_caps = info->Capabilities;
				vram_size = (DWORD)info->TotalMemory * 0x10000UL;

				/* Ensure mapped LFB covers at least the largest reported mode (incl. pitch padding) */
				if(vram_size < max_mode_mem)
				{
					vram_size = RoundTo64k(max_mode_mem);
				}

				if(vram_limit_bytes < max_mode_mem)
				{
					vram_limit_bytes = RoundTo64k(max_mode_mem);
				}

				if(vram_size > vram_limit_bytes)
				{
					vram_size = vram_limit_bytes;
				}

				if(rebios_detected)
				{
					DWORD best_area = 0;
					for(i = 0; i < vesa_modes_cnt; i++)
					{
						DWORD area;
						if(vesa_modes[i].bpp == 32 && vesa_modes[i].rgb_swap == 0 &&
						   (vesa_modes[i].pitch * vesa_modes[i].height) <= vram_size)
						{
							area = vesa_modes[i].width * vesa_modes[i].height;
							if(area > best_area)
							{
								best_area = area;
								rebios_native_mode = (int)i;
							}
						}
					}
					if(rebios_native_mode >= 0)
					{
						dbg_printf("ReBIOS native GOP mode: idx=%d id=0x%X (%ldx%ldx32)\n",
							rebios_native_mode,
							vesa_modes[rebios_native_mode].mode_id,
							vesa_modes[rebios_native_mode].width,
							vesa_modes[rebios_native_mode].height);
					}
				}

				vram_phy = fb_phy;
				
				/* Map physical LFB dynamically from VBE ModeInfoBlock PhysBasePtr */
				vram_lin = (void*)_MapPhysToLinear(vram_phy, vram_size, 0);
				if(vram_lin == NULL || vram_lin == INVALID_FLAT_ADDRESS)
				{
					dbg_printf("_MapPhysToLinear failed for phy=0x%lX size=0x%lX\n", vram_phy, vram_size);
					goto fail;
				}

				/* Allocate shadow WRAM; never shrink below active framebuffer size */
				{
					DWORD min_wram_mb = ((max_mode_mem + WRAM_FB_TOP + 0xFFFFFUL) >> 20);
					if(min_wram_mb < WRAM_MIN_MB)
					{
						min_wram_mb = WRAM_MIN_MB;
					}
					if(wram_size < min_wram_mb)
					{
						wram_size = min_wram_mb;
					}
					while(wram_size >= min_wram_mb)
					{
						if(wram_init(wram_size * 1024UL * 1024UL))
						{
							wram_ok = TRUE;
							break;
						}
						if(wram_size == min_wram_mb)
						{
							break;
						}
						wram_size /= 2;
						if(wram_size < min_wram_mb)
						{
							wram_size = min_wram_mb;
						}
					}
					if(!wram_ok)
					{
						dbg_printf("Cannot allocate WRAM (min %ld MB)\n", min_wram_mb);
						goto fail;
					}
				}

			 	if(!FBHDA_init_hw())
			 	{
			 		dbg_printf("cannot init FBHDA\n");
			 		goto fail;
			 	}

				memcpy(hda->vxdname, vesa_vxd_name, sizeof(vesa_vxd_name));

				hda->vram_size = vram_size;
				hda->vram_size_bar = vram_limit_bytes;

				hda->vram_phylin = vram_lin;
				hda->vram_pm32   = (BYTE*)wram + wram->regs.s.fbmin;
				hda->vram_size_virt = wram->regs.s.fbmax - wram->regs.s.fbmin;
				dbg_printf("vram_phy=%lX vram_phylin=%lX\n", vram_phy, hda->vram_phylin);

				hda->flags |= FB_SUPPORT_FLIPING | FB_VESA_MODES;
#ifdef CHOOSE_SCREEN_FREQ
				if(vesa_version >= VESA_VBE_3_0)
				{
					hda->flags |= FB_SUPPORT_CLOCK;
				}
#endif
				vesa_pal = (vesa_palette_entry_t*)(((BYTE*)vesa_buf)+PAL_OFFSET);

				vesa_valid  = TRUE;

				wblit.num_changes = 0;
				wblit.num_rects = 0;
				timer_set = async_blit_init(&wblit, VESA_draw);
				dbg_printf("timer = %d\n", timer_set);

				dbg_printf("VESA_init_hw(vram_size=%ld, wram_size=%ld, real_memory=%ld) = TRUE\n",
					hda->vram_size, hda->vram_size_virt, hda->vram_size_bar);

#ifdef DBGPRINT
				first_mb = (BYTE*)_MapPhysToLinear(0, 1048576, 0);
				if(first_mb)
				{
					DWORD j;
					for(j = 0; j < 1048576-3; j++)
					{
						if(first_mb[j] == 'P' &&
						 first_mb[j+1] == 'M' &&
						 first_mb[j+2] == 'I' &&
						 first_mb[j+3] == 'D')
						{
							dbg_printf("PMID @ %lu\n", j);
						}
					}
				}
#endif

				return TRUE;
			}
			else
			{
				dbg_printf("VBE 4F00h failed (EAX=0x%lX)\n", regs.Client_EAX);
			}
		}
	}
fail:
	wram_free();
	if(vesa_modes != NULL)
	{
		_PageFree(vesa_modes, 0);
		vesa_modes = NULL;
		vesa_modes_cnt = 0;
	}
	if(vesa_buf != NULL)
	{
		_PageFree(vesa_buf, 0);
		vesa_buf = NULL;
		vesa_buf_v86 = 0;
		vesa_buf_phy = 0;
	}
	return FALSE;
}

BOOL VESA_display_start_pm(BOOL vtrace, DWORD start_addr)
{
	(void)vtrace;
	(void)start_addr;
	return FALSE;
}

#if 0
static WORD *vbios32 = NULL;
static WORD vbios32_sel = 0;
static DWORD vbios32_mem = 0;

	load_client_state(&regs);
	regs.Client_EAX = VESA_CMD_PM_ENTRY;
	regs.Client_EBX = 0;

	vesa_bios_V86(&regs);

	if(VESA_SUCC(regs))
	{
		WORD *bios_pm;
		WORD *ports;
		DWORD bios_pm_flat = regs.Client_ES * 0x10 + (regs.Client_EDI & 0xFFFF);
		dbg_printf("table_flat es=%lX, edi=%lX, code_size=%ld\n",
			regs.Client_ES, regs.Client_EDI, regs.Client_ECX & 0xFFFF);

		if(bios_pm_flat != 0)
		{
			DWORD code_size = regs.Client_ECX & 0xFFFF;
			DWORD code_pages = RoundToPages(code_size);

			bios_pm = (WORD*)bios_pm_flat;
			
			dbg_printf("set display off func: %X\n", bios_pm[VESA_PMTABLE_OFF_DISPLAY_START]);

			vbios32 = (WORD*)_PageAllocate(code_pages, PG_SYS, 0, 0x0, PAGE_ALLOC_MIN, PAGE_ALLOC_MAX, NULL, PAGEZEROINIT);
			if(vbios32 != NULL)
			{
				memset(vbios32, 0xFF, code_pages*P_SIZE);
				memcpy(vbios32, bios_pm, code_size);
				_PageModifyPermissions(((DWORD)vbios32) / P_SIZE, code_pages, 0, PC_USER | PC_WRITEABLE);
				dbg_printf("copy to vbios32 success\n");

				if(code_size >= 8 && vbios32[VESA_PMTABLE_OFF_PORTS] != 0 &&
					vbios32[VESA_PMTABLE_OFF_PORTS] < code_size)
				{
					ports = (WORD*)(((BYTE*)vbios32) + vbios32[VESA_PMTABLE_OFF_PORTS]);

					while(*ports != 0xFFFF)
					{
						ports++;
					}
					ports++;
					if(*ports != 0xFFFF)
					{
						DWORD mem_adr = *((DWORD*)ports);
						DWORD mem_size = ports[2];

						if(mem_adr != 0 && mem_size != 0)
						{
							vbios32_mem = _MapPhysToLinear(mem_adr, mem_size, 0);
							if(vbios32_mem != 0xFFFFFFFF && vbios32_mem != 0)
							{
								DWORD hi  = 0;
								DWORD low = 0;
								DWORD selector;
								_BuildDescriptorDWORDs(vbios32_mem, RoundToPages(mem_size), 0x92, 0x80, 0, &hi, &low);

								_Allocate_GDT_Selector(hi, low, 0, &selector, NULL);
								vbios32_sel = selector & 0xFFFF;
							}
						}

						dbg_printf("VESA PM need memory addr=0x%8X (size=%d)\n", mem_adr, mem_size);
					}
				}
			}

#if 0
			/* print part of PM code (until first RET) */
			{
				BYTE *code = ((BYTE*)vbios32) + vbios32[VESA_PMTABLE_OFF_DISPLAY_START];
				dbg_printf("display start code: ");
				while(*code != 0xC3)
				{
					dbg_printf("0x%02X ", *code);
					code++;
				}
				dbg_printf("\n");
			}
#endif
		}
		else
		{
			dbg_printf("VESA_CMD_ADAPTER_INFO success but no table\n");
		}
	}
	else
	{
		dbg_printf("VESA_CMD_ADAPTER_INFO failed\n");
	}
}
#endif

BOOL VESA_valid()
{
	return vesa_valid;
}

void VESA_clear()
{
	memset((BYTE*)hda->vram_pm32+hda->system_surface, 0, hda->stride);
	dbg_printf("Clear success\n");
}

static int VESA_modechoice(DWORD w, DWORD h, DWORD bpp)
{
	DWORD i = 0;

	if(rebios_detected && rebios_native_mode >= 0 && (DWORD)rebios_native_mode < vesa_modes_cnt)
	{
		if(vesa_modes[rebios_native_mode].width >= w && vesa_modes[rebios_native_mode].height >= h)
		{
			return rebios_native_mode;
		}
	}

	// try #1: look for exact resolution and 32bpp
	for(i = 0; i < vesa_modes_cnt; i++)
	{
		if(vesa_modes[i].width == w && vesa_modes[i].height == h && vesa_modes[i].bpp == 32)
		{
			return i;
		}
	}
	
	// try #2: look for any larger resolution in 32 bpp
	for(i = 0; i < vesa_modes_cnt; i++)
	{
		if(vesa_modes[i].width >= w && vesa_modes[i].height >= h && vesa_modes[i].bpp == 32)
		{
			return i;
		}
	}
	
	// try #3: look for exact resolution in best bpp
	for(i = 0; i < vesa_modes_cnt; i++)
	{
		if(vesa_modes[i].width == w && vesa_modes[i].height == h && vesa_modes[i].bpp >= bpp)
		{
			return i;
		}
	}
	
	// try #4: lok for any larger resolution in best bpp
	for(i = 0; i < vesa_modes_cnt; i++)
	{
		if(vesa_modes[i].width >= w && vesa_modes[i].height >= h && vesa_modes[i].bpp >= bpp)
		{
			return i;
		}
	}
	
	return vesa_modes_cnt;
}

static BOOL VESA_freqchoice(int mode, DWORD rr_min, DWORD rr_max, DWORD *freq)
{
	int k;
	dbg_printf("want: rr_min=%d rr_max=%d\n", rr_min, rr_max);
	for(k = 0; k < VESA_MODE_MAX_FREQS; k++)
	{
		DWORD f = vesa_modes[mode].freqs[k];
		dbg_printf(" valid=%d\n", f);
		
		if(f == 0)
		{
			return FALSE; /* default */
		}
		
		if(f >= rr_min && f <= rr_max)
		{
			*freq = vesa_modes[mode].freqs[k];
			return TRUE;
		}
	}
	return FALSE;
}

static DWORD VESA_get_pixel_clock(CRS_32 *regs, DWORD mode_id, DWORD pixel_clock)
{
	DWORD rc = 0;
	
	regs->Client_EAX = VESA_CMD_PIXEL_CLOCK;
	regs->Client_EBX = 0;
	regs->Client_EDX = mode_id;
	regs->Client_ECX = pixel_clock;
	vesa_bios(regs);
	if(VESA_SUCC(*regs))
	{
		if(regs->Client_ECX >= 4000000) /* under 4 MHz is probably some junk  */
		{
			DWORD diff;
			rc = regs->Client_ECX;
			
			/* check if difference is less than 10%, if yes, there is something wrong and not use result */
			if(pixel_clock > rc)
				diff = pixel_clock - rc;
			else
				diff = rc - pixel_clock;
			
			if(diff > (pixel_clock/10)) 
			{
				rc = 0;
			}
		}
	}
	return rc;
}

BOOL VESA_validmode(DWORD w, DWORD h, DWORD bpp)
{
	DWORD mode = VESA_modechoice(w, h, bpp);

	if(mode < vesa_modes_cnt)
	{
		if(hda && hda->vram_size_virt > 0 && (h * VESA_pitch(w, bpp) > hda->vram_size_virt))
		{
			return FALSE;
		}
		return TRUE;
	}

	return FALSE;
}

static BOOL VESA_setmode_phy(DWORD w, DWORD h, DWORD bpp, DWORD rr_min, DWORD rr_max)
{
	DWORD mode = 0;
	DWORD num_buffers = 0;
	DWORD video_stride;
	DWORD rr = 0;
	DWORD pclk = 0;
	CRS_32 regs;
	vesa_crtc_info_t *crtc_info = NULL;
	DWORD refresh = ASYNC_DEFAULT;
	BOOL skip_vbe_set = FALSE;

	if(hda && hda->vram_size_virt > 0 && (h * VESA_pitch(w, bpp) > hda->vram_size_virt))
	{
		return FALSE;
	}

	VESA_HIRES_enable();	

	load_client_state(&regs);
	mode = VESA_modechoice(w, h, bpp);
	if(mode >= vesa_modes_cnt) return FALSE;
	skip_vbe_set = (rebios_detected && rebios_direct_active &&
	                act_mode == (int)mode && (int)mode == rebios_native_mode) ? TRUE : FALSE;
	if(skip_vbe_set)
	{
		regs.Client_EAX = 0x004F;
	}
	else
	{
	if(VESA_freqchoice(mode, rr_min, rr_max, &rr))
	{
		dbg_printf("Get pixel clock for r=%d\n", rr);
		crtc_info = (vesa_crtc_info_t*)(((BYTE*)vesa_buf) + CRTC_OFFSET);
		memset(crtc_info, 0, sizeof(vesa_crtc_info_t));
		gtf_calc(vesa_modes[mode].width, vesa_modes[mode].height, rr, crtc_info);
		pclk = VESA_get_pixel_clock(&regs, vesa_modes[mode].mode_id, crtc_info->PixelClock);
		if(pclk)
		{
			dbg_printf("New pclk=%ld\n", pclk);
			gtf_update_pclk(crtc_info, pclk);
			dbg_printf("CRTC: htotal=%d hss=%d hse=%d\n", crtc_info->HorizontalTotal, crtc_info->HorizontalSyncStart, crtc_info->HorizontalSyncEnd);
			dbg_printf("      vtotal=%d vss=%d vse=%d\n", crtc_info->VerticalTotal,   crtc_info->VerticalSyncStart,   crtc_info->VerticalSyncEnd);
			dbg_printf("      flags=0x%X, pclk=%ld, refresh=%d\n", crtc_info->Flags, crtc_info->PixelClock, crtc_info->RefreshRate);
		}
		else
		{
			crtc_info = NULL;
			dbg_printf("VESA_CMD_PIXEL_CLOCK failed for r=%d\n", rr);
		}
	}

	// set mode
	regs.Client_EAX = VESA_CMD_MODE_SET;
	regs.Client_EBX = vesa_modes[mode].mode_id | VESA_SETMODE_LFB | VESA_SETMODE_NOCLEAR;
#if 0 /* not now yet */
	if(crtc_info)
	{
		//memset(crtc_info, 0, sizeof(vesa_crtc_info_t));
		if(_PhysIntoV86(vesa_buf_phy >> 12, (DWORD)Get_Cur_VM_Handle(), V86_PAGE, 1, 0))
		{
			regs.Client_ES   = V86_PAGE;
			regs.Client_EDI  = CRTC_OFFSET;
			regs.Client_EBX |= VESA_SETMODE_CRTC;
			
			dbg_printf("VBIOS for VM=%lX, ThisVM=%lX\n", Get_Cur_VM_Handle(), ThisVM);
			vesa_bios_V86(&regs);
			if(!VESA_SUCC(regs))
			{
				/* fail to set mode, try with default frequency */
				regs.Client_ES   = 0;
				regs.Client_EDI  = 0;
				regs.Client_EBX ^= VESA_SETMODE_CRTC;
				dbg_printf("freq=%ld failed, try default\n", rr);
				vesa_bios(&regs);
			}
			else
			{
				refresh = 1000 / rr;
			}
		}
		else
		{
			dbg_printf("_PhysIntoV86 failed\n", rr);
			regs.Client_ES = 0;
			regs.Client_EDI = 0;
			vesa_bios(&regs);
		}
	}
	else
#endif
	{
		dbg_printf("CRTC not present (r=%d)\n", rr);
		regs.Client_ES = 0;
		regs.Client_EDI = 0;
		vesa_bios(&regs);
		if(!VESA_SUCC(regs))
		{
			/* Retry without NOCLEAR in case VBE shim rejects bit 15 */
			load_client_state(&regs);
			regs.Client_EAX = VESA_CMD_MODE_SET;
			regs.Client_EBX = vesa_modes[mode].mode_id | VESA_SETMODE_LFB;
			regs.Client_ES  = 0;
			regs.Client_EDI = 0;
			vesa_bios(&regs);
		}
		if(!VESA_SUCC(regs) && vesa_modes_cnt == 1)
		{
			/* Single-mode GOP shim fallback: accept if already in that mode */
			CRS_32 qregs;
			load_client_state(&qregs);
			qregs.Client_EAX = VESA_CMD_MODE_GET;
			vesa_bios(&qregs);
			if(VESA_SUCC(qregs) &&
				((qregs.Client_EBX & VESA_SETMODE_MODE_MASK) == (vesa_modes[mode].mode_id & VESA_SETMODE_MODE_MASK)))
			{
				regs.Client_EAX = 0x004F;
			}
		}
	}
	}
	
	if(VESA_SUCC(regs))
	{
		DWORD mode_lfb_off = 0;

		if(rebios_detected && !skip_vbe_set && (int)mode == rebios_native_mode)
		{
			volatile DWORD *sys_time = (volatile DWORD *)Get_System_Time_Address();
			DWORD t0 = (sys_time != NULL) ? *sys_time : 0UL;
			DWORD guard;
			for(guard = 0; guard < 100000UL; guard++)
			{
				if(sys_time != NULL && (*sys_time - t0) >= 60UL)
				{
					break;
				}
				(void)inp(0x80);
			}
			rebios_direct_active = TRUE;
			rebios_set_ica_marker(TRUE, vesa_modes[mode].width, vesa_modes[mode].height);
		}

		dbg_printf("SET success: %d %d %d\n", w, h, bpp);
		hda->width  = w;
		hda->height = h;
		hda->bpp    = bpp;
		hda->pitch  = VESA_pitch(w, bpp); //vesa_modes[mode].pitch;
		hda->stride = h * hda->pitch;
		hda->surface = 0;
		
		video_bpp    = vesa_modes[mode].bpp;
		video_pitch  = vesa_modes[mode].pitch;
		video_stride = vesa_modes[mode].height * video_pitch;

		/* set DAC to 8BIT if supported */
		if(bpp <= 8)
		{
			if((vesa_caps & VESA_CAP_DAC8BIT) != 0)
			{
				/* set DAC to 8 bpp */
				regs.Client_EAX = VESA_CMD_PALETTE_FORMAT;
				regs.Client_EBX = VESA_DAC_SETFORMAT | VESA_DAC_SET_8BIT;
				vesa_bios(&regs);
				if(VESA_SUCC(regs))
				{
					vesa_pal_bits = (regs.Client_EBX >> 8) & 0xFF;
				}
				else
				{
					vesa_pal_bits = 6;
				}
			}
			else
			{
				vesa_pal_bits = 6;
			}
		}
		num_buffers = 1;

		/* HW double/triple buffering via VBIOS PM32 table is disabled (see VESA_display_start_pm). */
#if 0
		if(conf_hw_double_buf > 0)
		{
			{
				DWORD test_x;
				DWORD test_y;
				if(conf_hw_double_buf >= 2)
				{
					/* test if HW flip and vtrace supported */
					offset_calc(video_stride, &test_x, &test_y);
					regs.Client_EAX = VESA_CMD_DISPLAY_START;
					regs.Client_EBX = VESA_DISPLAYSTART_VTRACE;
					regs.Client_ECX = test_x;
					regs.Client_EDX = test_y;
					vesa_bios(&regs);
					if(VESA_SUCC(regs))
					{
						num_buffers = 3;
	
						regs.Client_EAX = VESA_CMD_DISPLAY_START;
						regs.Client_EBX = VESA_DISPLAYSTART_SET;
						regs.Client_ECX = 0;
						regs.Client_EDX = 0;
						vesa_bios(&regs);
					}
				}
	
				if(num_buffers <= 1)
				{
					/* test if HW flip supported */
					offset_calc(video_stride, &test_x, &test_y);
					regs.Client_EAX = VESA_CMD_DISPLAY_START;
					regs.Client_EBX = VESA_DISPLAYSTART_SET;
					regs.Client_ECX = test_x;
					regs.Client_EDX = test_y;
					vesa_bios(&regs);
	
					if(VESA_SUCC(regs))
					{
						num_buffers = 2;
	
						regs.Client_EAX = VESA_CMD_DISPLAY_START;
						regs.Client_EBX = VESA_DISPLAYSTART_SET;
						regs.Client_ECX = 0;
						regs.Client_EDX = 0;
						vesa_bios(&regs);
					}
				}
			}
		}
#endif

		hda->system_surface = 0;
		hda->surface        = 0;
		if(num_buffers >= 3)
		{
			hda->flags |= FB_SUPPORT_VSYNC;
		}
		else
		{
			hda->flags &= ~FB_SUPPORT_VSYNC;
		}
		
		/* set VRAM destination (honoring dynamic per-mode PhysBasePtr offset if any) */
		if(vesa_modes[mode].phy >= vram_phy && (vesa_modes[mode].phy - vram_phy) < hda->vram_size)
		{
			mode_lfb_off = vesa_modes[mode].phy - vram_phy;
		}
		wblit.base.ptr = ((BYTE*)hda->vram_phylin) + mode_lfb_off;
		wblit.dst[0].flat.ptr = wblit.base.ptr;
		wblit.dst[1].flat.ptr = NULL;
		wblit.dst[2].flat.ptr = NULL;
		wblit.dst_w        = vesa_modes[mode].width;
		wblit.dst_h        = vesa_modes[mode].height;
		wblit.dst_pitch    = vesa_modes[mode].pitch;
		wblit.dst_rgb_swap = vesa_modes[mode].rgb_swap;

		switch(vesa_modes[mode].bpp)
		{
			case 8:  wblit.dst_mode = MODE_8;  break;
			case 15: wblit.dst_mode = MODE_15; break;
			case 16: wblit.dst_mode = MODE_16; break;
			case 24: wblit.dst_mode = MODE_24; break;
			case 32: wblit.dst_mode = MODE_32; break;
		}
	
		if(wblit.dst_w > w || wblit.dst_h > h)
		{
			DWORD scans = wblit.dst_w / w;
			if((scans * h) > wblit.dst_h)
			{
				scans = wblit.dst_h / h;
			}
			if(scans < 1)
			{
				scans = 1;
			}
			
			wblit.dst_scans = scans;
			wblit.dst_padx  = (wblit.dst_w - scans * w) / 2;
			wblit.dst_pady  = (wblit.dst_h - scans * h) / 2;

			/* Clear letterbox/pillarbox margins on physical LFB */
			wram_clear_target(&wblit);
		}
		else
		{
			wblit.dst_scans = 1;
			wblit.dst_padx  = 0;
			wblit.dst_pady  = 0;
		}
		
		/* set WRAM source */
		wram->regs.s.width  = w;
		wram->regs.s.height = h;
		switch(bpp)
		{
			case 8:  wram->regs.s.mode = MODE_8;  break;
			case 15: wram->regs.s.mode = MODE_15; break;
			case 16: wram->regs.s.mode = MODE_16; break;
			case 24: wram->regs.s.mode = MODE_24; break;
			case 32: wram->regs.s.mode = MODE_32; break;
		}
		wram->regs.s.pitch = hda->pitch;

		act_mode = mode;

		/* check if we have enought memory for all buffers */
		if(num_buffers >= 2)
		{
			DWORD pages = (video_stride + P_SIZE - 1) / P_SIZE;
			DWORD lines = ((pages * P_SIZE) + video_pitch - 1) / video_pitch;
			DWORD page_stride = lines * video_pitch;

			if(hda->vram_size >= (page_stride + video_stride))
			{
				wblit.dst[1].flat.dw = wblit.dst[0].flat.dw + page_stride;
			}
			else
			{
				num_buffers = 1;
			}
			
			if(num_buffers >= 3)
			{
				if(hda->vram_size >= ((page_stride*2) + video_stride))
				{
					wblit.dst[2].flat.dw = wblit.dst[1].flat.dw + page_stride;
				}
				else
				{
					num_buffers = 2;
				}
			}
		}

		async_blit_settime(refresh);

		dbg_printf("mode set, mode_id=%d, i=%d, pitch=%d, buffers=%d\n", vesa_modes[mode].mode_id, mode, wram->regs.s.pitch, num_buffers);
		return TRUE;
	}
	else
	{
		dbg_printf("vbios fail: eax=0x%lX\n", regs.Client_EAX);
	}

	dbg_printf("fail to set %ld %ld %ld\n", w, h, bpp);
	return FALSE;
}

static void cpu_cpuid(DWORD leaf, DWORD *out_eax, DWORD *out_ebx, DWORD *out_ecx, DWORD *out_edx)
{
	DWORD r_eax = 0, r_ebx = 0, r_ecx = 0, r_edx = 0;
	_asm
	{
		push eax
		push ebx
		push ecx
		push edx
		mov eax, [leaf]
		xor ecx, ecx
		cpuid
		mov [r_eax], eax
		mov [r_ebx], ebx
		mov [r_ecx], ecx
		mov [r_edx], edx
		pop edx
		pop ecx
		pop ebx
		pop eax
	}
	if(out_eax != NULL) *out_eax = r_eax;
	if(out_ebx != NULL) *out_ebx = r_ebx;
	if(out_ecx != NULL) *out_ecx = r_ecx;
	if(out_edx != NULL) *out_edx = r_edx;
}

static void cpu_rdmsr(DWORD msr, DWORD *out_lo, DWORD *out_hi)
{
	DWORD lo = 0, hi = 0;
	_asm
	{
		push eax
		push ecx
		push edx
		mov ecx, [msr]
		rdmsr
		mov [lo], eax
		mov [hi], edx
		pop edx
		pop ecx
		pop eax
	}
	if(out_lo != NULL) *out_lo = lo;
	if(out_hi != NULL) *out_hi = hi;
}

static void cpu_wrmsr(DWORD msr, DWORD lo, DWORD hi)
{
	_asm
	{
		push eax
		push ecx
		push edx
		mov ecx, [msr]
		mov eax, [lo]
		mov edx, [hi]
		wrmsr
		pop edx
		pop ecx
		pop eax
	}
}

#define MSR_IA32_MTRRCAP     0x000000FEUL
#define MSR_IA32_MTRR_DEF    0x000002FFUL
#define MSR_IA32_MTRR_BASE0  0x00000200UL
#define MTRR_TYPE_UC         0UL
#define MTRR_TYPE_WC         1UL
#define MTRR_TYPE_WB         6UL
#define MTRR_DEF_FE          (1UL << 10)
#define MTRR_DEF_E           (1UL << 11)
#define MTRR_MASK_VALID      (1UL << 11)

typedef struct _mtrr_plan_t
{
	DWORD base[16];
	DWORD size[16];
	DWORD type[16];
	DWORD count;
	DWORD def_type;
} mtrr_plan_t;

static BOOL mtrr_append_range(DWORD start, DWORD end, DWORD type, mtrr_plan_t *p, DWORD max_cnt)
{
	DWORD cur = start;

	if(start == end)
	{
		return TRUE;
	}
	if(end != 0UL && end < start)
	{
		return FALSE;
	}
	for(;;)
	{
		DWORD rem = (end == 0UL) ? (0UL - cur) : (end - cur);
		DWORD blk = 0x80000000UL;
		while(blk > rem || (cur & (blk - 1UL)) != 0UL)
		{
			blk >>= 1;
		}
		if(blk < 0x1000UL || p->count >= max_cnt)
		{
			return FALSE;
		}
		p->base[p->count] = cur;
		p->size[p->count] = blk;
		p->type[p->count] = type;
		p->count++;
		cur += blk;
		if(end == 0UL)
		{
			if(cur == 0UL) break;
		}
		else if(cur >= end)
		{
			break;
		}
	}
	return TRUE;
}

static BOOL rebios_mtrr_solve(DWORD tolud, DWORD fb_base, DWORD cov, DWORD var_cnt, mtrr_plan_t *best)
{
	DWORD fb_end;
	DWORD align;
	BOOL have_best = FALSE;
	mtrr_plan_t cand;

	if(cov < 0x1000UL || fb_base < tolud)
	{
		return FALSE;
	}
	if(fb_base > (0xFFFFFFFFUL - cov) && (fb_base + cov) != 0UL)
	{
		return FALSE;
	}
	fb_end = fb_base + cov;

	/* Plan 1: Additive WB [0, tolud) + WC [fb_base, fb_end), DEF_TYPE = UC */
	cand.count = 0;
	cand.def_type = MTRR_TYPE_UC;
	if(mtrr_append_range(0UL, tolud, MTRR_TYPE_WB, &cand, var_cnt) &&
	   mtrr_append_range(fb_base, fb_end, MTRR_TYPE_WC, &cand, var_cnt))
	{
		*best = cand;
		have_best = TRUE;
	}

	/* Plan 2: Additive WB [0, wb_top) + subtractive UC [tolud, wb_top) + WC [fb_base, fb_end), DEF_TYPE = UC */
	for(align = 0x01000000UL; align <= 0x40000000UL; align <<= 1)
	{
		DWORD wb_top = (tolud + (align - 1UL)) & ~(align - 1UL);
		if(wb_top > tolud && wb_top <= fb_base)
		{
			cand.count = 0;
			cand.def_type = MTRR_TYPE_UC;
			if(mtrr_append_range(0UL, wb_top, MTRR_TYPE_WB, &cand, var_cnt) &&
			   mtrr_append_range(tolud, wb_top, MTRR_TYPE_UC, &cand, var_cnt) &&
			   mtrr_append_range(fb_base, fb_end, MTRR_TYPE_WC, &cand, var_cnt))
			{
				if(!have_best || cand.count < best->count)
				{
					*best = cand;
					have_best = TRUE;
				}
			}
		}
	}

	/* Plan 3: Subtractive hole-splitting UC [tolud, fb_base) + WC [fb_base, fb_end) + UC [fb_end, 4 GiB), DEF_TYPE = WB */
	cand.count = 0;
	cand.def_type = MTRR_TYPE_WB;
	if(mtrr_append_range(tolud, fb_base, MTRR_TYPE_UC, &cand, var_cnt) &&
	   mtrr_append_range(fb_base, fb_end, MTRR_TYPE_WC, &cand, var_cnt) &&
	   (fb_end == 0UL || mtrr_append_range(fb_end, 0UL, MTRR_TYPE_UC, &cand, var_cnt)))
	{
		if(!have_best || cand.count < best->count)
		{
			*best = cand;
			have_best = TRUE;
		}
	}

	return have_best;
}

static BOOL rebios_mtrr_set_wc(DWORD fb_base, DWORD fb_size, DWORD fb_min_size)
{
	DWORD eax = 0, ebx = 0, ecx = 0, edx = 0;
	DWORD cap_lo = 0, cap_hi = 0;
	DWORD def_lo = 0, def_hi = 0;
	DWORD phys_bits = 36UL;
	DWORD mask_hi;
	DWORD found_mask_hi = 0UL;
	BOOL have_mask_hi = FALSE;
	DWORD var_cnt;
	DWORD tolud = 0xFFFFFFFFUL;
	BOOL fb_in_uc = FALSE;
	DWORD full_cov;
	DWORD chosen_cov = 0UL;
	BOOL solved = FALSE;
	mtrr_plan_t best;
	DWORD irq_flags;
	DWORD i;

	if(fb_base <= 0x100000UL || (fb_base & 0xFFFUL) != 0UL || fb_size < 0x100000UL)
	{
		return FALSE;
	}

	cpu_cpuid(1UL, &eax, &ebx, &ecx, &edx);
	if((edx & (1UL << 12)) == 0UL)
	{
		return FALSE;
	}

	cpu_cpuid(0x80000000UL, &eax, &ebx, &ecx, &edx);
	if(eax >= 0x80000008UL)
	{
		cpu_cpuid(0x80000008UL, &eax, &ebx, &ecx, &edx);
		if((eax & 0xFFUL) >= 32UL && (eax & 0xFFUL) <= 52UL)
		{
			phys_bits = eax & 0xFFUL;
		}
	}
	mask_hi = (phys_bits > 32UL) ? ((1UL << (phys_bits - 32UL)) - 1UL) : 0UL;

	cpu_rdmsr(MSR_IA32_MTRRCAP, &cap_lo, &cap_hi);
	var_cnt = cap_lo & 0xFFUL;
	if(var_cnt < 2UL || var_cnt > 16UL || (cap_lo & (1UL << 10)) == 0UL)
	{
		return FALSE;
	}

	cpu_rdmsr(MSR_IA32_MTRR_DEF, &def_lo, &def_hi);
	if((def_lo & MTRR_DEF_E) == 0UL || (def_lo & 0xFFUL) != MTRR_TYPE_WB)
	{
		return FALSE;
	}

	for(i = 0; i < var_cnt; i++)
	{
		DWORD b_lo = 0, b_hi = 0, m_lo = 0, m_hi = 0;
		DWORD r_base, r_size;

		cpu_rdmsr(MSR_IA32_MTRR_BASE0 + i * 2UL, &b_lo, &b_hi);
		cpu_rdmsr(MSR_IA32_MTRR_BASE0 + i * 2UL + 1UL, &m_lo, &m_hi);
		if((m_lo & MTRR_MASK_VALID) == 0UL)
		{
			continue;
		}
		if(!have_mask_hi)
		{
			found_mask_hi = m_hi;
			have_mask_hi = TRUE;
		}
		if(b_hi != 0UL || (b_lo & 0xFFUL) != MTRR_TYPE_UC)
		{
			return FALSE;
		}
		r_base = b_lo & 0xFFFFF000UL;
		r_size = 0UL - (m_lo & 0xFFFFF000UL);
		if(r_size == 0UL || (r_size & (r_size - 1UL)) != 0UL)
		{
			return FALSE;
		}
		if(r_base >= 0x10000000UL && r_base < tolud)
		{
			tolud = r_base;
		}
		if(fb_base >= r_base && (fb_base - r_base) < r_size)
		{
			fb_in_uc = TRUE;
		}
	}

	if(have_mask_hi)
	{
		mask_hi = found_mask_hi;
	}

	if(!fb_in_uc || tolud == 0UL || tolud == 0xFFFFFFFFUL || fb_base < tolud)
	{
		return FALSE;
	}

	full_cov = fb_size & ~0xFFFUL;
	if(rebios_mtrr_solve(tolud, fb_base, full_cov, var_cnt, &best))
	{
		chosen_cov = full_cov;
		solved = TRUE;
	}
	if(!solved && fb_min_size > 0UL && fb_min_size <= 0xFFE00000UL)
	{
		DWORD cov2 = (fb_min_size + 0x1FFFFFUL) & ~0x1FFFFFUL;
		if(cov2 > full_cov) cov2 = full_cov;
		if(rebios_mtrr_solve(tolud, fb_base, cov2, var_cnt, &best))
		{
			chosen_cov = cov2;
			solved = TRUE;
		}
	}
	if(!solved && fb_min_size > 0UL && fb_min_size <= 0xFFF00000UL)
	{
		DWORD cov3 = (fb_min_size + 0xFFFFFUL) & ~0xFFFFFUL;
		if(cov3 > full_cov) cov3 = full_cov;
		if(rebios_mtrr_solve(tolud, fb_base, cov3, var_cnt, &best))
		{
			chosen_cov = cov3;
			solved = TRUE;
		}
	}

	if(!solved)
	{
		dbg_printf("ReBIOS MTRR WC solve failed: tolud=0x%lX fb=0x%lX size=0x%lX min=0x%lX\n",
			tolud, fb_base, fb_size, fb_min_size);
		return FALSE;
	}

	/* Apply atomically (fixed MTRRs preserved) */
	irq_flags = vesa_irq_save();
	cpu_wrmsr(MSR_IA32_MTRR_DEF, def_lo & ~MTRR_DEF_E, 0UL);
	for(i = 0; i < var_cnt; i++)
	{
		if(i < best.count)
		{
			DWORD mask_lo = ((~(best.size[i] - 1UL)) & 0xFFFFF000UL) | MTRR_MASK_VALID;
			cpu_wrmsr(MSR_IA32_MTRR_BASE0 + i * 2UL, best.base[i] | best.type[i], 0UL);
			cpu_wrmsr(MSR_IA32_MTRR_BASE0 + i * 2UL + 1UL, mask_lo, mask_hi);
		}
		else
		{
			cpu_wrmsr(MSR_IA32_MTRR_BASE0 + i * 2UL + 1UL, 0UL, 0UL);
			cpu_wrmsr(MSR_IA32_MTRR_BASE0 + i * 2UL, 0UL, 0UL);
		}
	}
	cpu_wrmsr(MSR_IA32_MTRR_DEF, (def_lo & MTRR_DEF_FE) | MTRR_DEF_E | best.def_type, 0UL);
	vesa_irq_restore(irq_flags);

	dbg_printf("ReBIOS MTRR WC applied: tolud=0x%lX fb=0x%lX cov=0x%lX def=%lu entries=%lu\n",
		tolud, fb_base, chosen_cov, best.def_type, best.count);
	return TRUE;
}

static void mtrr_setup()
{
	if(conf_mtrr && !mttr_was_set)
	{
		if(vram_phy > 1*1024*1024 && (vram_phy & 0xFFFUL) == 0 && hda != NULL && hda->vram_size >= 0x1000UL)
		{
			if(rebios_detected && rebios_mtrr_set_wc(vram_phy, hda->vram_size, wblit.dst_pitch * wblit.dst_h))
			{
				mttr_was_set = TRUE;
				return;
			}
			if(MTRR_GetVersion())
			{
				DWORD addr = vram_phy;
				DWORD rem = hda->vram_size & ~0xFFFUL;
				DWORD min_chunk = (rem >= 0x100000UL) ? 0x100000UL : 0x1000UL;
				DWORD ranges = 0;

				dbg_printf("MTRR supported\n");
				while(rem >= min_chunk && ranges < 3)
				{
					DWORD chunk = 0x80000000UL;
					DWORD rc;
					while(chunk > rem || (addr & (chunk - 1)) != 0)
					{
						chunk >>= 1;
					}
					if(chunk < min_chunk) break;
					dbg_printf("MTRR_SetPhysicalCacheTypeRange(%lX, 0, %lX, %ld)\n", addr, chunk, MTRR_FRAMEBUFFERCACHED);
					rc = MTRR_SetPhysicalCacheTypeRange(addr, 0, chunk, MTRR_FRAMEBUFFERCACHED);
					if(rc != MTRR_STATUS_SUCCESS)
					{
						dbg_printf("MTRR_SetPhysicalCacheTypeRange failed: 0x%lX\n", rc);
						break;
					}
					addr += chunk;
					rem -= chunk;
					ranges++;
				}
				mttr_was_set = TRUE;
			}
			else
			{
				dbg_printf("MTRR unsupported\n");
				mttr_was_set = TRUE;
			}
		}
	}
}

static void VESA_setptr(DWORD offset, BOOL triplebuf)
{
	if(!VESA_display_start_pm(triplebuf, offset))
	{
		CRS_32 regs;
		DWORD off_x, off_y;
	
		offset_calc(offset, &off_x, &off_y);
	
		load_client_state(&regs);
	
		regs.Client_EAX = VESA_CMD_DISPLAY_START;
		regs.Client_EBX = triplebuf ? VESA_DISPLAYSTART_VTRACE : VESA_DISPLAYSTART_SET;
		regs.Client_ECX = off_x;
		regs.Client_EDX = off_y;
	
		vesa_bios(&regs);
	}
}

BOOL VESA_setmode(DWORD w, DWORD h, DWORD bpp, DWORD rr_min, DWORD rr_max)
{
	BOOL valid;
	DWORD irq_flags;

	irq_flags = vesa_irq_save();
	vesa_mode_busy++;
	vesa_irq_restore(irq_flags);

	valid = VESA_setmode_phy(w, h, bpp, rr_min, rr_max);

	irq_flags = vesa_irq_save();
	if(vesa_mode_busy > 0) vesa_mode_busy--;
	vesa_irq_restore(irq_flags);

	if(valid)
	{
		mtrr_setup();
		VESA_clear();
		mouse_invalidate();
		return TRUE;
	}
	return FALSE;
}

void FBHDA_palette_set(unsigned char index, DWORD rgb)
{
	if(wblit.dst_mode != MODE_8)
	{
		wram->palette[index].dw = rgb;
		return;
	}
	
	if((vesa_caps & VESA_CAP_NONVGA) == 0)
	{
		/* if mode is VGA compatible, we can use VGA regitry */
		outp(VGA_DAC_W_INDEX, index);    /* Set starting index. */
		if(vesa_pal_bits == 8)
		{
			outp(VGA_DAC_DATA,   (rgb >> 16) & 0xFF);
			outp(VGA_DAC_DATA,   (rgb >>  8) & 0xFF);
			outp(VGA_DAC_DATA,    rgb        & 0xFF);
		}
		else
		{
			outp(VGA_DAC_DATA,   (rgb >> 18) & 0x3F);
			outp(VGA_DAC_DATA,   (rgb >> 10) & 0x3F);
			outp(VGA_DAC_DATA,   (rgb >>  2) & 0x3F);
		}
	}
	else
	{
		CRS_32 regs;
		DWORD v86_ptr = vesa_buf_v86+PAL_OFFSET+4*index;

		if(vesa_pal_bits == 8)
		{
			vesa_pal[index].Red     = (rgb >> 16) & 0xFF;
			vesa_pal[index].Green   = (rgb >>  8) & 0xFF;
			vesa_pal[index].Blue    =  rgb        & 0xFF;
		}
		else
		{
			vesa_pal[index].Red     = (rgb >> 18) & 0x3F;
			vesa_pal[index].Green   = (rgb >> 10) & 0x3F;
			vesa_pal[index].Blue    = (rgb >>  2) & 0x3F;
		}

		load_client_state(&regs);
		regs.Client_EAX = VESA_CMD_PALETTE_DATA;
		regs.Client_EBX = VESA_RAMDAC_DATA_SET;
		regs.Client_ECX = 1;
		regs.Client_EDX = index;
		regs.Client_ES  = V86_SEG(v86_ptr);
		regs.Client_EDI = V86_OFF(v86_ptr);
		//regs.Client_EDI = ((DWORD)vesa_buf)+PAL_OFFSET+4*index;
		
		vesa_bios_V86(&regs);
	}
}

DWORD FBHDA_palette_get(unsigned char index)
{
	if(wblit.dst_mode != MODE_8)
	{
		return wram->palette[index].dw;
	}

	if((vesa_caps & VESA_CAP_NONVGA) == 0)
	{
		DWORD r, g, b;
		outp(VGA_DAC_R_INDEX, index);
		r = inp(VGA_DAC_DATA);
		g = inp(VGA_DAC_DATA);
		b = inp(VGA_DAC_DATA);

		if(vesa_pal_bits == 8)
		{
			return (r << 16) | (g << 8) | b;
		}
		else
		{
			return (r << 18) | (g << 10) | (b << 2);
		}
	}
	else
	{
		if(vesa_pal_bits == 8)
		{
			return
				((DWORD)(vesa_pal[index].Red)   << 16) |
				((DWORD)(vesa_pal[index].Green) <<  8) |
				 (DWORD)(vesa_pal[index].Blue);
		}
		else
		{
			return
				((DWORD)(vesa_pal[index].Red)   << 18) |
				((DWORD)(vesa_pal[index].Green) << 10) |
				((DWORD)(vesa_pal[index].Blue)  << 2);
		}
	}

	return 0;
}

static void VESA_draw(blit_t *blit)
{
	DWORD irq_flags;
	blit_t local_blit;
	DWORD seq;

	irq_flags = vesa_irq_save();
	if(vga_mode || act_mode < 0 || vesa_mode_busy != 0 || fb_lock_cnt != 0 ||
		vesa_draw_busy != 0 || blit == NULL || blit->num_changes == 0)
	{
		vesa_irq_restore(irq_flags);
		return;
	}

	local_blit = *blit;
	blit->num_changes = 0;
	blit->num_rects = 0;
	vesa_draw_busy = 1;
	seq = swap_seq;
	vesa_irq_restore(irq_flags);

	if(local_blit.dst[1].flat.ptr == NULL && local_blit.dst[2].flat.ptr == NULL)
	{
		/* single buffer, write only dirty rects */
		if(local_blit.num_rects > 0)
		{
			DWORD r;
			for(r = 0; r < local_blit.num_rects; r++)
			{
				local_blit.src_sx = local_blit.rects[r].sx;
				local_blit.src_sy = local_blit.rects[r].sy;
				local_blit.src_ex = local_blit.rects[r].ex;
				local_blit.src_ey = local_blit.rects[r].ey;
				wram_blit(&local_blit);
			}
		}
		else
		{
			wram_blit(&local_blit);
		}
	}
	else if(local_blit.dst[2].flat.ptr == NULL)
	{
		/* double buffer = write full frame
		
			dst[0] <- visible
			dst[1] <- CPU write
		*/
		DWORD offset;
		{
			void *new_ptr = local_blit.dst[1].flat.ptr;
			local_blit.dst[1].flat.ptr = local_blit.dst[0].flat.ptr;
			local_blit.dst[0].flat.ptr = new_ptr;
		}
		offset = local_blit.dst[0].flat.dw - local_blit.base.dw;
		local_blit.src_sx = 0;
		local_blit.src_sy = 0;
		local_blit.src_ex = hda->width;
		local_blit.src_ey = hda->height;
		wram_blit(&local_blit);
		
		VESA_setptr(offset, FALSE);

		irq_flags = vesa_irq_save();
		blit->dst[0].flat.ptr = local_blit.dst[0].flat.ptr;
		blit->dst[1].flat.ptr = local_blit.dst[1].flat.ptr;
		vesa_irq_restore(irq_flags);
	}
	else
	{
		/* triple buffer, write full frame
			dst[0] <- unvisible -> visible (swap on VSYNC)
			dst[1] <- CPU write
			dst[2] <- visible -> unvisible ( will be on next VSYNC)
		*/
		DWORD offset;
		{
			void *old_ptr = local_blit.dst[0].flat.ptr;
			local_blit.dst[0].flat.ptr = local_blit.dst[1].flat.ptr;
			local_blit.dst[1].flat.ptr = local_blit.dst[2].flat.ptr;
			local_blit.dst[2].flat.ptr = old_ptr;
		}
		offset = local_blit.dst[0].flat.dw - local_blit.base.dw;
		local_blit.src_sx = 0;
		local_blit.src_sy = 0;
		local_blit.src_ex = hda->width;
		local_blit.src_ey = hda->height;
		wram_blit(&local_blit);
		
		VESA_setptr(offset, TRUE);

		irq_flags = vesa_irq_save();
		blit->dst[0].flat.ptr = local_blit.dst[0].flat.ptr;
		blit->dst[1].flat.ptr = local_blit.dst[1].flat.ptr;
		blit->dst[2].flat.ptr = local_blit.dst[2].flat.ptr;
		vesa_irq_restore(irq_flags);
	}

	irq_flags = vesa_irq_save();
	vesa_draw_busy = 0;
	if(hda != NULL && swap_seq == seq)
	{
		hda->onflip = 0;
	}
	vesa_irq_restore(irq_flags);
}

BOOL FBHDA_swap(DWORD offset, DWORD flags)
{
	void *new_fb;
	DWORD irq_flags;
	BOOL swapped;
	BOOL need_draw = FALSE;

	if((flags & FBHDA_SWAP_QUERY) != 0)
	{
		return TRUE;
	}

	new_fb = ((BYTE*)hda->vram_pm32) + offset;
	irq_flags = vesa_irq_save();
	swapped = wram_swap(new_fb, &wblit);
	if(swapped)
	{
		swap_seq++;
		if(!timer_set || !async_is_active())
		{
			need_draw = TRUE;
		}
		else
		{
			hda->onflip = 1;
		}
		hda->surface = offset;
	}
	vesa_irq_restore(irq_flags);

	if(need_draw)
	{
		VESA_draw(&wblit);
	}
	return swapped;
}

void FBHDA_access_begin(DWORD flags)
{
	DWORD irq_flags = vesa_irq_save();
	fb_lock_cnt++;
	
	if(flags & FBHDA_ACCESS_MOUSE_MOVE)
	{
		DWORD left, top, right, bottom;
		if(mouse_get_rect(&left, &top, &right, &bottom))
		{
			wram_changes(&wblit, left, top, right, bottom);
		}
	}
	else
	{
		wram_changes(&wblit, 0, 0, hda->width, hda->height);
	}
	
	vesa_irq_restore(irq_flags);
}

void FBHDA_access_rect(DWORD left, DWORD top, DWORD right, DWORD bottom)
{
	DWORD irq_flags = vesa_irq_save();
	wram_changes(&wblit, left, top, right, bottom);
	vesa_irq_restore(irq_flags);
}

void FBHDA_access_end(DWORD flags)
{
	DWORD irq_flags = vesa_irq_save();
	BOOL need_draw = FALSE;

	if(flags & FBHDA_ACCESS_MOUSE_MOVE)
	{
		DWORD left, top, right, bottom;
		if(mouse_get_rect(&left, &top, &right, &bottom))
		{
			wram_changes(&wblit, left, top, right, bottom);
		}
	}

	fb_lock_cnt--;
	if(fb_lock_cnt < 0) fb_lock_cnt = 0;

	if(!timer_set || !async_is_active())
	{
		if(fb_lock_cnt == 0)
		{
			need_draw = TRUE;
		}
	}

	vesa_irq_restore(irq_flags);

	if(need_draw)
	{
		VESA_draw(&wblit);
	}
}

DWORD FBHDA_overlay_setup(DWORD overlay, DWORD width, DWORD height, DWORD bpp)
{
	return 0;
}

void FBHDA_overlay_lock(DWORD left, DWORD top, DWORD right, DWORD bottom)
{

}

void  FBHDA_overlay_unlock(DWORD flags)
{

}

void VESA_HIRES_enable()
{
	dbg_printf("VESA_HIRES_enable\n");
	vga_mode = FALSE;
}

void VESA_HIRES_disable()
{
	dbg_printf("VESA_HIRES_disable\n");
	vga_mode = TRUE;
	if(rebios_detected)
	{
		rebios_direct_active = FALSE;
		rebios_set_ica_marker(FALSE, 0, 0);
	}
}

extern BOOL mode_changing;

BOOL FBHDA_mode_query(DWORD index, FBHDA_mode_t *mode)
{
	if(index >= vesa_modes_cnt)
	{
		return FALSE;
	}

	if(mode)
	{
		int i;
		
		mode->cb = sizeof(FBHDA_mode_t);
		mode->width = vesa_modes[index].width;
		mode->height = vesa_modes[index].height;
		mode->bpp = vesa_modes[index].bpp;
		for(i = 0; i < FBHDA_MODE_MAX_REFRESH; i++)
		{
			mode->refresh[i] = vesa_modes[index].freqs[i];
			if(mode->refresh[i] == 0)
			{
				break;
			}
		}
		for(; i < FBHDA_MODE_MAX_REFRESH; i++)
		{
			mode->refresh[i] = 0;
		}
	}

	return TRUE;
}

static BYTE saved_vga_mode = 0xFF;

BOOL VESA_check_int10h(DWORD vm, PCRS_32 regs)
{
	if(vm != ThisVM)
	{
		BYTE ah = (regs->Client_EAX >> 8) & 0xFF;
		BYTE al =  regs->Client_EAX & 0xFF;
		if(ah == 0)
		{
			if(!vga_mode && conf_dos_window == 0)
			{
				saved_vga_mode = al & 0x7F;
				return FALSE;
			}
		}

		if(ah == 0x4F)
		{
			if(al == 0x02) /* mode set */
			{
				if(!vga_mode && conf_dos_window == 0)
				{
					regs->Client_EAX &= 0xFFFF0000UL;
					regs->Client_EAX |= 0x034FUL; /* Function call invalid in current video mode */
					return FALSE;
				}
			}
		}
	}
	return TRUE;
}

#if 0
/* NOTE: idea was forbind switch between window and full screen DOS mode,
         but this currently useless because windows only checking if can out
         but not if can in 
 */
static BOOL is_text_mode(DWORD mode)
{
	switch(mode)
	{
		case 00:
		case 01:
		case 03:
		case 07:
			return TRUE;
	}
	return FALSE;
}

BOOL VESA_check_switch(DWORD mode)
{
	if(vga_mode)
	{
		if(!is_text_mode(mode))
		{
			return FALSE;
		}
	}
	else
	{
		if(is_text_mode(mode))
		{
			return FALSE;
		}
	}
	return TRUE;
}

#else

BOOL VESA_check_switch(DWORD mode)
{
	return TRUE;
}

#endif
