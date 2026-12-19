/*
 * intelpmt98.c - Windows 98 / 98SE WDM Driver for Intel Platform Monitoring Technology
 * Hardware: PCI\VEN_8086&DEV_467D (rev 01, BAR0 @ 0x72210000, 32KB)
 * Reference: Linux drivers/platform/x86/intel/vsec.c & pmt/telemetry.c
 */

#include "../../common/win98_wdm.h"

#define IOCTL_PMT_READ_MMIO CTL_CODE(FILE_DEVICE_UNKNOWN, 0x840, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_PMT_INFO      CTL_CODE(FILE_DEVICE_UNKNOWN, 0x841, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _PMT_INFO {
    ULONG MmioLength;
    ULONG FirstHeader;
    ULONG Guid;
    ULONG BaseOffset;
} PMT_INFO, *PPMT_INFO;

typedef struct _PMT_READ_REQ {
    ULONG Offset;
    ULONG CountDwords;
    ULONG Values[16];
} PMT_READ_REQ, *PPMT_READ_REQ;

typedef struct _PMT_DEV_EXT {
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Pdo;
    PDEVICE_OBJECT LowerDevice;
    PVOID          MmioBase;
    ULONG          MmioLength;
    KMUTEX         Lock;
    BOOLEAN        Started;
    BOOLEAN        Removed;
    BOOLEAN        RemoveRefReleased;
    LONG           IoCount;
    KEVENT         RemoveEvent;
    UNICODE_STRING SymLink;
} PMT_DEV_EXT, *PPMT_DEV_EXT;

/* ---- Intel HWP Autonomous Turbo & CPU Clock/Thermal Telemetry ----------- */

#ifdef WIN2K
#ifndef _WIN64
__declspec(dllimport) KAFFINITY NTAPI KeQueryActiveProcessors(VOID);
__declspec(dllimport) VOID NTAPI KeSetSystemAffinityThread(KAFFINITY Affinity);
__declspec(dllimport) VOID NTAPI KeRevertToUserAffinityThread(VOID);
#define PMT_MAX_CPUS 32u
#else
#define PMT_MAX_CPUS 64u
#endif
#endif

#define MSR_IA32_MPERF             0x000000E7UL
#define MSR_IA32_APERF             0x000000E8UL
#define MSR_IA32_PERF_STATUS       0x00000198UL
#define MSR_IA32_PERF_CTL          0x00000199UL
#define MSR_IA32_CLOCK_MODULATION  0x0000019AUL
#define MSR_IA32_THERM_STATUS      0x0000019CUL
#define MSR_IA32_MISC_ENABLE       0x000001A0UL
#define MSR_IA32_ENERGY_PERF_BIAS  0x000001B0UL
#define MSR_IA32_PM_ENABLE         0x00000770UL
#define MSR_IA32_HWP_CAPABILITIES  0x00000771UL
#define MSR_IA32_HWP_REQUEST       0x00000774UL

static __inline VOID pmt_cpuid(ULONG leaf, ULONG *eax, ULONG *ebx, ULONG *ecx, ULONG *edx) {
    ULONG a, b, c, d;
    __asm__ __volatile__("cpuid"
        : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
        : "a"(leaf), "c"(0));
    if (eax) *eax = a;
    if (ebx) *ebx = b;
    if (ecx) *ecx = c;
    if (edx) *edx = d;
}

static __inline VOID pmt_rdmsr(ULONG msr, ULONG *lo, ULONG *hi) {
    ULONG l, h;
    __asm__ __volatile__("rdmsr" : "=a"(l), "=d"(h) : "c"(msr));
    if (lo) *lo = l;
    if (hi) *hi = h;
}

static __inline VOID pmt_wrmsr(ULONG msr, ULONG lo, ULONG hi) {
    __asm__ __volatile__("wrmsr" : : "c"(msr), "a"(lo), "d"(hi) : "memory");
}

static __inline ULONGLONG pmt_rdtsc(VOID) {
    ULONG lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((ULONGLONG)hi << 32) | (ULONGLONG)lo;
}

static __inline VOID pmt_reg_dword(PCWSTR name, ULONG val) {
#ifdef WIN2K
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"ipmt2k", (PWSTR)name,
                          REG_DWORD, &val, sizeof(val));
#else
    UNREFERENCED_PARAMETER(name);
    UNREFERENCED_PARAMETER(val);
#endif
}

static ULONG pmt_measure_mhz(ULONG hasAperf, ULONG hasEist, ULONG *outTscMHz, ULONG *outPerfSts) {
    ULONGLONG t0, t1, tsc_per_ms, target;
    ULONGLONG a0 = 0ULL, m0 = 0ULL, a1 = 0ULL, m1 = 0ULL;
    ULONGLONG dAperf, dMperf;
    ULONG lo = 0UL, hi = 0UL, tscMHz = 0UL, iters;
    volatile ULONG acc = 0UL;

    t0 = pmt_rdtsc();
    w98_udelay(1000u);
    t1 = pmt_rdtsc();
    tsc_per_ms = (t1 >= t0) ? (t1 - t0) : 0ULL;
    if (tsc_per_ms > 0xFFFFFFFFULL) {
        tscMHz = 0xFFFFFFFFUL / 1000UL;
    } else {
        tscMHz = (ULONG)tsc_per_ms / 1000UL;
    }
    if (outTscMHz) *outTscMHz = tscMHz;
    if (outPerfSts) *outPerfSts = 0UL;

    target = tsc_per_ms * 5ULL;
    if (hasAperf) {
        pmt_rdmsr(MSR_IA32_APERF, &lo, &hi);
        a0 = ((ULONGLONG)hi << 32) | (ULONGLONG)lo;
        pmt_rdmsr(MSR_IA32_MPERF, &lo, &hi);
        m0 = ((ULONGLONG)hi << 32) | (ULONGLONG)lo;
    }

    t0 = pmt_rdtsc();
    for (iters = 0UL; iters < 200000000UL; iters++) {
        acc = acc * 1664525UL + 1013904223UL;
        if (target != 0ULL && (iters & 0x3FFUL) == 0UL) {
            t1 = pmt_rdtsc();
            if (t1 >= t0 && (t1 - t0) >= target) {
                break;
            }
        }
    }
    (void)acc;

    if (hasEist) {
        pmt_rdmsr(MSR_IA32_PERF_STATUS, &lo, &hi);
        if (outPerfSts) *outPerfSts = lo;
    }
    if (!hasAperf) {
        return 0UL;
    }

    pmt_rdmsr(MSR_IA32_APERF, &lo, &hi);
    a1 = ((ULONGLONG)hi << 32) | (ULONGLONG)lo;
    pmt_rdmsr(MSR_IA32_MPERF, &lo, &hi);
    m1 = ((ULONGLONG)hi << 32) | (ULONGLONG)lo;

    dAperf = (a1 >= a0) ? (a1 - a0) : 0ULL;
    dMperf = (m1 >= m0) ? (m1 - m0) : 0ULL;
    while (dAperf > 0x7FFFFULL || dMperf > 0x7FFFFULL) {
        dAperf >>= 1;
        dMperf >>= 1;
    }
    if (dMperf == 0ULL || tscMHz == 0UL) {
        return 0UL;
    }
    return ((ULONG)dAperf * tscMHz) / (ULONG)dMperf;
}

static VOID pmt_configure_hwp(PPMT_DEV_EXT ext) {
    ULONG eax = 0UL, ebx = 0UL, ecx = 0UL, edx = 0UL;
    ULONG maxLeaf;
    ULONG hasEist, hasAcpi, hasHwp, hasHwpEpp, hasAperf, hasEpb;
    ULONG tscMHz = 0UL, tscMHz2 = 0UL;
    ULONG effBefore = 0UL, effAfter = 0UL;
    ULONG perfStsBefore = 0UL, perfStsAfter = 0UL;
    ULONG pmEnBefore = 0UL, pmEnAfter = 0UL;
    ULONG hwpCaps = 0UL, hwpReqBefore = 0UL, hwpReqAfter = 0UL;
    ULONG configuredCpus = 0UL;
    ULONG lo = 0UL, hi = 0UL;

    pmt_cpuid(0UL, &maxLeaf, &ebx, &ecx, &edx);
    if (maxLeaf < 6UL || ebx != 0x756e6547UL || edx != 0x49656e69UL || ecx != 0x6c65746eUL) {
        pmt_reg_dword(L"DiagHwpStatus", 0UL);
        return;
    }

    pmt_cpuid(1UL, &eax, &ebx, &ecx, &edx);
    hasEist = (ecx & (1UL << 7)) ? 1UL : 0UL;
    hasAcpi = (edx & (1UL << 22)) ? 1UL : 0UL;

    pmt_cpuid(6UL, &eax, &ebx, &ecx, &edx);
    hasHwp    = (eax & (1UL << 7)) ? 1UL : 0UL;
    hasHwpEpp = (eax & (1UL << 10)) ? 1UL : 0UL;
    hasAperf  = (ecx & 1UL) ? 1UL : 0UL;
    hasEpb    = (ecx & (1UL << 3)) ? 1UL : 0UL;

#ifdef WIN2K
    KeSetSystemAffinityThread((KAFFINITY)1u);
#endif

    effBefore = pmt_measure_mhz(hasAperf, hasEist, &tscMHz, &perfStsBefore);
    pmt_reg_dword(L"DiagTscMHz", tscMHz);
    pmt_reg_dword(L"DiagEffMHzBefore", effBefore);
    pmt_reg_dword(L"DiagPerfStsBefore", perfStsBefore);

    if (hasEist) {
        pmt_rdmsr(MSR_IA32_PERF_CTL, &lo, &hi);
        pmt_reg_dword(L"DiagPerfCtlBefore", lo);
        pmt_reg_dword(L"DiagPerfCtlHiBefore", hi);
        pmt_rdmsr(MSR_IA32_MISC_ENABLE, &lo, &hi);
        pmt_reg_dword(L"DiagMiscEnLo", lo);
        pmt_reg_dword(L"DiagMiscEnHi", hi);
    }
    if (hasAcpi) {
        pmt_rdmsr(MSR_IA32_CLOCK_MODULATION, &lo, &hi);
        pmt_reg_dword(L"DiagClkModBefore", lo);
        pmt_rdmsr(MSR_IA32_THERM_STATUS, &lo, &hi);
        pmt_reg_dword(L"DiagThermSts", lo);
    }
    if (hasHwp) {
        pmt_rdmsr(MSR_IA32_PM_ENABLE, &pmEnBefore, &hi);
        pmt_reg_dword(L"DiagPmEnBefore", pmEnBefore);
    }

    if (!hasHwp || W98ReadDriverFlag(ext->Pdo, L"DisableHwp")) {
        pmt_reg_dword(L"DiagHwpStatus", hasHwp ? 2UL : 0UL);
#ifdef WIN2K
        KeRevertToUserAffinityThread();
#endif
        return;
    }

    if ((pmEnBefore & 1UL) == 0UL) {
        pmt_wrmsr(MSR_IA32_PM_ENABLE, 1UL, 0UL);
    }
    pmt_rdmsr(MSR_IA32_PM_ENABLE, &pmEnAfter, &hi);
    pmt_reg_dword(L"DiagPmEnAfter", pmEnAfter);
    if ((pmEnAfter & 1UL) == 0UL) {
        pmt_reg_dword(L"DiagHwpStatus", 0xE0000001UL);
#ifdef WIN2K
        KeRevertToUserAffinityThread();
#endif
        return;
    }

#ifdef WIN2K
    {
        KAFFINITY active = KeQueryActiveProcessors();
        ULONG cpu;
        for (cpu = 0UL; cpu < PMT_MAX_CPUS; cpu++) {
            ULONG highest, efficient, lowest, minPerf, reqLo;
            if (!(active & ((KAFFINITY)1ULL << cpu))) {
                continue;
            }
            KeSetSystemAffinityThread((KAFFINITY)1ULL << cpu);
            pmt_rdmsr(MSR_IA32_HWP_CAPABILITIES, &lo, &hi);
            highest   = lo & 0xFFUL;
            efficient = (lo >> 16) & 0xFFUL;
            lowest    = (lo >> 24) & 0xFFUL;
            if (cpu == 0UL) {
                hwpCaps = lo;
                pmt_rdmsr(MSR_IA32_HWP_REQUEST, &hwpReqBefore, &hi);
            }
            if (highest == 0UL) {
                continue;
            }
            if (lowest != 0UL && lowest <= highest) {
                minPerf = lowest;
            } else if (efficient != 0UL && efficient <= highest) {
                minPerf = efficient;
            } else {
                minPerf = 1UL;
            }
            reqLo = (minPerf & 0xFFUL) | ((highest & 0xFFUL) << 8);
            if (hasHwpEpp) {
                reqLo |= (0x20UL << 24);
            }
            pmt_wrmsr(MSR_IA32_HWP_REQUEST, reqLo, 0UL);
            if (hasEpb) {
                pmt_wrmsr(MSR_IA32_ENERGY_PERF_BIAS, 4UL, 0UL);
            }
            if (cpu == 0UL) {
                hwpReqAfter = reqLo;
            }
            configuredCpus++;
        }
        KeSetSystemAffinityThread((KAFFINITY)1u);
    }
#else
    {
        ULONG highest, efficient, lowest, minPerf, reqLo;
        pmt_rdmsr(MSR_IA32_HWP_CAPABILITIES, &lo, &hi);
        hwpCaps   = lo;
        highest   = lo & 0xFFUL;
        efficient = (lo >> 16) & 0xFFUL;
        lowest    = (lo >> 24) & 0xFFUL;
        pmt_rdmsr(MSR_IA32_HWP_REQUEST, &hwpReqBefore, &hi);
        if (highest != 0UL) {
            if (lowest != 0UL && lowest <= highest) {
                minPerf = lowest;
            } else if (efficient != 0UL && efficient <= highest) {
                minPerf = efficient;
            } else {
                minPerf = 1UL;
            }
            reqLo = (minPerf & 0xFFUL) | ((highest & 0xFFUL) << 8);
            if (hasHwpEpp) {
                reqLo |= (0x20UL << 24);
            }
            pmt_wrmsr(MSR_IA32_HWP_REQUEST, reqLo, 0UL);
            if (hasEpb) {
                pmt_wrmsr(MSR_IA32_ENERGY_PERF_BIAS, 4UL, 0UL);
            }
            hwpReqAfter = reqLo;
            configuredCpus = 1UL;
        }
    }
#endif

    w98_mdelay(2u);
    effAfter = pmt_measure_mhz(hasAperf, hasEist, &tscMHz2, &perfStsAfter);

    pmt_reg_dword(L"DiagEffMHzAfter", effAfter);
    pmt_reg_dword(L"DiagPerfStsAfter", perfStsAfter);
    pmt_reg_dword(L"DiagHwpCaps", hwpCaps);
    pmt_reg_dword(L"DiagHwpReqBefore", hwpReqBefore);
    pmt_reg_dword(L"DiagHwpReqAfter", hwpReqAfter);
    pmt_reg_dword(L"DiagCpuCount", configuredCpus);
    pmt_reg_dword(L"DiagHwpStatus", (pmEnBefore & 1UL) ? 3UL : 1UL);

#ifdef WIN2K
    KeRevertToUserAffinityThread();
#endif
}

static BOOLEAN PmtAcquireIo(PPMT_DEV_EXT ext) {
    InterlockedIncrement(&ext->IoCount);
    if (ext->Removed) {
        if (InterlockedDecrement(&ext->IoCount) == 0) {
            KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
        }
        return FALSE;
    }
    return TRUE;
}

static VOID PmtReleaseIo(PPMT_DEV_EXT ext) {
    if (InterlockedDecrement(&ext->IoCount) == 0) {
        KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
    }
}

static NTSTATUS NTAPI PmtCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI PmtDeviceControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PPMT_DEV_EXT ext = (PPMT_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (!PmtAcquireIo(ext)) {
        return W98CompleteIrp(Irp, STATUS_DELETE_PENDING, 0);
    }

    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    if (!ext->Started || ext->Removed || !ext->MmioBase) {
        KeReleaseMutex(&ext->Lock, FALSE);
        PmtReleaseIo(ext);
        return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);
    }

    if (code == IOCTL_PMT_INFO) {
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(PMT_INFO)) {
            PPMT_INFO pi = (PPMT_INFO)Irp->AssociatedIrp.SystemBuffer;
            pi->MmioLength = ext->MmioLength;
            pi->FirstHeader = w98_read32(ext->MmioBase, 0x00);
            pi->Guid = w98_read32(ext->MmioBase, 0x04);
            pi->BaseOffset = w98_read32(ext->MmioBase, 0x08);
            status = STATUS_SUCCESS;
            info = sizeof(PMT_INFO);
        } else status = STATUS_BUFFER_TOO_SMALL;
    } else if (code == IOCTL_PMT_READ_MMIO) {
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(PMT_READ_REQ) &&
            sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(PMT_READ_REQ)) {
            PPMT_READ_REQ req = (PPMT_READ_REQ)Irp->AssociatedIrp.SystemBuffer;
            if (req->CountDwords <= 16u) {
                ULONG n = req->CountDwords;
                ULONG bytes = n * 4u;
                ULONG i;
                if ((req->Offset & 3u) == 0 &&
                    req->Offset <= ext->MmioLength &&
                    bytes <= ext->MmioLength - req->Offset) {
                    for (i = 0; i < n; i++) {
                        req->Values[i] = w98_read32(ext->MmioBase, req->Offset + i * 4u);
                    }
                    status = STATUS_SUCCESS;
                    info = sizeof(PMT_READ_REQ);
                } else {
                    status = STATUS_INVALID_PARAMETER;
                }
            } else {
                status = STATUS_INVALID_PARAMETER;
            }
        } else status = STATUS_BUFFER_TOO_SMALL;
    }
    KeReleaseMutex(&ext->Lock, FALSE);
    PmtReleaseIo(ext);
    return W98CompleteIrp(Irp, status, info);
}

static NTSTATUS PmtStartDevice(PPMT_DEV_EXT ext, PIRP Irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PCM_RESOURCE_LIST resList = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
    NTSTATUS status = W98ForwardIrpSynchronous(ext->LowerDevice, Irp);
    if (!NT_SUCCESS(status)) return status;

    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    if (resList && resList->Count > 0) {
        PCM_PARTIAL_RESOURCE_LIST partial = &resList->List[0].PartialResourceList;
        ULONG i;
        for (i = 0; i < partial->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = &partial->PartialDescriptors[i];
            if (desc->Type == CmResourceTypeMemory && !ext->MmioBase) {
                ext->MmioLength = desc->u.Memory.Length;
                ext->MmioBase = MmMapIoSpace(desc->u.Memory.Start, ext->MmioLength, MmNonCached);
            }
        }
    }
    if (!ext->MmioBase || ext->MmioLength < 12) {
        if (ext->MmioBase) {
            MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
            ext->MmioBase = NULL;
        }
        KeReleaseMutex(&ext->Lock, FALSE);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ext->Started = TRUE;
    KeReleaseMutex(&ext->Lock, FALSE);
    pmt_configure_hwp(ext);
    return STATUS_SUCCESS;
}

static VOID PmtStopResources(PPMT_DEV_EXT ext) {
    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    ext->Started = FALSE;
    if (ext->MmioBase) {
        MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
        ext->MmioBase = NULL;
    }
    ext->MmioLength = 0u;
    KeReleaseMutex(&ext->Lock, FALSE);
}

static NTSTATUS NTAPI PmtPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PPMT_DEV_EXT ext = (PPMT_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        return W98CompleteIrp(Irp, PmtStartDevice(ext, Irp), 0);
    case IRP_MN_STOP_DEVICE:
        PmtStopResources(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case 0x17: /* IRP_MN_SURPRISE_REMOVAL */
        ext->Removed = TRUE;
        PmtStopResources(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case IRP_MN_REMOVE_DEVICE:
        ext->Removed = TRUE;
        PmtStopResources(ext);
        if (!ext->RemoveRefReleased) {
            ext->RemoveRefReleased = TRUE;
            PmtReleaseIo(ext);
        }
        KeWaitForSingleObject(&ext->RemoveEvent, Executive, KernelMode, FALSE, NULL);
        IoDeleteSymbolicLink(&ext->SymLink);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        status = W98PassDownIrp(ext->LowerDevice, Irp);
        IoDetachDevice(ext->LowerDevice);
        IoDeleteDevice(DevObj);
        return status;
    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    default:
        return W98PassDownIrp(ext->LowerDevice, Irp);
    }
}

static NTSTATUS NTAPI PmtPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98DefaultPower(((PPMT_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI PmtSystemControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98PassDownIrp(((PPMT_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI PmtAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo) {
    UNICODE_STRING devName, symLink;
    PDEVICE_OBJECT fdo = NULL;
    PPMT_DEV_EXT ext;
    NTSTATUS status;

    RtlInitUnicodeString(&devName, L"\\Device\\LPPMT0");
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\LPPMT0");
    status = IoCreateDevice(DriverObject, sizeof(PMT_DEV_EXT), &devName,
                            FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
    if (!NT_SUCCESS(status)) return status;

    ext = (PPMT_DEV_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(PMT_DEV_EXT));
    ext->Self = fdo;
    ext->Pdo = Pdo;
    ext->SymLink = symLink;
    ext->IoCount = 1;
    KeInitializeEvent(&ext->RemoveEvent, NotificationEvent, FALSE);
    KeInitializeMutex(&ext->Lock, 0);
    ext->LowerDevice = IoAttachDeviceToDeviceStack(fdo, Pdo);
    if (!ext->LowerDevice) { IoDeleteDevice(fdo); return STATUS_NO_SUCH_DEVICE; }
    IoCreateSymbolicLink(&symLink, &devName);
    fdo->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID NTAPI PmtUnload(PDRIVER_OBJECT DriverObject) { UNREFERENCED_PARAMETER(DriverObject); }

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverExtension->AddDevice = PmtAddDevice;
    DriverObject->DriverUnload = PmtUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = PmtCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = PmtCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = PmtDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = PmtPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = PmtPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = PmtSystemControl;
    return STATUS_SUCCESS;
}
