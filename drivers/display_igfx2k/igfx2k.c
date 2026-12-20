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

#ifndef _WIN64
/* Exported by Windows 2000 ntoskrnl.exe (NT 5.0+) */
__declspec(dllimport) KAFFINITY NTAPI KeQueryActiveProcessors(VOID);
__declspec(dllimport) VOID NTAPI KeSetSystemAffinityThread(KAFFINITY Affinity);
__declspec(dllimport) VOID NTAPI KeRevertToUserAffinityThread(VOID);
#endif

#ifdef _WIN64
#define IGFX_MAX_CPUS            64u
#else
#define IGFX_MAX_CPUS            32u
#endif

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
    IGFX2K_MODE    NativeMode;
    BOOLEAN        HasVirtual16;
    IGFX2K_MODE    Modes[IGFX2K_MAX_MODES];
    KDPC           MtrrDpcs[IGFX_MAX_CPUS];
    IGFX_MTRR_SYNC MtrrSync;
    PVOID          MmMappedBase;
    ULONG          MmMappedLen;
#ifdef _WIN64
    VIDEO_PORT_INT10_INTERFACE Int10;
    BOOLEAN                    HasInt10;
#endif
} IGFX2K_EXT;

/* ---- Inline CPU helpers (Ring-0 MTRR & IRQ save/restore) ---------------- */

static __inline ULONG_PTR igfx_irq_save(VOID) {
    ULONG_PTR flags;
#ifdef _WIN64
    __asm__ __volatile__("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
#else
    __asm__ __volatile__("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
#endif
    return flags;
}

static __inline VOID igfx_irq_restore(ULONG_PTR flags) {
#ifdef _WIN64
    __asm__ __volatile__("pushq %0; popfq" : : "r"(flags) : "memory", "cc");
#else
    __asm__ __volatile__("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
#endif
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
#ifdef _WIN64
    __asm__ __volatile__("mfence" ::: "memory");
#else
    __asm__ __volatile__("lock; addl $0, 0(%%esp)" ::: "memory", "cc");
#endif
}

static __inline VOID igfx_atomic_inc(volatile LONG *p) {
    __asm__ __volatile__("lock; incl (%0)" : : "r"(p) : "memory", "cc");
}

static __inline ULONGLONG igfx_rdtsc(VOID) {
    ULONG lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((ULONGLONG)hi << 32) | (ULONGLONG)lo;
}

static __inline VOID igfx_vram_zero_write(PVOID dst, ULONG bytes) {
    SIZE_T count;
    ULONG zero = 0UL;
#ifdef _WIN64
    count = (SIZE_T)(bytes >> 3);
    __asm__ __volatile__(
        "cld\n\t"
        "rep stosq"
        : "+D"(dst), "+c"(count)
        : "a"((ULONGLONG)zero)
        : "memory", "cc");
#else
    count = (SIZE_T)(bytes >> 2);
    __asm__ __volatile__(
        "cld\n\t"
        "rep stosl"
        : "+D"(dst), "+c"(count)
        : "a"(zero)
        : "memory", "cc");
#endif
    igfx_mb();
}

static ULONG igfx_measure_vram_us(PVOID fb, ULONG bytes) {
    ULONGLONG t0, t1, tsc_per_ms, dt;

    if (!fb || bytes < 0x1000UL) {
        return 0xFFFFFFFFUL;
    }

    igfx_mb();
    t0 = igfx_rdtsc();
    VideoPortStallExecution(1000u);
    igfx_mb();
    t1 = igfx_rdtsc();
    tsc_per_ms = (t1 >= t0) ? (t1 - t0) : 0ULL;

    igfx_mb();
    t0 = igfx_rdtsc();
    igfx_vram_zero_write(fb, bytes);
    t1 = igfx_rdtsc();
    dt = (t1 >= t0) ? (t1 - t0) : 0ULL;

    if (tsc_per_ms == 0ULL) {
        return 0xFFFFFFFFUL;
    }
    while (tsc_per_ms > 0x001FFFFFULL || dt > 0x001FFFFFULL) {
        tsc_per_ms >>= 1;
        dt >>= 1;
    }
    if (tsc_per_ms == 0ULL) {
        return 0xFFFFFFFFUL;
    }
    return (ULONG)(((ULONG)dt * 1000UL) / (ULONG)tsc_per_ms);
}

static ULONG igfx_measure_vram_read_us(PVOID fb, ULONG bytes) {
    ULONGLONG t0, t1, tsc_per_ms, dt;
    ULONG i;

    if (!fb || bytes < 0x1000UL) {
        return 0xFFFFFFFFUL;
    }

    igfx_mb();
    t0 = igfx_rdtsc();
    VideoPortStallExecution(1000u);
    igfx_mb();
    t1 = igfx_rdtsc();
    tsc_per_ms = (t1 >= t0) ? (t1 - t0) : 0ULL;

    igfx_mb();
    t0 = igfx_rdtsc();
#ifdef _WIN64
    {
        const volatile ULONGLONG *p = (const volatile ULONGLONG *)fb;
        ULONG count = bytes >> 3;
        ULONGLONG acc = 0ULL;
        for (i = 0; i < count; i++) {
            acc ^= p[i];
        }
        (void)acc;
    }
#else
    {
        const volatile ULONG *p = (const volatile ULONG *)fb;
        ULONG count = bytes >> 2;
        ULONG acc = 0UL;
        for (i = 0; i < count; i++) {
            acc ^= p[i];
        }
        (void)acc;
    }
#endif
    igfx_mb();
    t1 = igfx_rdtsc();
    dt = (t1 >= t0) ? (t1 - t0) : 0ULL;

    if (tsc_per_ms == 0ULL) {
        return 0xFFFFFFFFUL;
    }
    while (tsc_per_ms > 0x001FFFFFULL || dt > 0x001FFFFFULL) {
        tsc_per_ms >>= 1;
        dt >>= 1;
    }
    if (tsc_per_ms == 0ULL) {
        return 0xFFFFFFFFUL;
    }
    return (ULONG)(((ULONG)dt * 1000UL) / (ULONG)tsc_per_ms);
}

#ifdef _WIN64
static VOID igfx_record_diag(PVOID HwDeviceExtension, ULONG stage, ULONG status);

static BOOLEAN igfx_ensure_int10(PVOID HwDeviceExtension, IGFX2K_EXT *ext) {
    VP_STATUS st;
    if (ext->HasInt10) {
        return TRUE;
    }
    VideoPortZeroMemory(&ext->Int10, sizeof(ext->Int10));
    ext->Int10.Size = sizeof(ext->Int10);
    ext->Int10.Version = VIDEO_PORT_INT10_INTERFACE_VERSION_1;
    st = VideoPortQueryServices(HwDeviceExtension, VideoPortServicesInt10, (PINTERFACE)&ext->Int10);
    if (st != NO_ERROR ||
        !ext->Int10.Int10AllocateBuffer ||
        !ext->Int10.Int10FreeBuffer ||
        !ext->Int10.Int10ReadMemory ||
        !ext->Int10.Int10WriteMemory ||
        !ext->Int10.Int10CallBios) {
        igfx_record_diag(HwDeviceExtension, 0UL, (ULONG)st);
        return FALSE;
    }
    ext->HasInt10 = TRUE;
    return TRUE;
}

static BOOLEAN igfx_rm_read(IGFX2K_EXT *ext, USHORT seg, USHORT off, PVOID dst, ULONG len) {
    if (!ext->HasInt10 || len == 0UL) {
        return FALSE;
    }
    return (ext->Int10.Int10ReadMemory(ext->Int10.Context, seg, off, dst, len) == NO_ERROR);
}

static BOOLEAN igfx_rm_write(IGFX2K_EXT *ext, USHORT seg, USHORT off, const VOID *src, ULONG len) {
    if (!ext->HasInt10 || len == 0UL) {
        return FALSE;
    }
    return (ext->Int10.Int10WriteMemory(ext->Int10.Context, seg, off, (PVOID)src, len) == NO_ERROR);
}
#else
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
#endif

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

static VOID igfx_record_dword(PVOID HwDeviceExtension, PWSTR name, ULONG val) {
    VideoPortSetRegistryParameters(HwDeviceExtension, name, &val, sizeof(val));
}

static VOID igfx_record_mtrr_diag(PVOID HwDeviceExtension, ULONG val) {
    igfx_record_dword(HwDeviceExtension, L"DiagMtrr", val);
}

/* ---- ReBIOS SMP-safe Write-Combining MTRR setup (DPC MP rendezvous) ----- */

/* Caller MUST already hold IF=0. ReBIOS emulates MTRRs purely in EPT and
 * gpt_flush() wakes APs via host IPI even with guest IF=0, so no CR0.CD or
 * WBINVD is needed. */
static ULONG igfx_query_high_ram_end_4g(VOID) {
    PPHYSICAL_MEMORY_RANGE ranges;
    ULONGLONG max_phys = 0ULL;
    ULONG i;
    ULONG hi;
    ULONG lo;

    ranges = MmGetPhysicalMemoryRanges();
    if (ranges == NULL) {
        return 16UL; /* Safe 64 GiB ceiling if query fails */
    }
    for (i = 0; i < 4096UL; i++) {
        ULONGLONG base = (ULONGLONG)ranges[i].BaseAddress.QuadPart;
        ULONGLONG len = (ULONGLONG)ranges[i].NumberOfBytes.QuadPart;
        ULONGLONG end;
        if (base == 0ULL && len == 0ULL) {
            break;
        }
        if (len > (~0ULL - base)) {
            ExFreePool(ranges);
            return 16UL;
        }
        end = base + len;
        if (end > max_phys) {
            max_phys = end;
        }
    }
    ExFreePool(ranges);
    if (i == 4096UL) {
        return 16UL;
    }

    hi = (ULONG)(max_phys >> 32);
    lo = (ULONG)(max_phys & 0xFFFFFFFFULL);
    if (lo != 0UL) {
        if (hi == 0xFFFFFFFFUL) {
            return 0xFFFFFFFFUL;
        }
        hi++;
    }
    return hi;
}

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
            ULONG mask_lo = rebios_mtrr_entry_mask_lo(plan, i);
            ULONG mask_hi_i = rebios_mtrr_entry_mask_hi(plan, i, mask_hi);
            igfx_wrmsr(REBIOS_MSR_MTRR_BASE0 + i * 2UL, plan->base[i] | plan->type[i], plan->base_hi[i]);
            igfx_wrmsr(REBIOS_MSR_MTRR_BASE0 + i * 2UL + 1UL, mask_lo, mask_hi_i);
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
    ULONG_PTR flags;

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
    ULONG high_end_4g;
    BOOLEAN fb_in_uc = FALSE;
    ULONG chosen_cov = 0UL;
    rebios_mtrr_plan_t best;
    IGFX_MTRR_SYNC *sync = &ext->MtrrSync;
    KAFFINITY active;
    LONG ap_count = 0;
    LONG queued_count = 0;
    UCHAR queued[IGFX_MAX_CPUS];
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

    /* Query physical RAM ranges at PASSIVE_LEVEL before affinity pinning/DPC */
    high_end_4g = igfx_query_high_ram_end_4g();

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

    igfx_record_dword(HwDeviceExtension, L"DiagMtrrTolud", tolud);
    igfx_record_dword(HwDeviceExtension, L"DiagMtrrHigh4G", high_end_4g);

    if (!fb_in_uc || tolud == 0UL || tolud == 0xFFFFFFFFUL || fb_base < tolud) {
        igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000007UL);
        KeRevertToUserAffinityThread();
        return FALSE;
    }

    if (!rebios_mtrr_solve_with_fallback_ex(tolud, fb_base, fb_size, fb_min_size,
                                            var_cnt, high_end_4g, mask_hi,
                                            &best, &chosen_cov)) {
        igfx_record_mtrr_diag(HwDeviceExtension, 0xE0000008UL);
        KeRevertToUserAffinityThread();
        return FALSE;
    }

    active = KeQueryActiveProcessors();
    for (cpu = 1; cpu < IGFX_MAX_CPUS; cpu++) {
        if (active & ((KAFFINITY)1ULL << cpu)) {
            ap_count++;
        }
    }

    if (ap_count == 0) {
        ULONG_PTR flags = igfx_irq_save();
        igfx_apply_mtrr_plan_raw(&best, mask_hi, def_lo);
        igfx_irq_restore(flags);
        igfx_record_dword(HwDeviceExtension, L"DiagMtrrDef",
                          best.def_type | (best.count << 8) | (var_cnt << 16));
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

    for (cpu = 1; cpu < IGFX_MAX_CPUS; cpu++) {
        if (active & ((KAFFINITY)1ULL << cpu)) {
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
        for (cpu = 1; cpu < IGFX_MAX_CPUS; cpu++) {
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
#ifdef _WIN64
        KIRQL oldIrql = PASSIVE_LEVEL;
        KeRaiseIrql(DISPATCH_LEVEL, &oldIrql);
#else
        KIRQL oldIrql = KfRaiseIrql(DISPATCH_LEVEL);
#endif
        ULONG spins;
        ULONG_PTR flags;

        for (spins = 0; spins < 200000000UL && sync->Arrived < queued_count; spins++) {
            igfx_cpu_pause();
        }
        if (sync->Arrived < queued_count) {
            LONG expected_done = queued_count;
            sync->Abort = 1;
            igfx_mb();
            for (cpu = 1; cpu < IGFX_MAX_CPUS; cpu++) {
                if (queued[cpu] && KeRemoveQueueDpc(&ext->MtrrDpcs[cpu])) {
                    expected_done--;
                }
            }
#ifdef _WIN64
            KeLowerIrql(oldIrql);
#else
            KfLowerIrql(oldIrql);
#endif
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
#ifdef _WIN64
        KeLowerIrql(oldIrql);
#else
        KfLowerIrql(oldIrql);
#endif

        while (sync->Done < queued_count) {
            igfx_cpu_pause();
        }
    }

    igfx_record_dword(HwDeviceExtension, L"DiagMtrrDef",
                      best.def_type | (best.count << 8) | (var_cnt << 16));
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

static BOOLEAN igfx_ptr_contains_rebios(IGFX2K_EXT *ext, ULONG far_ptr) {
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
#ifdef _WIN64
    if (!igfx_rm_read(ext, (USHORT)(far_ptr >> 16), (USHORT)(far_ptr & 0xFFFFu), buf, read_len)) {
        return FALSE;
    }
#else
    UNREFERENCED_PARAMETER(ext);
    if (!igfx_vdm_read(lin, buf, read_len)) {
        return FALSE;
    }
#endif
    return igfx_mem_contains_rebios(buf, read_len);
}

static BOOLEAN igfx_detect_rebios(IGFX2K_EXT *ext, const VBE_INFO_BLOCK *info) {
    UCHAR buf[512];
    ULONG addr;

    if (igfx_ptr_contains_rebios(ext, info->OemStringPtr) ||
        igfx_ptr_contains_rebios(ext, info->OemVendorNamePtr)) {
        return TRUE;
    }

    for (addr = 0xC0000UL; addr < 0xC8000UL; addr += sizeof(buf)) {
#ifdef _WIN64
        if (!igfx_rm_read(ext, 0xC000u, (USHORT)(addr - 0xC0000UL), buf, sizeof(buf))) {
            continue;
        }
#else
        if (!igfx_vdm_read(addr, buf, sizeof(buf))) {
            continue;
        }
#endif
        if (igfx_mem_contains_rebios(buf, sizeof(buf))) {
            return TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN igfx_probe_vbe_modes(PVOID HwDeviceExtension, IGFX2K_EXT *ext) {
    VBE_INFO_BLOCK info;
    VBE_MODE_INFO mi;
#ifdef _WIN64
    INT10_BIOS_ARGUMENTS regs;
    USHORT bufSeg = 0, bufOff = 0;
    ULONG bufLen = 0x1000UL;
    BOOLEAN bufAlloc = FALSE;
    BOOLEAN ok = FALSE;
#else
    VIDEO_X86_BIOS_ARGUMENTS regs;
#endif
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

#ifdef _WIN64
    if (!igfx_ensure_int10(HwDeviceExtension, ext)) {
        return FALSE;
    }
    {
        VP_STATUS st = ext->Int10.Int10AllocateBuffer(ext->Int10.Context, &bufSeg, &bufOff, &bufLen);
        if (st != NO_ERROR || bufLen < 0x0400UL) {
            if (st == NO_ERROR) {
                ext->Int10.Int10FreeBuffer(ext->Int10.Context, bufSeg, bufOff);
            }
            igfx_record_diag(HwDeviceExtension, 1UL, (ULONG)st);
            return FALSE;
        }
        bufAlloc = TRUE;
    }

    VideoPortZeroMemory(&regs, sizeof(regs));
    regs.Eax = 0x0F00UL;
    {
        VP_STATUS st = ext->Int10.Int10CallBios(ext->Int10.Context, &regs);
        if (st != NO_ERROR) {
            igfx_record_diag(HwDeviceExtension, 1UL, (ULONG)st);
            goto out_free;
        }
    }

    VideoPortZeroMemory(&info, sizeof(info));
    info.Signature[0] = 'V';
    info.Signature[1] = 'B';
    info.Signature[2] = 'E';
    info.Signature[3] = '2';

    if (!igfx_rm_write(ext, bufSeg, bufOff, &info, sizeof(info))) {
        igfx_record_diag(HwDeviceExtension, 2UL, 0xFFFFFFFFUL);
        goto out_free;
    }

    VideoPortZeroMemory(&regs, sizeof(regs));
    regs.Eax = 0x4F00UL;
    regs.SegEs = bufSeg;
    regs.Edi = bufOff;
    {
        VP_STATUS st = ext->Int10.Int10CallBios(ext->Int10.Context, &regs);
        if (st != NO_ERROR || (regs.Eax & 0xFFFFUL) != 0x004FUL) {
            igfx_record_diag(HwDeviceExtension, 2UL,
                             (st != NO_ERROR) ? (ULONG)st : (regs.Eax & 0xFFFFUL));
            goto out_free;
        }
    }

    if (!igfx_rm_read(ext, bufSeg, bufOff, &info, sizeof(info))) {
        igfx_record_diag(HwDeviceExtension, 3UL, 0xFFFFFFFFUL);
        goto out_free;
    }
#else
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
#endif
    if (info.Signature[0] != 'V' || info.Signature[1] != 'E' ||
        info.Signature[2] != 'S' || info.Signature[3] != 'A') {
        igfx_record_diag(HwDeviceExtension, 3UL, 1UL);
        goto out_free;
    }
    if (info.Version < 0x0200u || info.VideoModePtr == 0UL) {
        igfx_record_diag(HwDeviceExtension, 3UL, (ULONG)info.Version);
        goto out_free;
    }

    ext->RebiosDetected = igfx_detect_rebios(ext, &info);

    modes_seg = (USHORT)(info.VideoModePtr >> 16);
    modes_off = (USHORT)(info.VideoModePtr & 0xFFFFu);
    modes_lin = ((ULONG)modes_seg << 4) + (ULONG)modes_off;
    if (modes_lin >= 0x100000UL) {
        igfx_record_diag(HwDeviceExtension, 4UL, modes_lin);
        goto out_free;
    }
    mode_read_len = sizeof(mode_list);
    if (mode_read_len > ((0x100000UL - modes_lin) & ~1UL)) {
        mode_read_len = (0x100000UL - modes_lin) & ~1UL;
    }
    if (mode_read_len < sizeof(USHORT)) {
        igfx_record_diag(HwDeviceExtension, 4UL, mode_read_len);
        goto out_free;
    }
    VideoPortZeroMemory(mode_list, sizeof(mode_list));
#ifdef _WIN64
    if (!igfx_rm_read(ext, modes_seg, modes_off, mode_list, mode_read_len)) {
        igfx_record_diag(HwDeviceExtension, 4UL, 0xFFFFFFFFUL);
        goto out_free;
    }
#else
    if (!igfx_vdm_read(modes_lin, mode_list, mode_read_len)) {
        igfx_record_diag(HwDeviceExtension, 4UL, 0xFFFFFFFFUL);
        goto out_free;
    }
#endif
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
#ifdef _WIN64
        if (!igfx_rm_write(ext, bufSeg, (USHORT)(bufOff + 0x200u), &mi, sizeof(mi))) {
            continue;
        }
        VideoPortZeroMemory(&regs, sizeof(regs));
        regs.Eax = 0x4F01UL;
        regs.Ecx = id;
        regs.SegEs = bufSeg;
        regs.Edi = (ULONG)(bufOff + 0x200u);
        if (ext->Int10.Int10CallBios(ext->Int10.Context, &regs) != NO_ERROR ||
            (regs.Eax & 0xFFFFUL) != 0x004FUL) {
            continue;
        }
        if (!igfx_rm_read(ext, bufSeg, (USHORT)(bufOff + 0x200u), &mi, sizeof(mi))) {
            continue;
        }
#else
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
#endif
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
        goto out_free;
    }
    ext->VramBase = fb_phy;
    if (ext->VramSize < max_mem) {
        ext->VramSize = (max_mem + 0xFFFFUL) & ~0xFFFFUL;
    }

    /* Cap the mapped framebuffer window to avoid exhausting Win2k's 32-bit
     * System PTE pool on a 256 MiB BAR, while reserving room for Primary +
     * BackBuffer + Z-buffer + offscreen/texture Direct3D surfaces; keep full
     * VramSize for MTRR. */
#ifdef _WIN64
    need = ((max_mem * 4UL + 0x1000000UL) + 0xFFFFFUL) & ~0xFFFFFUL;
    if (need < 0x1000000UL) {
        need = 0x1000000UL;
    }
    if (need > 0x4000000UL) {
        need = 0x4000000UL;
    }
#else
    need = ((max_mem * 2UL + 0x800000UL) + 0xFFFFFUL) & ~0xFFFFFUL;
    if (need < 0x1000000UL) {
        need = 0x1000000UL;
    }
    if (need > 0x2000000UL) {
        need = 0x2000000UL;
    }
#endif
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
            static const struct { USHORT w, h, bpp; } kVirtModes[] = {
                {  640u, 480u, 16u },
                {  800u, 600u, 16u },
                { 1024u, 768u, 16u },
                {  640u, 480u, 32u },
                {  800u, 600u, 32u },
                { 1024u, 768u, 32u },
            };
            ULONG v;
            ext->Modes[0] = ext->Modes[best_idx];
            ext->ModeCount = 1u;
            ext->NativeMode = ext->Modes[0];
            ext->HasVirtual16 = FALSE;

            for (v = 0; v < (ULONG)(sizeof(kVirtModes) / sizeof(kVirtModes[0])) &&
                        ext->ModeCount < IGFX2K_MAX_MODES; v++) {
                USHORT vw = kVirtModes[v].w;
                USHORT vh = kVirtModes[v].h;
                USHORT vbpp = kVirtModes[v].bpp;
                IGFX2K_MODE *dst;
                if (vw > ext->NativeMode.Width || vh > ext->NativeMode.Height) {
                    continue;
                }
                if (vw == ext->NativeMode.Width && vh == ext->NativeMode.Height &&
                    vbpp == ext->NativeMode.Bpp) {
                    continue;
                }
                dst = &ext->Modes[ext->ModeCount++];
                dst->ModeId = ext->NativeMode.ModeId;
                dst->Width = vw;
                dst->Height = vh;
                dst->Bpp = vbpp;
                dst->Pitch = (USHORT)(vw * (vbpp / 8u));
                dst->PhysBase = ext->NativeMode.PhysBase;
                dst->FrameBytes = (ULONG)dst->Pitch * (ULONG)vh;
                if (vbpp == 16u) {
                    dst->RedSize = 5u;   dst->RedPos = 11u;
                    dst->GreenSize = 6u; dst->GreenPos = 5u;
                    dst->BlueSize = 5u;  dst->BluePos = 0u;
                    ext->HasVirtual16 = TRUE;
                } else {
                    dst->RedSize = 8u;   dst->RedPos = 16u;
                    dst->GreenSize = 8u; dst->GreenPos = 8u;
                    dst->BlueSize = 8u;  dst->BluePos = 0u;
                }
            }
        }
    }
    ext->Probed = TRUE;
    igfx_record_diag(HwDeviceExtension, 100UL, ext->ModeCount);
#ifdef _WIN64
    ok = TRUE;
out_free:
    if (bufAlloc) {
        ext->Int10.Int10FreeBuffer(ext->Int10.Context, bufSeg, bufOff);
    }
    return ok;
#else
    return TRUE;
out_free:
    return FALSE;
#endif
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

#ifndef _WIN64
    /* Win2k SP4 videoprt.sys requires non-zero VdmPhysicalVideoMemoryAddress
     * to initialize the CSRSS VDM used by VideoPortInt10. */
    ConfigInfo->VdmPhysicalVideoMemoryAddress.LowPart = 0x000A0000UL;
    ConfigInfo->VdmPhysicalVideoMemoryAddress.HighPart = 0L;
    ConfigInfo->VdmPhysicalVideoMemoryLength = 0x00020000UL;
#endif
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
        if (!(ext->RebiosDetected && ext->RebiosDirectActive)) {
#ifdef _WIN64
            INT10_BIOS_ARGUMENTS regs;
            VP_STATUS st;
            if (!igfx_ensure_int10(HwDeviceExtension, ext)) {
                sb->Status = ERROR_DEV_NOT_EXIST;
                return TRUE;
            }
            VideoPortZeroMemory(&regs, sizeof(regs));
            regs.Eax = 0x4F02UL;
            regs.Ebx = (ULONG)m->ModeId | 0x4000UL;
            st = ext->Int10.Int10CallBios(ext->Int10.Context, &regs);
#else
            VIDEO_X86_BIOS_ARGUMENTS regs;
            VP_STATUS st;
            VideoPortZeroMemory(&regs, sizeof(regs));
            regs.Eax = 0x4F02UL;
            regs.Ebx = (ULONG)m->ModeId | 0x4000UL;
            st = VideoPortInt10(HwDeviceExtension, &regs);
#endif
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
                if (ext->NativeMode.Width > 0u) {
                    igfx_write_ica_marker(TRUE, ext->NativeMode.Width, ext->NativeMode.Height);
                } else {
                    igfx_write_ica_marker(TRUE, m->Width, m->Height);
                }
            }
        }

        if (ext->EnableMtrrWc && ext->RebiosDetected && !ext->MtrrApplied) {
            ULONG fbMin = (ext->NativeMode.FrameBytes > 0UL) ? ext->NativeMode.FrameBytes : m->FrameBytes;
            if (igfx_rebios_mtrr_set_wc(HwDeviceExtension, ext,
                                        ext->VramBase, ext->VramSize, fbMin)) {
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
        ULONG mapMode = 0UL;
        ULONG off = 0UL;
        ULONG vramUs = 0xFFFFFFFFUL;
        ULONG eax = 0, ebx = 0, ecx = 0, edx = 0;
        ULONG patLo = 0xFFFFFFFFUL, patHi = 0UL;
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
        if (st == NO_ERROR) {
            mapMode = 1UL;
        } else {
            len = ext->MapVramSize;
            inIoSpace = VIDEO_MEMORY_SPACE_MEMORY;
            vmi->VideoRamBase = vm->RequestedVirtualAddress;
            st = VideoPortMapMemory(HwDeviceExtension, pa, &len, &inIoSpace, &vmi->VideoRamBase);
            if (st == NO_ERROR) {
                mapMode = 2UL;
            }
        }
        if (st != NO_ERROR && ext->CurrentMode < ext->ModeCount) {
            ULONG min_len = (ext->Modes[ext->CurrentMode].FrameBytes + 0xFFFFUL) & ~0xFFFFUL;
            if (min_len > 0UL && min_len < ext->MapVramSize) {
                len = min_len;
                inIoSpace = VIDEO_MEMORY_SPACE_MEMORY;
                vmi->VideoRamBase = vm->RequestedVirtualAddress;
                st = VideoPortMapMemory(HwDeviceExtension, pa, &len, &inIoSpace, &vmi->VideoRamBase);
                if (st == NO_ERROR) {
                    mapMode = 3UL;
                }
            }
        }
        if (st != NO_ERROR) {
            igfx_record_diag(HwDeviceExtension, 301UL, (ULONG)st);
            sb->Status = st;
            return TRUE;
        }

        if (ext->CurrentMode < ext->ModeCount && ext->Modes[ext->CurrentMode].PhysBase >= ext->VramBase) {
            ULONG cand = ext->Modes[ext->CurrentMode].PhysBase - ext->VramBase;
            if (cand < len) {
                off = cand;
            }
        }
        vmi->VideoRamLength = len;
        vmi->FrameBufferBase = (PUCHAR)vmi->VideoRamBase + off;
        vmi->FrameBufferLength = len - off;

        igfx_record_dword(HwDeviceExtension, L"DiagVramBase", ext->VramBase);
        igfx_cpuid(1UL, &eax, &ebx, &ecx, &edx);
        if ((edx & (1UL << 16)) != 0UL) {
            igfx_rdmsr(0x277UL, &patLo, &patHi);
        }
        igfx_record_dword(HwDeviceExtension, L"DiagPatLo", patLo);

        if (vmi->FrameBufferLength >= 0x100000UL) {
            vramUs = igfx_measure_vram_us(vmi->FrameBufferBase, 0x100000UL);
            igfx_record_dword(HwDeviceExtension, L"DiagVramUs", vramUs);
        }

        if (ext->RebiosDetected && ext->MtrrApplied &&
            vm->RequestedVirtualAddress == NULL && ext->MmMappedBase == NULL &&
            vramUs > 10000UL && vramUs != 0xFFFFFFFFUL) {
            PVOID mmBase;
            BOOLEAN rescued = FALSE;

            VideoPortUnmapMemory(HwDeviceExtension, vmi->VideoRamBase, NULL);
            mmBase = MmMapIoSpace(pa, len, MmWriteCombined);
            if (mmBase != NULL) {
                PVOID mmFb = (PUCHAR)mmBase + off;
                ULONG vramUs2 = igfx_measure_vram_us(mmFb, 0x100000UL);
                igfx_record_dword(HwDeviceExtension, L"DiagVramUs2", vramUs2);
                if (vramUs2 != 0xFFFFFFFFUL && vramUs2 < 0x80000000UL &&
                    (vramUs2 * 2UL) < vramUs) {
                    vmi->VideoRamBase = mmBase;
                    vmi->FrameBufferBase = mmFb;
                    ext->MmMappedBase = mmBase;
                    ext->MmMappedLen = len;
                    mapMode = 4UL;
                    rescued = TRUE;
                } else {
                    MmUnmapIoSpace(mmBase, len);
                }
            }
            if (!rescued) {
                ULONG remapLen = len;
                inIoSpace = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_P6CACHE;
                vmi->VideoRamBase = vm->RequestedVirtualAddress;
                st = VideoPortMapMemory(HwDeviceExtension, pa, &remapLen, &inIoSpace, &vmi->VideoRamBase);
                if (st == NO_ERROR) {
                    mapMode = 1UL;
                } else {
                    remapLen = len;
                    inIoSpace = VIDEO_MEMORY_SPACE_MEMORY;
                    vmi->VideoRamBase = vm->RequestedVirtualAddress;
                    st = VideoPortMapMemory(HwDeviceExtension, pa, &remapLen, &inIoSpace, &vmi->VideoRamBase);
                    if (st == NO_ERROR) {
                        mapMode = 2UL;
                    }
                }
                if (st != NO_ERROR) {
                    igfx_record_diag(HwDeviceExtension, 302UL, (ULONG)st);
                    sb->Status = st;
                    return TRUE;
                }
                len = remapLen;
                off = 0UL;
                if (ext->CurrentMode < ext->ModeCount && ext->Modes[ext->CurrentMode].PhysBase >= ext->VramBase) {
                    ULONG cand = ext->Modes[ext->CurrentMode].PhysBase - ext->VramBase;
                    if (cand < len) {
                        off = cand;
                    }
                }
                vmi->VideoRamLength = len;
                vmi->FrameBufferBase = (PUCHAR)vmi->VideoRamBase + off;
                vmi->FrameBufferLength = len - off;
            }
        }

        if (vmi->FrameBufferLength >= 0x10000UL) {
            igfx_record_dword(HwDeviceExtension, L"DiagVramReadUs",
                              igfx_measure_vram_read_us(vmi->FrameBufferBase, 0x10000UL));
        }
        igfx_record_dword(HwDeviceExtension, L"DiagMapMode", mapMode);
        igfx_record_diag(HwDeviceExtension, 300UL, len);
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
        if (ext->MmMappedBase && vm->RequestedVirtualAddress == ext->MmMappedBase) {
            MmUnmapIoSpace(ext->MmMappedBase, ext->MmMappedLen);
            ext->MmMappedBase = NULL;
            ext->MmMappedLen = 0UL;
            sb->Status = NO_ERROR;
            return TRUE;
        }
        sb->Status = VideoPortUnmapMemory(HwDeviceExtension, vm->RequestedVirtualAddress, NULL);
        return TRUE;
    }

    case IOCTL_VIDEO_SHARE_VIDEO_MEMORY: {
        PVIDEO_SHARE_MEMORY shareMem;
        PVIDEO_SHARE_MEMORY_INFORMATION shareInfo;
        PHYSICAL_ADDRESS pa;
        ULONG len;
        ULONG inIoSpace;
        PVOID va;
        VP_STATUS st;

        if (!igfx_ensure_probed(HwDeviceExtension, ext)) {
            sb->Status = ERROR_DEV_NOT_EXIST;
            return TRUE;
        }
        if (Vrp->InputBufferLength < sizeof(VIDEO_SHARE_MEMORY) ||
            Vrp->OutputBufferLength < sizeof(VIDEO_SHARE_MEMORY_INFORMATION)) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        shareMem = (PVIDEO_SHARE_MEMORY)Vrp->InputBuffer;
        shareInfo = (PVIDEO_SHARE_MEMORY_INFORMATION)Vrp->OutputBuffer;

        if (shareMem->ViewSize == 0UL ||
            shareMem->ViewOffset >= ext->MapVramSize ||
            shareMem->ViewSize > ext->MapVramSize - shareMem->ViewOffset) {
            sb->Status = ERROR_INVALID_PARAMETER;
            return TRUE;
        }

        {
            PVOID mapProc = (shareMem->ProcessHandle != NULL)
                            ? (PVOID)shareMem->ProcessHandle
                            : (PVOID)(ULONG_PTR)-1;
            pa.QuadPart = (LONGLONG)ext->VramBase + (LONGLONG)shareMem->ViewOffset;
            len = shareMem->ViewSize;
            va = mapProc;
            inIoSpace = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_USER_MODE |
                        VIDEO_MEMORY_SPACE_P6CACHE;
            st = VideoPortMapMemory(HwDeviceExtension, pa, &len, &inIoSpace, &va);
            if (st != NO_ERROR) {
                len = shareMem->ViewSize;
                va = mapProc;
                inIoSpace = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_USER_MODE;
                st = VideoPortMapMemory(HwDeviceExtension, pa, &len, &inIoSpace, &va);
            }
        }
        if (st != NO_ERROR) {
            sb->Status = st;
            return TRUE;
        }

        shareInfo->SharedViewOffset = shareMem->ViewOffset;
        shareInfo->SharedViewSize = len;
        shareInfo->VirtualAddress = va;
        sb->Information = sizeof(VIDEO_SHARE_MEMORY_INFORMATION);
        sb->Status = NO_ERROR;
        return TRUE;
    }

    case IOCTL_VIDEO_UNSHARE_VIDEO_MEMORY: {
        PVIDEO_SHARE_MEMORY shareMem;
        if (Vrp->InputBufferLength < sizeof(VIDEO_SHARE_MEMORY)) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        shareMem = (PVIDEO_SHARE_MEMORY)Vrp->InputBuffer;
        sb->Status = VideoPortUnmapMemory(HwDeviceExtension,
                                          shareMem->RequestedVirtualAddress,
                                          shareMem->ProcessHandle);
        return TRUE;
    }

    case IOCTL_IGFX_RECORD_SHADOW: {
        if (Vrp->InputBufferLength >= sizeof(ULONG) && Vrp->InputBuffer) {
            igfx_record_dword(HwDeviceExtension, L"DiagShadow", *(const ULONG *)Vrp->InputBuffer);
            sb->Status = NO_ERROR;
        } else {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
        }
        return TRUE;
    }

    case IOCTL_IGFX_RECORD_SYNC: {
        if (Vrp->InputBufferLength >= sizeof(ULONG) && Vrp->InputBuffer) {
            igfx_record_dword(HwDeviceExtension, L"DiagSync", *(const ULONG *)Vrp->InputBuffer);
            sb->Status = NO_ERROR;
        } else {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
        }
        return TRUE;
    }

    case IOCTL_IGFX_QUERY_NATIVE_MODE: {
        IGFX_NATIVE_MODE_INFO *info;
        if (Vrp->OutputBufferLength < sizeof(IGFX_NATIVE_MODE_INFO) || !Vrp->OutputBuffer) {
            sb->Status = ERROR_INSUFFICIENT_BUFFER;
            return TRUE;
        }
        info = (IGFX_NATIVE_MODE_INFO *)Vrp->OutputBuffer;
        VideoPortZeroMemory(info, sizeof(*info));
        if (ext->RebiosDetected && ext->NativeMode.Width > 0u) {
            info->Width = ext->NativeMode.Width;
            info->Height = ext->NativeMode.Height;
            info->Pitch = ext->NativeMode.Pitch;
            info->Bpp = ext->NativeMode.Bpp;
            info->FrameBytes = ext->NativeMode.FrameBytes;
            info->IsVirtual = (ext->CurrentMode != 0UL) ? 1UL : 0UL;
            info->HasVirtual16 = ext->HasVirtual16 ? 1UL : 0UL;
        }
        sb->Information = sizeof(IGFX_NATIVE_MODE_INFO);
        sb->Status = NO_ERROR;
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
#ifdef _WIN64
        INT10_BIOS_ARGUMENTS regs;
#else
        VIDEO_X86_BIOS_ARGUMENTS regs;
#endif
        if (ext->RebiosDetected) {
            ext->RebiosDirectActive = FALSE;
            igfx_write_ica_marker(FALSE, 0, 0);
        }
        VideoPortZeroMemory(&regs, sizeof(regs));
        regs.Eax = 0x0003UL;
#ifdef _WIN64
        if (igfx_ensure_int10(HwDeviceExtension, ext)) {
            ext->Int10.Int10CallBios(ext->Int10.Context, &regs);
        }
#else
        VideoPortInt10(HwDeviceExtension, &regs);
#endif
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
#ifdef _WIN64
    hwInit.HwInitDataSize = sizeof(VIDEO_HW_INITIALIZATION_DATA);
#else
    /* Exact Windows 2000 SP4 size (before HwLegacyResourceList added in late DDK/XP) */
    hwInit.HwInitDataSize = FIELD_OFFSET(VIDEO_HW_INITIALIZATION_DATA, HwLegacyResourceList);
#endif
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
