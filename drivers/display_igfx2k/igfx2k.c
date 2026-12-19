/*
 * igfx2k.c - Windows 2000 SP4 Video Miniport Driver for LattePanda Iota
 *            (Intel Alder Lake-N, PCI\VEN_8086&DEV_46D4) under Stock ReBIOS
 *
 * Paired with Windows 2000's in-box framebuf.dll display driver.
 *
 * Key design points:
 *   - Uses Windows 2000-native VideoPortInt10 + VDM low-memory buffers
 *     (never touches 00:02.0 BAR0, so ReBIOS never trips
 *     pci_virt_watch -> gpu_taken = true).
 *   - Under ReBIOS, locks to the native GOP mode (e.g. 1920x1080x32), waits
 *     60 ms for ReBIOS direct_update(), writes the "IGFXRDIR" ICA marker at
 *     physical 0000:04F0 for hda2k.sys (via on-demand MmCached mapping), and
 *     programs the shared 3-strategy 8-slot MT_WC MTRR solver across ALL
 *     active CPUs via a synchronized DPC MP rendezvous ending on CPU 0 (BSP)
 *     LAST (ON by default under ReBIOS; set DisableMtrrWc=1 or EnableMtrrWc=0
 *     in the service key to opt out).
 *   - Outside ReBIOS (QEMU/standard VBE BIOS), enumerates all valid LFB modes.
 */

#include <ntddk.h>
typedef PVOID PEMULATOR_ACCESS_ENTRY;
typedef PVOID PBANKED_SECTION_ROUTINE;
#include <ddk/video.h>
#include <stddef.h>
#include "rebios_mtrr.h"

/* Win32 error codes returned by VideoPort miniport VP_STATUS */
#ifndef NO_ERROR
#define NO_ERROR                  0L
#endif
#ifndef ERROR_INVALID_FUNCTION
#define ERROR_INVALID_FUNCTION    1L
#endif
#ifndef ERROR_NOT_ENOUGH_MEMORY
#define ERROR_NOT_ENOUGH_MEMORY   8L
#endif
#ifndef ERROR_DEV_NOT_EXIST
#define ERROR_DEV_NOT_EXIST       55L
#endif
#ifndef ERROR_INVALID_PARAMETER
#define ERROR_INVALID_PARAMETER   87L
#endif
#ifndef ERROR_INSUFFICIENT_BUFFER
#define ERROR_INSUFFICIENT_BUFFER 122L
#endif
#ifndef ERROR_NO_MORE_DEVICES
#define ERROR_NO_MORE_DEVICES     1248L
#endif

#ifndef _KAFFINITY_DEFINED
typedef ULONG_PTR KAFFINITY;
#endif

/* Exported by Windows 2000 ntoskrnl.exe (NT 5.0+) */
__declspec(dllimport) KAFFINITY NTAPI KeQueryActiveProcessors(VOID);
__declspec(dllimport) VOID NTAPI KeSetSystemAffinityThread(KAFFINITY Affinity);
__declspec(dllimport) VOID NTAPI KeRevertToUserAffinityThread(VOID);

#ifndef VIDEO_MEMORY_SPACE_P6CACHE
#define VIDEO_MEMORY_SPACE_P6CACHE 0x08
#endif
#ifndef VIDEO_MODE_NO_ZERO_MEMORY
#define VIDEO_MODE_NO_ZERO_MEMORY  0x80000000UL
#endif
#ifndef VIDEO_MODE_MAP_MEM_LINEAR
#define VIDEO_MODE_MAP_MEM_LINEAR  0x40000000UL
#endif

#define IGFX2K_MAX_MODES         64u
#define IGFX2K_VDM_VBE_INFO_LIN  0x00004000UL
#define IGFX2K_VDM_VBE_MODE_LIN  0x00004200UL
#define IGFX2K_ICA_OFFSET        0x000004F0UL

#pragma pack(push, 1)
typedef struct _VBE_INFO_BLOCK {
    UCHAR  Signature[4];
    USHORT Version;
    ULONG  OemStringPtr;
    ULONG  Capabilities;
    ULONG  VideoModePtr;
    USHORT TotalMemory;
    USHORT OemSoftwareRev;
    ULONG  OemVendorNamePtr;
    ULONG  OemProductNamePtr;
    ULONG  OemProductRevPtr;
    UCHAR  Reserved[222];
    UCHAR  OemData[256];
} VBE_INFO_BLOCK;

typedef struct _VBE_MODE_INFO {
    USHORT ModeAttributes;
    UCHAR  WinAAttributes;
    UCHAR  WinBAttributes;
    USHORT WinGranularity;
    USHORT WinSize;
    USHORT WinASegment;
    USHORT WinBSegment;
    ULONG  WinFuncPtr;
    USHORT BytesPerScanLine;
    USHORT XResolution;
    USHORT YResolution;
    UCHAR  XCharSize;
    UCHAR  YCharSize;
    UCHAR  NumberOfPlanes;
    UCHAR  BitsPerPixel;
    UCHAR  NumberOfBanks;
    UCHAR  MemoryModel;
    UCHAR  BankSize;
    UCHAR  NumberOfImagePages;
    UCHAR  Reserved1;
    UCHAR  RedMaskSize;
    UCHAR  RedFieldPosition;
    UCHAR  GreenMaskSize;
    UCHAR  GreenFieldPosition;
    UCHAR  BlueMaskSize;
    UCHAR  BlueFieldPosition;
    UCHAR  RsvdMaskSize;
    UCHAR  RsvdFieldPosition;
    UCHAR  DirectColorModeInfo;
    ULONG  PhysBasePtr;
    ULONG  OffScreenMemOffset;
    USHORT OffScreenMemSize;
    USHORT LinBytesPerScanLine;
    UCHAR  BnkNumberOfImagePages;
    UCHAR  LinNumberOfImagePages;
    UCHAR  LinRedMaskSize;
    UCHAR  LinRedFieldPosition;
    UCHAR  LinGreenMaskSize;
    UCHAR  LinGreenFieldPosition;
    UCHAR  LinBlueMaskSize;
    UCHAR  LinBlueFieldPosition;
    UCHAR  LinRsvdMaskSize;
    UCHAR  LinRsvdFieldPosition;
    ULONG  MaxPixelClock;
    UCHAR  Reserved2[189];
} VBE_MODE_INFO;

typedef struct _REBIOS_ICA_MARKER {
    UCHAR  Magic[4];   /* "IGFX" */
    UCHAR  State[4];   /* "RDIR" when direct GOP active */
    USHORT Width;
    USHORT Height;
} REBIOS_ICA_MARKER;
#pragma pack(pop)

typedef struct _IGFX2K_MODE {
    USHORT ModeId;
    USHORT Width;
    USHORT Height;
    USHORT Bpp;
    USHORT Pitch;
    ULONG  PhysBase;
    ULONG  FrameBytes;
    UCHAR  RedSize, RedPos;
    UCHAR  GreenSize, GreenPos;
    UCHAR  BlueSize, BluePos;
} IGFX2K_MODE;

typedef struct _IGFX_MTRR_SYNC {
    rebios_mtrr_plan_t Plan;
    ULONG              MaskHi;
    ULONG              DefLo;
    volatile LONG      Phase;         /* 0=wait, 1=program APs, 2=release */
    volatile LONG      Abort;         /* 1=abort safely */
    volatile LONG      Arrived;
    volatile LONG      ApsProgrammed;
    volatile LONG      Done;
} IGFX_MTRR_SYNC;

typedef struct _IGFX2K_EXT {
    BOOLEAN        Probed;
    BOOLEAN        RebiosDetected;
    BOOLEAN        RebiosDirectActive;
    BOOLEAN        MtrrApplied;
    BOOLEAN        EnableMtrrWc;
    ULONG          VramBase;
    ULONG          VramSize;
    ULONG          MapVramSize;
    ULONG          ModeCount;
    ULONG          CurrentMode;
    IGFX2K_MODE    Modes[IGFX2K_MAX_MODES];
    KDPC           MtrrDpcs[32];
    IGFX_MTRR_SYNC MtrrSync;
} IGFX2K_EXT;

/* ---- Inline CPU helpers (Ring-0 MTRR & IRQ save/restore) ---------------- */

static __inline ULONG igfx_irq_save(VOID) {
    ULONG flags;
    __asm__ __volatile__("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static __inline VOID igfx_irq_restore(ULONG flags) {
    __asm__ __volatile__("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}

static __inline VOID igfx_cpuid(ULONG leaf, ULONG *eax, ULONG *ebx, ULONG *ecx, ULONG *edx) {
    ULONG a, b, c, d;
    __asm__ __volatile__("cpuid"
        : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
        : "a"(leaf), "c"(0));
    if (eax) *eax = a;
    if (ebx) *ebx = b;
    if (ecx) *ecx = c;
    if (edx) *edx = d;
}

static __inline VOID igfx_rdmsr(ULONG msr, ULONG *lo, ULONG *hi) {
    ULONG l, h;
    __asm__ __volatile__("rdmsr" : "=a"(l), "=d"(h) : "c"(msr));
    if (lo) *lo = l;
    if (hi) *hi = h;
}

static __inline VOID igfx_wrmsr(ULONG msr, ULONG lo, ULONG hi) {
    __asm__ __volatile__("wrmsr" : : "c"(msr), "a"(lo), "d"(hi) : "memory");
}

static __inline VOID igfx_out8(USHORT port, UCHAR val) {
    __asm__ __volatile__("outb %0, %1" : : "a"(val), "Nd"(port));
}

static __inline VOID igfx_cpu_pause(VOID) {
    __asm__ __volatile__("pause" ::: "memory");
}

static __inline VOID igfx_mb(VOID) {
    __asm__ __volatile__("lock; addl $0, 0(%%esp)" ::: "memory", "cc");
}

static __inline VOID igfx_atomic_inc(volatile LONG *p) {
    __asm__ __volatile__("lock; incl (%0)" : : "r"(p) : "memory", "cc");
}

static BOOLEAN igfx_vdm_read(ULONG lin, PVOID dst, ULONG len) {
    if (len == 0UL || lin >= 0x100000UL || len > 0x100000UL - lin) {
        return FALSE;
    }
    VideoPortReadRegisterBufferUchar((PUCHAR)(ULONG_PTR)lin, (PUCHAR)dst, len);
    return TRUE;
}

static BOOLEAN igfx_vdm_write(ULONG lin, const VOID *src, ULONG len) {
    if (len == 0UL || lin >= 0x100000UL || len > 0x100000UL - lin) {
        return FALSE;
    }
    VideoPortWriteRegisterBufferUchar((PUCHAR)(ULONG_PTR)lin, (PUCHAR)src, len);
    return TRUE;
}

static VOID igfx_write_ica_marker(BOOLEAN active, USHORT w, USHORT h) {
    PHYSICAL_ADDRESS pa;
    volatile UCHAR *p0;
    const UCHAR *src;
    REBIOS_ICA_MARKER m;
    ULONG i;

    pa.QuadPart = 0LL;
    p0 = (volatile UCHAR *)MmMapIoSpace(pa, 0x1000u, MmCached);
    if (!p0) {
        return;
    }
    VideoPortZeroMemory(&m, sizeof(m));
    if (active) {
        m.Magic[0] = 'I'; m.Magic[1] = 'G'; m.Magic[2] = 'F'; m.Magic[3] = 'X';
        m.State[0] = 'R'; m.State[1] = 'D'; m.State[2] = 'I'; m.State[3] = 'R';
        m.Width = w;
        m.Height = h;
    }
    src = (const UCHAR *)&m;
    for (i = 0; i < sizeof(m); i++) {
        p0[IGFX2K_ICA_OFFSET + i] = src[i];
    }
    MmUnmapIoSpace((PVOID)p0, 0x1000u);
}

static VOID igfx_record_diag(PVOID HwDeviceExtension, ULONG stage, ULONG status) {
    VideoPortSetRegistryParameters(HwDeviceExtension, L"DiagStage", &stage, sizeof(stage));
    VideoPortSetRegistryParameters(HwDeviceExtension, L"DiagStatus", &status, sizeof(status));
}

static VP_STATUS NTAPI igfx_reg_dword_cb(
    PVOID HwDeviceExtension,
    PVOID Context,
    PWSTR ValueName,
    PVOID ValueData,
    ULONG ValueLength)
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    UNREFERENCED_PARAMETER(ValueName);
    if (Context && ValueData && ValueLength >= sizeof(ULONG)) {
        *(ULONG *)Context = *(const ULONG *)ValueData;
    }
    return NO_ERROR;
}

static VOID igfx_record_mtrr_diag(PVOID HwDeviceExtension, ULONG val) {
    VideoPortSetRegistryParameters(HwDeviceExtension, L"DiagMtrr", &val, sizeof(val));
}

/* ---- ReBIOS SMP-safe Write-Combining MTRR setup (DPC MP rendezvous) ----- */

/* Caller MUST already hold IF=0. ReBIOS emulates MTRRs purely in EPT and
 * gpt_flush() wakes APs via host IPI even with guest IF=0, so no CR0.CD or
 * WBINVD is needed. */
static VOID igfx_apply_mtrr_plan_raw(const rebios_mtrr_plan_t *plan, ULONG mask_hi, ULONG def_lo) {
    ULONG cap_lo = 0, cap_hi = 0;
    ULONG var_cnt;
    ULONG i;

    igfx_rdmsr(REBIOS_MSR_MTRRCAP, &cap_lo, &cap_hi);
    var_cnt = cap_lo & 0xFFUL;
    if (var_cnt > 16UL) var_cnt = 16UL;

    igfx_wrmsr(REBIOS_MSR_MTRR_DEF, def_lo & ~REBIOS_MTRR_DEF_E, 0UL);
    for (i = 0; i < var_cnt; i++) {
        if (i < plan->count) {
            ULONG mask_lo = rebios_mtrr_size_to_mask_lo(plan->size[i]);
            igfx_wrmsr(REBIOS_MSR_MTRR_BASE0 + i * 2UL, plan->base[i] | plan->type[i], 0UL);
            igfx_wrmsr(REBIOS_MSR_MTRR_BASE0 + i * 2UL + 1UL, mask_lo, mask_hi);
        } else {
            igfx_wrmsr(REBIOS_MSR_MTRR_BASE0 + i * 2UL + 1UL, 0UL, 0UL);
            igfx_wrmsr(REBIOS_MSR_MTRR_BASE0 + i * 2UL, 0UL, 0UL);
        }
    }
    igfx_wrmsr(REBIOS_MSR_MTRR_DEF,
               (def_lo & REBIOS_MTRR_DEF_FE) | REBIOS_MTRR_DEF_E | plan->def_type,
               0UL);
}

static VOID NTAPI igfx_mtrr_ap_dpc(
    PKDPC Dpc,
    PVOID DeferredContext,
    PVOID SystemArgument1,
    PVOID SystemArgument2)
{
    IGFX_MTRR_SYNC *sync = (IGFX_MTRR_SYNC *)DeferredContext;
    ULONG flags;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    flags = igfx_irq_save();
    igfx_atomic_inc(&sync->Arrived);

    while (sync->Phase == 0 && sync->Abort == 0) {
        igfx_cpu_pause();
    }
    if (sync->Abort != 0) {
        igfx_irq_restore(flags);
        igfx_atomic_inc(&sync->Done);
        return;
    }

    igfx_apply_mtrr_plan_raw(&sync->Plan, sync->MaskHi, sync->DefLo);
    igfx_atomic_inc(&sync->ApsProgrammed);

    while (sync->Phase < 2) {
        igfx_cpu_pause();
    }
    igfx_irq_restore(flags);
    igfx_atomic_inc(&sync->Done);
}

static BOOLEAN igfx_rebios_mtrr_set_wc(
    PVOID HwDeviceExtension,
    IGFX2K_EXT *ext,
    ULONG fb_base,
    ULONG fb_size,
    ULONG fb_min_size)
{
    ULONG eax = 0, ebx = 0, ecx = 0, edx = 0;
    ULONG cap_lo = 0, cap_hi = 0;
    ULONG def_lo = 0, def_hi = 0;
    ULONG phys_bits = 36UL;
    ULONG mask_hi;
    ULONG found_mask_hi = 0UL;
    BOOLEAN have_mask_hi = FALSE;
    ULONG var_cnt;
    ULONG tolud = 0xFFFFFFFFUL;
    BOOLEAN fb_in_uc = FALSE;
    ULONG chosen_cov = 0UL;
    rebios_mtrr_plan_t best;
    IGFX_MTRR_SYNC *sync = &ext->MtrrSync;
    KAFFINITY active;
    LONG ap_count = 0;
    LONG queued_count = 0;
    UCHAR queued[32];
    ULONG cpu;
    ULONG i;

    if (fb_base <= 0x100000UL || (fb_base & 0xFFFUL) != 0UL || fb_size < 0x100000UL) {
        igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000001UL);
        return FALSE;
    }

    igfx_cpuid(1UL, &eax, &ebx, &ecx, &edx);
    if ((edx & (1UL << 12)) == 0UL) {
        igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000002UL);
        return FALSE;
    }

    /* Inspect MTRRs on CPU 0 (BSP) */
    KeSetSystemAffinityThread((KAFFINITY)1u);

    igfx_cpuid(0x80000000UL, &eax, &ebx, &ecx, &edx);
    if (eax >= 0x80000008UL) {
        igfx_cpuid(0x80000008UL, &eax, &ebx, &ecx, &edx);
        if ((eax & 0xFFUL) >= 32UL && (eax & 0xFFUL) <= 52UL) {
            phys_bits = eax & 0xFFUL;
        }
    }
    mask_hi = (phys_bits > 32UL) ? ((1UL << (phys_bits - 32UL)) - 1UL) : 0UL;

    igfx_rdmsr(REBIOS_MSR_MTRRCAP, &cap_lo, &cap_hi);
    var_cnt = cap_lo & 0xFFUL;
    if (var_cnt < 2UL || var_cnt > 16UL || (cap_lo & (1UL << 10)) == 0UL) {
        igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000003UL);
        KeRevertToUserAffinityThread();
        return FALSE;
    }

    igfx_rdmsr(REBIOS_MSR_MTRR_DEF, &def_lo, &def_hi);
    if ((def_lo & REBIOS_MTRR_DEF_E) == 0UL || (def_lo & 0xFFUL) != REBIOS_MTRR_TYPE_WB) {
        igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000004UL);
        KeRevertToUserAffinityThread();
        return FALSE;
    }

    for (i = 0; i < var_cnt; i++) {
        ULONG b_lo = 0, b_hi = 0, m_lo = 0, m_hi = 0;
        ULONG r_base, r_size;

        igfx_rdmsr(REBIOS_MSR_MTRR_BASE0 + i * 2UL, &b_lo, &b_hi);
        igfx_rdmsr(REBIOS_MSR_MTRR_BASE0 + i * 2UL + 1UL, &m_lo, &m_hi);
        if ((m_lo & REBIOS_MTRR_MASK_VALID) == 0UL) {
            continue;
        }
        if (!have_mask_hi) {
            found_mask_hi = m_hi;
            have_mask_hi = TRUE;
        }
        if (b_hi != 0UL || (b_lo & 0xFFUL) != REBIOS_MTRR_TYPE_UC) {
            igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000005UL);
            KeRevertToUserAffinityThread();
            return FALSE;
        }
        r_base = b_lo & 0xFFFFF000UL;
        r_size = rebios_mtrr_mask_to_size(m_lo);
        if (r_size == 0UL || (r_size & (r_size - 1UL)) != 0UL) {
            igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000006UL);
            KeRevertToUserAffinityThread();
            return FALSE;
        }
        if (r_base >= 0x10000000UL && r_base < tolud) {
            tolud = r_base;
        }
        if (fb_base >= r_base && (fb_base - r_base) < r_size) {
            fb_in_uc = TRUE;
        }
    }

    if (have_mask_hi) {
        mask_hi = found_mask_hi;
    }

    if (!fb_in_uc || tolud == 0UL || tolud == 0xFFFFFFFFUL || fb_base < tolud) {
        igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000007UL);
        KeRevertToUserAffinityThread();
        return FALSE;
    }

    if (!rebios_mtrr_solve_with_fallback(tolud, fb_base, fb_size, fb_min_size,
                                         var_cnt, &best, &chosen_cov)) {
        igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000008UL);
        KeRevertToUserAffinityThread();
        return FALSE;
    }

    active = KeQueryActiveProcessors();
    for (cpu = 1; cpu < 32; cpu++) {
        if (active & ((KAFFINITY)1u << cpu)) {
            ap_count++;
        }
    }

    if (ap_count == 0) {
        ULONG flags = igfx_irq_save();
        igfx_apply_mtrr_plan_raw(&best, mask_hi, def_lo);
        igfx_irq_restore(flags);
        igfx_record_mtrr_diag(HwDeviceExtension, chosen_cov);
        KeRevertToUserAffinityThread();
        return TRUE;
    }

    /* Multi-processor (4-core halmacpi.dll): synchronized DPC rendezvous so
     * all APs pause with IF=0, program identical MTRRs, and wait while CPU 0
     * (BSP) writes MTRRs LAST and triggers ReBIOS gpt_guest_types()/gpt_flush(). */
    VideoPortZeroMemory(sync, sizeof(*sync));
    VideoPortZeroMemory(queued, sizeof(queued));
    sync->Plan = best;
    sync->MaskHi = mask_hi;
    sync->DefLo = def_lo;
    igfx_mb();

    for (cpu = 1; cpu < 32; cpu++) {
        if (active & ((KAFFINITY)1u << cpu)) {
            KeInitializeDpc(&ext->MtrrDpcs[cpu], igfx_mtrr_ap_dpc, sync);
            KeSetTargetProcessorDpc(&ext->MtrrDpcs[cpu], (CCHAR)cpu);
            KeSetImportanceDpc(&ext->MtrrDpcs[cpu], HighImportance);
            if (KeInsertQueueDpc(&ext->MtrrDpcs[cpu], NULL, NULL)) {
                queued[cpu] = 1u;
                queued_count++;
            }
        }
    }

    if (queued_count != ap_count) {
        LONG expected_done = queued_count;
        sync->Abort = 1;
        igfx_mb();
        for (cpu = 1; cpu < 32; cpu++) {
            if (queued[cpu] && KeRemoveQueueDpc(&ext->MtrrDpcs[cpu])) {
                expected_done--;
            }
        }
        while (sync->Done < expected_done) {
            igfx_cpu_pause();
        }
        igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000098UL);
        KeRevertToUserAffinityThread();
        return FALSE;
    }

    {
        KIRQL oldIrql = KfRaiseIrql(DISPATCH_LEVEL);
        ULONG spins;
        ULONG flags;

        for (spins = 0; spins < 200000000UL && sync->Arrived < queued_count; spins++) {
            igfx_cpu_pause();
        }
        if (sync->Arrived < queued_count) {
            LONG expected_done = queued_count;
            sync->Abort = 1;
            igfx_mb();
            for (cpu = 1; cpu < 32; cpu++) {
                if (queued[cpu] && KeRemoveQueueDpc(&ext->MtrrDpcs[cpu])) {
                    expected_done--;
                }
            }
            KfLowerIrql(oldIrql);
            while (sync->Done < expected_done) {
                igfx_cpu_pause();
            }
            igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000099UL);
            KeRevertToUserAffinityThread();
            return FALSE;
        }

        flags = igfx_irq_save();
        sync->Phase = 1;
        igfx_mb();
        while (sync->ApsProgrammed < queued_count) {
            igfx_cpu_pause();
        }

        /* CPU 0 (BSP) writes LAST so ReBIOS updates EPT while all APs wait. */
        igfx_apply_mtrr_plan_raw(&sync->Plan, sync->MaskHi, sync->DefLo);

        sync->Phase = 2;
        igfx_mb();
        igfx_irq_restore(flags);
        KfLowerIrql(oldIrql);

        while (sync->Done < queued_count) {
            igfx_cpu_pause();
        }
    }

    igfx_record_mtrr_diag(HwDeviceExtension, chosen_cov);
    KeRevertToUserAffinityThread();
    return TRUE;
}

/* ---- VBE helpers -------------------------------------------------------- */

static BOOLEAN igfx_mem_contains_rebios(const UCHAR *buf, ULONG len) {
    ULONG i;
    for (i = 0; i + 6u <= len; i++) {
        if (buf[i] == 'R' && buf[i + 1] == 'e' && buf[i + 2] == 'B' &&
            buf[i + 3] == 'I' && buf[i + 4] == 'O' && buf[i + 5] == 'S') {
            return TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN igfx_ptr_contains_rebios(ULONG far_ptr) {
    UCHAR buf[64];
    ULONG lin, read_len;

    if (far_ptr == 0UL) {
        return FALSE;
    }
    lin = (((far_ptr >> 16) & 0xFFFFUL) << 4) + (far_ptr & 0xFFFFUL);
    if (lin >= 0x100000UL) {
        return FALSE;
    }
    read_len = sizeof(buf);
    if (read_len > 0x100000UL - lin) {
        read_len = 0x100000UL - lin;
    }
    if (!igfx_vdm_read(lin, buf, read_len)) {
        return FALSE;
    }
    return igfx_mem_contains_rebios(buf, read_len);
}

static BOOLEAN igfx_detect_rebios(const VBE_INFO_BLOCK *info) {
    UCHAR buf[512];
    ULONG addr;

    if (igfx_ptr_contains_rebios(info->OemStringPtr) ||
        igfx_ptr_contains_rebios(info->OemVendorNamePtr)) {
        return TRUE;
    }

    for (addr = 0xC0000UL; addr < 0xC8000UL; addr += sizeof(buf)) {
        if (!igfx_vdm_read(addr, buf, sizeof(buf))) {
            continue;
        }
        if (igfx_mem_contains_rebios(buf, sizeof(buf))) {
            return TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN igfx_probe_vbe_modes(PVOID HwDeviceExtension, IGFX2K_EXT *ext) {
    VBE_INFO_BLOCK info;
    VBE_MODE_INFO mi;
    VIDEO_X86_BIOS_ARGUMENTS regs;
    USHORT modes_seg, modes_off;
    ULONG modes_lin, mode_read_len, mode_list_max;
    USHORT mode_list[256];
    ULONG mode_list_cnt = 0;
    ULONG fb_phy = 0xFFFFFFFFUL;
    ULONG max_mem = 0UL;
    ULONG need;
    ULONG i;

    ext->ModeCount = 0u;
    ext->CurrentMode = 0u;

    /* Probe VideoPortInt10 without touching VDM low memory first so we bail
     * out cleanly if CSRSS VDM failed to initialize. */
    VideoPortZeroMemory(&regs, sizeof(regs));
    regs.Eax = 0x0F00UL;
    {
        VP_STATUS st = VideoPortInt10(HwDeviceExtension, &regs);
        if (st != NO_ERROR) {
            igfx_record_diag(HwDeviceExtension, 1UL, (ULONG)st);
            return FALSE;
        }
    }

    VideoPortZeroMemory(&info, sizeof(info));
    info.Signature[0] = 'V';
    info.Signature[1] = 'B';
    info.Signature[2] = 'E';
    info.Signature[3] = '2';

    if (!igfx_vdm_write(IGFX2K_VDM_VBE_INFO_LIN, &info, sizeof(info))) {
        igfx_record_diag(HwDeviceExtension, 2UL, 0xFFFFFFFFUL);
        return FALSE;
    }

    VideoPortZeroMemory(&regs, sizeof(regs));
    regs.Eax = 0x4F00UL;
    regs.Edi = IGFX2K_VDM_VBE_INFO_LIN;
    {
        VP_STATUS st = VideoPortInt10(HwDeviceExtension, &regs);
        if (st != NO_ERROR || (regs.Eax & 0xFFFFUL) != 0x004FUL) {
            igfx_record_diag(HwDeviceExtension, 2UL,
                             (st != NO_ERROR) ? (ULONG)st : (regs.Eax & 0xFFFFUL));
            return FALSE;
        }
    }

    if (!igfx_vdm_read(IGFX2K_VDM_VBE_INFO_LIN, &info, sizeof(info))) {
        igfx_record_diag(HwDeviceExtension, 3UL, 0xFFFFFFFFUL);
        return FALSE;
    }
    if (info.Signature[0] != 'V' || info.Signature[1] != 'E' ||
        info.Signature[2] != 'S' || info.Signature[3] != 'A') {
        igfx_record_diag(HwDeviceExtension, 3UL, 1UL);
        return FALSE;
    }
    if (info.Version < 0x0200u || info.VideoModePtr == 0UL) {
        igfx_record_diag(HwDeviceExtension, 3UL, (ULONG)info.Version);
        return FALSE;
    }

    ext->RebiosDetected = igfx_detect_rebios(&info);

    modes_seg = (USHORT)(info.VideoModePtr >> 16);
    modes_off = (USHORT)(info.VideoModePtr & 0xFFFFu);
    modes_lin = ((ULONG)modes_seg << 4) + (ULONG)modes_off;
    if (modes_lin >= 0x100000UL) {
        igfx_record_diag(HwDeviceExtension, 4UL, modes_lin);
        return FALSE;
    }
    mode_read_len = sizeof(mode_list);
    if (mode_read_len > ((0x100000UL - modes_lin) & ~1UL)) {
        mode_read_len = (0x100000UL - modes_lin) & ~1UL;
    }
    if (mode_read_len < sizeof(USHORT)) {
        igfx_record_diag(HwDeviceExtension, 4UL, mode_read_len);
        return FALSE;
    }
    VideoPortZeroMemory(mode_list, sizeof(mode_list));
    if (!igfx_vdm_read(modes_lin, mode_list, mode_read_len)) {
        igfx_record_diag(HwDeviceExtension, 4UL, 0xFFFFFFFFUL);
        return FALSE;
    }
    mode_list_max = mode_read_len / sizeof(USHORT);
    while (mode_list_cnt < mode_list_max && mode_list[mode_list_cnt] != 0xFFFFu) {
        mode_list_cnt++;
    }

    ext->VramSize = (ULONG)info.TotalMemory * 0x10000UL;
    ext->ModeCount = 0;

    for (i = 0; i < mode_list_cnt && ext->ModeCount < IGFX2K_MAX_MODES; i++) {
        USHORT id = mode_list[i];
        USHORT bpp, pitch, w, h;
        UCHAR rpos, gpos, bpos, rsz, gsz, bsz;
        ULONG frame_bytes;
        IGFX2K_MODE *dst;

        VideoPortZeroMemory(&mi, sizeof(mi));
        if (!igfx_vdm_write(IGFX2K_VDM_VBE_MODE_LIN, &mi, sizeof(mi))) {
            continue;
        }
        VideoPortZeroMemory(&regs, sizeof(regs));
        regs.Eax = 0x4F01UL;
        regs.Ecx = id;
        regs.Edi = IGFX2K_VDM_VBE_MODE_LIN;
        if (VideoPortInt10(HwDeviceExtension, &regs) != NO_ERROR ||
            (regs.Eax & 0xFFFFUL) != 0x004FUL) {
            continue;
        }
        if (!igfx_vdm_read(IGFX2K_VDM_VBE_MODE_LIN, &mi, sizeof(mi))) {
            continue;
        }
        /* Must be supported, color, graphics, linear framebuffer */
        if ((mi.ModeAttributes & 0x0099u) != 0x0099u || mi.PhysBasePtr == 0UL) {
            continue;
        }
        w = mi.XResolution;
        h = mi.YResolution;
        bpp = mi.BitsPerPixel;
        if (w < 640u || h < 480u) {
            continue;
        }
        if (bpp != 8u && bpp != 16u && bpp != 24u && bpp != 32u) {
            continue;
        }
        pitch = (info.Version >= 0x0300u && mi.LinBytesPerScanLine > 0u)
                ? mi.LinBytesPerScanLine : mi.BytesPerScanLine;
        if (pitch < (ULONG)w * (bpp / 8u)) {
            continue;
        }
        frame_bytes = (ULONG)pitch * (ULONG)h;
        if (ext->VramSize > 0UL && frame_bytes > ext->VramSize) {
            continue;
        }
        if (info.Version >= 0x0300u && mi.LinRedMaskSize > 0u) {
            rsz = mi.LinRedMaskSize;   rpos = mi.LinRedFieldPosition;
            gsz = mi.LinGreenMaskSize; gpos = mi.LinGreenFieldPosition;
            bsz = mi.LinBlueMaskSize;  bpos = mi.LinBlueFieldPosition;
        } else {
            rsz = mi.RedMaskSize;   rpos = mi.RedFieldPosition;
            gsz = mi.GreenMaskSize; gpos = mi.GreenFieldPosition;
            bsz = mi.BlueMaskSize;  bpos = mi.BlueFieldPosition;
        }
        if (bpp == 16u && rsz == 0u) {
            rsz = 5u; rpos = 11u; gsz = 6u; gpos = 5u; bsz = 5u; bpos = 0u;
        } else if ((bpp == 24u || bpp == 32u) && rsz == 0u) {
            rsz = 8u; rpos = 16u; gsz = 8u; gpos = 8u; bsz = 8u; bpos = 0u;
        }

        dst = &ext->Modes[ext->ModeCount++];
        dst->ModeId = id;
        dst->Width = w;
        dst->Height = h;
        dst->Bpp = bpp;
        dst->Pitch = pitch;
        dst->PhysBase = mi.PhysBasePtr;
        dst->FrameBytes = frame_bytes;
        dst->RedSize = rsz;     dst->RedPos = rpos;
        dst->GreenSize = gsz;   dst->GreenPos = gpos;
        dst->BlueSize = bsz;    dst->BluePos = bpos;

        if (mi.PhysBasePtr < fb_phy) fb_phy = mi.PhysBasePtr;
        if (frame_bytes > max_mem) max_mem = frame_bytes;
    }

    if (ext->ModeCount == 0u || fb_phy == 0xFFFFFFFFUL) {
        igfx_record_diag(HwDeviceExtension, 5UL, ext->ModeCount);
        return FALSE;
    }
    ext->VramBase = fb_phy;
    if (ext->VramSize < max_mem) {
        ext->VramSize = (max_mem + 0xFFFFUL) & ~0xFFFFUL;
    }

    /* Cap the mapped framebuffer window to avoid exhausting Win2k's 32-bit
     * System PTE pool on a 256 MiB BAR; keep full ext->VramSize for MTRR. */
    need = (max_mem + 0xFFFFFUL) & ~0xFFFFFUL;
    if (need < 0x1000000UL) {
        need = 0x1000000UL;
    }
    ext->MapVramSize = (ext->VramSize > 0UL && ext->VramSize < need) ? ext->VramSize : need;

    /* Under ReBIOS, lock exclusively to the native 32 bpp BGRX GOP mode so
     * direct_update() keeps the framebuffer mapped directly in EPT and hda2k.sys
     * stays completely safe. */
    if (ext->RebiosDetected) {
        LONG best_idx = -1;
        ULONG best_area = 0UL;
        for (i = 0; i < ext->ModeCount; i++) {
            const IGFX2K_MODE *m = &ext->Modes[i];
            if (m->Bpp == 32u && m->RedPos == 16u && m->GreenPos == 8u && m->BluePos == 0u) {
                ULONG area = (ULONG)m->Width * (ULONG)m->Height;
                if (area > best_area) {
                    best_area = area;
                    best_idx = (LONG)i;
                }
            }
        }
        if (best_idx >= 0) {
            ext->Modes[0] = ext->Modes[best_idx];
            ext->ModeCount = 1u;
        }
    }
    ext->Probed = TRUE;
    igfx_record_diag(HwDeviceExtension, 100UL, ext->ModeCount);
    return TRUE;
}

static BOOLEAN igfx_ensure_probed(PVOID HwDeviceExtension, IGFX2K_EXT *ext) {
    if (ext->Probed && ext->ModeCount > 0u) {
        return TRUE;
    }
    return igfx_probe_vbe_modes(HwDeviceExtension, ext);
}

static ULONG igfx_mask(UCHAR size, UCHAR pos) {
    if (size == 0u || size >= 32u) return 0UL;
    return ((1UL << size) - 1UL) << pos;
}

static VOID igfx_fill_mode_info(const IGFX2K_MODE *m, ULONG index, PVIDEO_MODE_INFORMATION out) {
    VideoPortZeroMemory(out, sizeof(*out));
    out->Length = sizeof(*out);
    out->ModeIndex = index;
    out->VisScreenWidth = m->Width;
    out->VisScreenHeight = m->Height;
    out->ScreenStride = m->Pitch;
    out->NumberOfPlanes = 1u;
    out->BitsPerPlane = m->Bpp;
    out->Frequency = 60u;
    out->XMillimeter = 320u;
    out->YMillimeter = 240u;
    if (m->Bpp == 8u) {
        out->NumberRedBits = 6u;
        out->NumberGreenBits = 6u;
        out->NumberBlueBits = 6u;
        out->AttributeFlags = VIDEO_MODE_GRAPHICS | VIDEO_MODE_COLOR |
                              VIDEO_MODE_PALETTE_DRIVEN | VIDEO_MODE_MANAGED_PALETTE |
                              VIDEO_MODE_NO_OFF_SCREEN;
    } else {
        out->NumberRedBits = m->RedSize;
        out->NumberGreenBits = m->GreenSize;
        out->NumberBlueBits = m->BlueSize;
        out->RedMask = igfx_mask(m->RedSize, m->RedPos);
        out->GreenMask = igfx_mask(m->GreenSize, m->GreenPos);
        out->BlueMask = igfx_mask(m->BlueSize, m->BluePos);
        out->AttributeFlags = VIDEO_MODE_GRAPHICS | VIDEO_MODE_COLOR | VIDEO_MODE_NO_OFF_SCREEN;
    }
    out->VideoMemoryBitmapWidth = m->Pitch / (m->Bpp / 8u);
    out->VideoMemoryBitmapHeight = m->Height;
}

/* ---- VideoPort miniport callbacks --------------------------------------- */

static VP_STATUS NTAPI Igfx2kFindAdapter(
    PVOID HwDeviceExtension,
    PVOID HwContext,
    PWSTR ArgumentString,
    PVIDEO_PORT_CONFIG_INFO ConfigInfo,
    PUCHAR Again)
{
    IGFX2K_EXT *ext = (IGFX2K_EXT *)HwDeviceExtension;
    ULONG enableMtrr = 1UL;
    ULONG disableMtrr = 0UL;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(ArgumentString);

    if (Again) *Again = 0;

    VideoPortZeroMemory(ext, sizeof(*ext));

    /* Win2k SP4 videoprt.sys requires non-zero VdmPhysicalVideoMemoryAddress
     * to initialize the CSRSS VDM used by VideoPortInt10. */
    ConfigInfo->VdmPhysicalVideoMemoryAddress.LowPart = 0x000A0000UL;
    ConfigInfo->VdmPhysicalVideoMemoryAddress.HighPart = 0L;
    ConfigInfo->VdmPhysicalVideoMemoryLength = 0x00020000UL;
    ConfigInfo->NumEmulatorAccessEntries = 0;
    ConfigInfo->EmulatorAccessEntries = NULL;
    ConfigInfo->EmulatorAccessEntriesContext = 0;
    ConfigInfo->HardwareStateSize = 0;

    VideoPortGetRegistryParameters(HwDeviceExtension, L"EnableMtrrWc", FALSE,
                                   igfx_reg_dword_cb, &enableMtrr);
    VideoPortGetRegistryParameters(HwDeviceExtension, L"DisableMtrrWc", FALSE,
                                   igfx_reg_dword_cb, &disableMtrr);
    ext->EnableMtrrWc = (enableMtrr != 0UL && disableMtrr == 0UL) ? TRUE : FALSE;

    /* Do NOT call VideoPortInt10 here; CSRSS VDM is not initialized until
     * right before Igfx2kInitialize runs. */
    return NO_ERROR;
}

static BOOLEAN NTAPI Igfx2kInitialize(PVOID HwDeviceExtension) {
    return igfx_ensure_probed(HwDeviceExtension, (IGFX2K_EXT *)HwDeviceExtension);
}

static BOOLEAN NTAPI Igfx2kResetHw(PVOID HwDeviceExtension, ULONG Columns, ULONG Rows) {
    IGFX2K_EXT *ext = (IGFX2K_EXT *)HwDeviceExtension;
    UNREFERENCED_PARAMETER(Columns);
    UNREFERENCED_PARAMETER(Rows);
    if (ext && ext->RebiosDetected) {
        ext->RebiosDirectActive = FALSE;
    }
    /* Return FALSE so VideoPort/HAL resets text mode via INT 10h safely */
    return FALSE;
}

static VP_STATUS NTAPI Igfx2kGetPowerState(
    PVOID HwDeviceExtension,
    ULONG HwId,
    PVIDEO_POWER_MANAGEMENT VideoPowerControl)
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    UNREFERENCED_PARAMETER(HwId);
    if (!VideoPowerControl) return ERROR_INVALID_PARAMETER;
    return NO_ERROR;
}

static VP_STATUS NTAPI Igfx2kSetPowerState(
    PVOID HwDeviceExtension,
    ULONG HwId,
    PVIDEO_POWER_MANAGEMENT VideoPowerControl)
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    UNREFERENCED_PARAMETER(HwId);
    if (!VideoPowerControl) return ERROR_INVALID_PARAMETER;
    return NO_ERROR;
}

static VP_STATUS NTAPI Igfx2kGetChildDescriptor(
    PVOID HwDeviceExtension,
    PVIDEO_CHILD_ENUM_INFO ChildEnumInfo,
    PVIDEO_CHILD_TYPE VideoChildType,
    PUCHAR pChildDescriptor,
    PULONG UId,
    PULONG pUnused)
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    UNREFERENCED_PARAMETER(ChildEnumInfo);
    UNREFERENCED_PARAMETER(VideoChildType);
    UNREFERENCED_PARAMETER(pChildDescriptor);
    UNREFERENCED_PARAMETER(UId);
    UNREFERENCED_PARAMETER(pUnused);
    return VIDEO_ENUM_NO_MORE_DEVICES;
}

static BOOLEAN NTAPI Igfx2kStartIO(PVOID HwDeviceExtension, PVIDEO_REQUEST_PACKET Vrp) {
    IGFX2K_EXT *ext = (IGFX2K_EXT *)HwDeviceExtension;
    PSTATUS_BLOCK sb = Vrp->StatusBlock;

    sb->Status = ERROR_INVALID_FUNCTION;
    sb->Information = 0;

    switch (Vrp->IoControlCode) {
    case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES: {
        PVIDEO_NUM_MODES nm;
        if (!igfx_ensure_probed(HwDeviceExtension, ext)) {
            sb->Status = ERROR_DEV_NOT_EXIST;
            return TRUE;
        }
        if (Vrp->OutputBufferLength < sizeof(VIDEO_NUM_MODES)) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        nm = (PVIDEO_NUM_MODES)Vrp->OutputBuffer;
        nm->NumModes = ext->ModeCount;
        nm->ModeInformationLength = sizeof(VIDEO_MODE_INFORMATION);
        sb->Information = sizeof(VIDEO_NUM_MODES);
        sb->Status = NO_ERROR;
        return TRUE;
    }

    case IOCTL_VIDEO_QUERY_AVAIL_MODES: {
        ULONG needed;
        PVIDEO_MODE_INFORMATION arr;
        ULONG i;
        if (!igfx_ensure_probed(HwDeviceExtension, ext)) {
            sb->Status = ERROR_DEV_NOT_EXIST;
            return TRUE;
        }
        needed = ext->ModeCount * sizeof(VIDEO_MODE_INFORMATION);
        if (Vrp->OutputBufferLength < needed) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        arr = (PVIDEO_MODE_INFORMATION)Vrp->OutputBuffer;
        for (i = 0; i < ext->ModeCount; i++) {
            igfx_fill_mode_info(&ext->Modes[i], i, &arr[i]);
        }
        sb->Information = needed;
        sb->Status = NO_ERROR;
        return TRUE;
    }

    case IOCTL_VIDEO_QUERY_CURRENT_MODE: {
        if (!igfx_ensure_probed(HwDeviceExtension, ext)) {
            sb->Status = ERROR_DEV_NOT_EXIST;
            return TRUE;
        }
        if (Vrp->OutputBufferLength < sizeof(VIDEO_MODE_INFORMATION)) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        if (ext->CurrentMode >= ext->ModeCount) {
            sb->Status = ERROR_INVALID_PARAMETER;
            return TRUE;
        }
        igfx_fill_mode_info(&ext->Modes[ext->CurrentMode], ext->CurrentMode,
                            (PVIDEO_MODE_INFORMATION)Vrp->OutputBuffer);
        sb->Information = sizeof(VIDEO_MODE_INFORMATION);
        sb->Status = NO_ERROR;
        return TRUE;
    }

    case IOCTL_VIDEO_SET_CURRENT_MODE: {
        ULONG req;
        const IGFX2K_MODE *m;
        if (!igfx_ensure_probed(HwDeviceExtension, ext)) {
            sb->Status = ERROR_DEV_NOT_EXIST;
            return TRUE;
        }
        if (Vrp->InputBufferLength < sizeof(VIDEO_MODE)) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        req = ((PVIDEO_MODE)Vrp->InputBuffer)->RequestedMode;
        req &= ~(VIDEO_MODE_NO_ZERO_MEMORY | VIDEO_MODE_MAP_MEM_LINEAR);
        if (req >= ext->ModeCount) {
            sb->Status = ERROR_INVALID_PARAMETER;
            return TRUE;
        }
        m = &ext->Modes[req];

        /* Skip redundant INT 10h 4F02h if ReBIOS direct-GOP is already locked */
        if (!(ext->RebiosDetected && ext->RebiosDirectActive && req == ext->CurrentMode)) {
            VIDEO_X86_BIOS_ARGUMENTS regs;
            VP_STATUS st;
            VideoPortZeroMemory(&regs, sizeof(regs));
            regs.Eax = 0x4F02UL;
            regs.Ebx = (ULONG)m->ModeId | 0x4000UL;
            st = VideoPortInt10(HwDeviceExtension, &regs);
            if (st != NO_ERROR || (regs.Eax & 0xFFFFUL) != 0x004FUL) {
                igfx_record_diag(HwDeviceExtension, 201UL,
                                 (st != NO_ERROR) ? (ULONG)st : (regs.Eax & 0xFFFFUL));
                sb->Status = ERROR_INVALID_PARAMETER;
                return TRUE;
            }
            if (ext->RebiosDetected) {
                ULONG ms;
                /* Give ReBIOS vga_refresh() time to run direct_update() */
                for (ms = 0; ms < 60u; ms++) {
                    VideoPortStallExecution(1000u);
                }
                ext->RebiosDirectActive = TRUE;
                igfx_write_ica_marker(TRUE, m->Width, m->Height);
            }
        }

        if (ext->EnableMtrrWc && ext->RebiosDetected && !ext->MtrrApplied) {
            if (igfx_rebios_mtrr_set_wc(HwDeviceExtension, ext,
                                        ext->VramBase, ext->VramSize, m->FrameBytes)) {
                ext->MtrrApplied = TRUE;
            }
        }

        ext->CurrentMode = req;
        igfx_record_diag(HwDeviceExtension, 200UL, (ULONG)m->ModeId);
        sb->Status = NO_ERROR;
        return TRUE;
    }

    case IOCTL_VIDEO_MAP_VIDEO_MEMORY: {
        PVIDEO_MEMORY vm;
        PVIDEO_MEMORY_INFORMATION vmi;
        PHYSICAL_ADDRESS pa;
        ULONG len;
        ULONG inIoSpace;
        VP_STATUS st;

        if (!igfx_ensure_probed(HwDeviceExtension, ext)) {
            sb->Status = ERROR_DEV_NOT_EXIST;
            return TRUE;
        }
        if (Vrp->InputBufferLength < sizeof(VIDEO_MEMORY) ||
            Vrp->OutputBufferLength < sizeof(VIDEO_MEMORY_INFORMATION)) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        vm = (PVIDEO_MEMORY)Vrp->InputBuffer;
        vmi = (PVIDEO_MEMORY_INFORMATION)Vrp->OutputBuffer;

        pa.QuadPart = (LONGLONG)ext->VramBase;
        len = ext->MapVramSize;
        inIoSpace = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_P6CACHE;
        vmi->VideoRamBase = vm->RequestedVirtualAddress;
        st = VideoPortMapMemory(HwDeviceExtension, pa, &len, &inIoSpace, &vmi->VideoRamBase);
        if (st != NO_ERROR) {
            len = ext->MapVramSize;
            inIoSpace = VIDEO_MEMORY_SPACE_MEMORY;
            vmi->VideoRamBase = vm->RequestedVirtualAddress;
            st = VideoPortMapMemory(HwDeviceExtension, pa, &len, &inIoSpace, &vmi->VideoRamBase);
        }
        if (st != NO_ERROR && ext->CurrentMode < ext->ModeCount) {
            ULONG min_len = (ext->Modes[ext->CurrentMode].FrameBytes + 0xFFFFUL) & ~0xFFFFUL;
            if (min_len > 0UL && min_len < ext->MapVramSize) {
                len = min_len;
                inIoSpace = VIDEO_MEMORY_SPACE_MEMORY;
                vmi->VideoRamBase = vm->RequestedVirtualAddress;
                st = VideoPortMapMemory(HwDeviceExtension, pa, &len, &inIoSpace, &vmi->VideoRamBase);
            }
        }
        if (st != NO_ERROR) {
            igfx_record_diag(HwDeviceExtension, 301UL, (ULONG)st);
            sb->Status = st;
            return TRUE;
        }
        igfx_record_diag(HwDeviceExtension, 300UL, len);
        vmi->VideoRamLength = len;
        vmi->FrameBufferBase = vmi->VideoRamBase;
        if (ext->CurrentMode < ext->ModeCount && ext->Modes[ext->CurrentMode].PhysBase >= ext->VramBase) {
            ULONG off = ext->Modes[ext->CurrentMode].PhysBase - ext->VramBase;
            if (off < len) {
                vmi->FrameBufferBase = (PUCHAR)vmi->VideoRamBase + off;
                vmi->FrameBufferLength = len - off;
            } else {
                vmi->FrameBufferLength = len;
            }
        } else {
            vmi->FrameBufferLength = len;
        }
        sb->Information = sizeof(VIDEO_MEMORY_INFORMATION);
        sb->Status = NO_ERROR;
        return TRUE;
    }

    case IOCTL_VIDEO_UNMAP_VIDEO_MEMORY: {
        PVIDEO_MEMORY vm;
        if (Vrp->InputBufferLength < sizeof(VIDEO_MEMORY)) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        vm = (PVIDEO_MEMORY)Vrp->InputBuffer;
        sb->Status = VideoPortUnmapMemory(HwDeviceExtension, vm->RequestedVirtualAddress, NULL);
        return TRUE;
    }

    case IOCTL_VIDEO_SET_COLOR_REGISTERS: {
        PVIDEO_CLUT clut;
        ULONG i;
        if (Vrp->InputBufferLength < sizeof(VIDEO_CLUT)) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        clut = (PVIDEO_CLUT)Vrp->InputBuffer;
        if (Vrp->InputBufferLength < (sizeof(VIDEO_CLUT) - sizeof(ULONG)) +
            (ULONG)clut->NumEntries * sizeof(ULONG)) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        for (i = 0; i < clut->NumEntries; i++) {
            igfx_out8(0x3C8u, (UCHAR)(clut->FirstEntry + i));
            igfx_out8(0x3C9u, clut->LookupTable[i].RgbArray.Red >> 2);
            igfx_out8(0x3C9u, clut->LookupTable[i].RgbArray.Green >> 2);
            igfx_out8(0x3C9u, clut->LookupTable[i].RgbArray.Blue >> 2);
        }
        sb->Status = NO_ERROR;
        return TRUE;
    }

    case IOCTL_VIDEO_RESET_DEVICE: {
        VIDEO_X86_BIOS_ARGUMENTS regs;
        if (ext->RebiosDetected) {
            ext->RebiosDirectActive = FALSE;
            igfx_write_ica_marker(FALSE, 0, 0);
        }
        VideoPortZeroMemory(&regs, sizeof(regs));
        regs.Eax = 0x0003UL;
        VideoPortInt10(HwDeviceExtension, &regs);
        sb->Status = NO_ERROR;
        return TRUE;
    }

    case IOCTL_VIDEO_QUERY_PUBLIC_ACCESS_RANGES:
        sb->Status = ERROR_INVALID_FUNCTION;
        return TRUE;

    default:
        sb->Status = ERROR_INVALID_FUNCTION;
        return TRUE;
    }
}

ULONG NTAPI DriverEntry(PVOID Context1, PVOID Context2) {
    VIDEO_HW_INITIALIZATION_DATA hwInit;

    VideoPortZeroMemory(&hwInit, sizeof(hwInit));
    /* Exact Windows 2000 SP4 size (before HwLegacyResourceList added in late DDK/XP) */
    hwInit.HwInitDataSize = FIELD_OFFSET(VIDEO_HW_INITIALIZATION_DATA, HwLegacyResourceList);
    hwInit.AdapterInterfaceType = PCIBus;
    hwInit.HwFindAdapter = Igfx2kFindAdapter;
    hwInit.HwInitialize = Igfx2kInitialize;
    hwInit.HwStartIO = Igfx2kStartIO;
    hwInit.HwResetHw = Igfx2kResetHw;
    hwInit.HwSetPowerState = Igfx2kSetPowerState;
    hwInit.HwGetPowerState = Igfx2kGetPowerState;
    hwInit.HwGetVideoChildDescriptor = Igfx2kGetChildDescriptor;
    hwInit.HwDeviceExtensionSize = sizeof(IGFX2K_EXT);

    return VideoPortInitialize(Context1, Context2, &hwInit, NULL);
}
