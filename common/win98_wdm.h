/*
 * win98_wdm.h - Shared Windows 98 / 98SE WDM 1.0 Compatibility Header
 * Target: LattePanda Iota (Intel N150 / Alder Lake-N)
 * Toolchain: i686-w64-mingw32-gcc
 *
 * Ensures strict Windows 98 / 98SE NTKERN.VXD import compatibility:
 *   - Uses ExAllocatePool / ExFreePool (NOT ExFreePoolWithTag, absent in Win98!)
 *   - Uses inline MMIO and x86 port I/O primitives
 *   - Uses IoAllocateIrp + completion routine for IRP_MJ_PNP PCI config R/W
 */

#ifndef _WIN98_WDM_H_
#define _WIN98_WDM_H_

#if !defined(_AMD64_) && !defined(_X86_)
#define _X86_ 1
#endif

#include <wdm.h>

/*
 * Provide i586 atomic Interlocked* helpers directly so drivers do not depend
 * on external ntoskrnl.exe!Interlocked* thunks.
 */
#undef InterlockedIncrement
#undef InterlockedDecrement
#undef InterlockedExchange
#define InterlockedIncrement(p) __extension__ ({ \
    volatile LONG *_w98_p = (volatile LONG *)(p); \
    LONG _w98_v = 1; \
    __asm__ __volatile__("lock; xaddl %0, %1" : "+r"(_w98_v), "+m"(*_w98_p) : : "memory", "cc"); \
    _w98_v + 1; \
})

#define InterlockedDecrement(p) __extension__ ({ \
    volatile LONG *_w98_p = (volatile LONG *)(p); \
    LONG _w98_v = -1; \
    __asm__ __volatile__("lock; xaddl %0, %1" : "+r"(_w98_v), "+m"(*_w98_p) : : "memory", "cc"); \
    _w98_v - 1; \
})

#define InterlockedExchange(p, val) __extension__ ({ \
    volatile LONG *_w98_p = (volatile LONG *)(p); \
    LONG _w98_v = (LONG)(val); \
    __asm__ __volatile__("xchgl %0, %1" : "+r"(_w98_v), "+m"(*_w98_p) : : "memory"); \
    _w98_v; \
})

/* Exported by Windows 98SE NTKERN.VXD (declared in ntddk.h rather than wdm.h in mingw-w64) */
NTSYSAPI PHYSICAL_ADDRESS NTAPI MmGetPhysicalAddress(PVOID BaseAddress);

/* Win98SE WDM 1.0 safe memory allocation (NTKERN.VXD exports ExAllocatePool & ExFreePool) */
static __inline PVOID W98AllocNonPaged(SIZE_T size) {
    PVOID p = ExAllocatePool(NonPagedPool, size);
    if (p) {
        RtlZeroMemory(p, size);
    }
    return p;
}

static __inline PVOID W98AllocPaged(SIZE_T size) {
    PVOID p = ExAllocatePool(PagedPool, size);
    if (p) {
        RtlZeroMemory(p, size);
    }
    return p;
}

/*
 * Read a boolean opt-in flag (any non-zero REG_DWORD / REG_BINARY byte) from the
 * device's driver key (HKLM\System\CurrentControlSet\Services\Class\<class>\<nnnn>).
 * Missing key/value => FALSE, so risky features are OFF unless explicitly enabled.
 * Must be called at PASSIVE_LEVEL with the device's PDO.
 */
static __inline BOOLEAN W98ReadDriverFlag(PDEVICE_OBJECT Pdo, PCWSTR valueName) {
    HANDLE h;
    UNICODE_STRING name;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 16];
    PKEY_VALUE_PARTIAL_INFORMATION kv = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG resultLen = 0;
    BOOLEAN on = FALSE;

    if (!Pdo || !NT_SUCCESS(IoOpenDeviceRegistryKey(Pdo, PLUGPLAY_REGKEY_DRIVER, KEY_READ, &h))) {
        return FALSE;
    }
    RtlInitUnicodeString(&name, valueName);
    if (NT_SUCCESS(ZwQueryValueKey(h, &name, KeyValuePartialInformation, buf, sizeof(buf), &resultLen))) {
        if (kv->Type == REG_SZ) {
            if (kv->DataLength >= sizeof(WCHAR) && kv->Data[1] == 0) {
                WCHAR ch = *(WCHAR *)kv->Data;
                on = (ch == L'1' || ch == L'y' || ch == L'Y' || ch == L't' || ch == L'T');
            } else if (kv->DataLength >= 1) {
                CHAR ch = (CHAR)kv->Data[0];
                on = (ch == '1' || ch == 'y' || ch == 'Y' || ch == 't' || ch == 'T');
            }
        } else {
            ULONG i;
            for (i = 0; i < kv->DataLength && i < sizeof(ULONG); i++) {
                if (kv->Data[i]) on = TRUE;
            }
        }
    }
    ZwClose(h);
    return on;
}

static __inline VOID W98Free(PVOID p) {
    if (p) {
        ExFreePool(p);
    }
}

/* Inline MMIO accessors */
static __inline UCHAR w98_read8(volatile PVOID base, ULONG offset) {
    return *(volatile UCHAR *)((PUCHAR)base + offset);
}

static __inline USHORT w98_read16(volatile PVOID base, ULONG offset) {
    return *(volatile USHORT *)((PUCHAR)base + offset);
}

static __inline ULONG w98_read32(volatile PVOID base, ULONG offset) {
    return *(volatile ULONG *)((PUCHAR)base + offset);
}

static __inline VOID w98_write8(volatile PVOID base, ULONG offset, UCHAR val) {
    *(volatile UCHAR *)((PUCHAR)base + offset) = val;
}

static __inline VOID w98_write16(volatile PVOID base, ULONG offset, USHORT val) {
    *(volatile USHORT *)((PUCHAR)base + offset) = val;
}

static __inline VOID w98_write32(volatile PVOID base, ULONG offset, ULONG val) {
    *(volatile ULONG *)((PUCHAR)base + offset) = val;
}

/* Inline x86 Port I/O accessors */
static __inline UCHAR w98_in8(USHORT port) {
    UCHAR val;
    __asm__ __volatile__("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static __inline USHORT w98_in16(USHORT port) {
    USHORT val;
    __asm__ __volatile__("inw %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static __inline ULONG w98_in32(USHORT port) {
    ULONG val;
    __asm__ __volatile__("inl %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static __inline VOID w98_out8(USHORT port, UCHAR val) {
    __asm__ __volatile__("outb %0, %1" : : "a"(val), "Nd"(port));
}

static __inline VOID w98_out16(USHORT port, USHORT val) {
    __asm__ __volatile__("outw %0, %1" : : "a"(val), "Nd"(port));
}

static __inline VOID w98_out32(USHORT port, ULONG val) {
    __asm__ __volatile__("outl %0, %1" : : "a"(val), "Nd"(port));
}

static __inline VOID w98_mb(VOID) {
#ifdef _WIN64
    __asm__ __volatile__("mfence" : : : "memory");
#else
    __asm__ __volatile__("lock; addl $0, 0(%%esp)" : : : "memory");
#endif
}

static __inline VOID w98_udelay(ULONG us) {
    while (us > 50u) {
        KeStallExecutionProcessor(50u);
        us -= 50u;
    }
    if (us) {
        KeStallExecutionProcessor(us);
    }
}

static __inline VOID w98_mdelay(ULONG ms) {
    ULONG i;
    for (i = 0; i < ms; i++) {
        w98_udelay(1000u);
    }
}

/* Standard WDM PnP synchronous IRP forwarder */
static NTSTATUS NTAPI W98SyncCompletion(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp,
    PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static __inline NTSTATUS W98ForwardIrpSynchronous(
    PDEVICE_OBJECT LowerDevice,
    PIRP Irp)
{
    KEVENT event;
    NTSTATUS status;

    KeInitializeEvent(&event, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, W98SyncCompletion, &event, TRUE, TRUE, TRUE);
    status = IoCallDriver(LowerDevice, Irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        status = Irp->IoStatus.Status;
    }
    return status;
}

static __inline NTSTATUS W98CompleteIrp(PIRP Irp, NTSTATUS Status, ULONG_PTR Info) {
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static __inline NTSTATUS W98PassDownIrp(PDEVICE_OBJECT LowerDevice, PIRP Irp) {
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(LowerDevice, Irp);
}

/*
 * WDM 1.0 PCI Configuration Space Read/Write via IRP_MN_READ_CONFIG / IRP_MN_WRITE_CONFIG.
 * Uses IoAllocateIrp (NOT IoBuildSynchronousFsdRequest, which is invalid for IRP_MJ_PNP).
 */
static __inline NTSTATUS W98PciConfigRW(
    PDEVICE_OBJECT LowerDevice,
    UCHAR MinorFunction,
    PVOID Buffer,
    ULONG Offset,
    ULONG Length)
{
    PIRP irp;
    PIO_STACK_LOCATION irpSp;
    KEVENT event;
    NTSTATUS status;

    if (!LowerDevice) {
        return STATUS_INVALID_PARAMETER;
    }

    irp = IoAllocateIrp(LowerDevice->StackSize, FALSE);
    if (!irp) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    KeInitializeEvent(&event, NotificationEvent, FALSE);
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    irp->IoStatus.Information = 0;

    irpSp = IoGetNextIrpStackLocation(irp);
    irpSp->MajorFunction = IRP_MJ_PNP;
    irpSp->MinorFunction = MinorFunction;
    irpSp->Parameters.ReadWriteConfig.WhichSpace = PCI_WHICHSPACE_CONFIG;
    irpSp->Parameters.ReadWriteConfig.Buffer = Buffer;
    irpSp->Parameters.ReadWriteConfig.Offset = Offset;
    irpSp->Parameters.ReadWriteConfig.Length = Length;

    IoSetCompletionRoutine(irp, W98SyncCompletion, &event, TRUE, TRUE, TRUE);
    status = IoCallDriver(LowerDevice, irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        status = irp->IoStatus.Status;
    }

    IoFreeIrp(irp);
    return status;
}

static __inline NTSTATUS W98ReadPciConfig(
    PDEVICE_OBJECT LowerDevice,
    PVOID Buffer,
    ULONG Offset,
    ULONG Length)
{
    return W98PciConfigRW(LowerDevice, IRP_MN_READ_CONFIG, Buffer, Offset, Length);
}

static __inline NTSTATUS W98WritePciConfig(
    PDEVICE_OBJECT LowerDevice,
    PVOID Buffer,
    ULONG Offset,
    ULONG Length)
{
    return W98PciConfigRW(LowerDevice, IRP_MN_WRITE_CONFIG, Buffer, Offset, Length);
}

/* Enable PCI Memory Space + Bus Master, unmask INTx, and disable MSI/MSI-X for Win98 legacy IRQ */
static __inline VOID W98PciEnableAndDisableMsi(PDEVICE_OBJECT LowerDevice) {
    USHORT cmd = 0, status = 0;
    UCHAR cap = 0;
    ULONG hops = 0;

    if (!LowerDevice) {
        return;
    }

    if (NT_SUCCESS(W98ReadPciConfig(LowerDevice, &cmd, 0x04, sizeof(cmd)))) {
        USHORT want = (USHORT)((cmd | 0x0006u) & (USHORT)~0x0400u);
        if (want != cmd) {
            W98WritePciConfig(LowerDevice, &want, 0x04, sizeof(want));
        }
    }

    if (!NT_SUCCESS(W98ReadPciConfig(LowerDevice, &status, 0x06, sizeof(status))) ||
        !(status & 0x0010u)) {
        return;
    }

    if (!NT_SUCCESS(W98ReadPciConfig(LowerDevice, &cap, 0x34, sizeof(cap)))) {
        return;
    }
    cap &= 0xFCu;

    while (cap >= 0x40u && hops++ < 48u) {
        UCHAR hdr[2] = { 0, 0 };
        if (!NT_SUCCESS(W98ReadPciConfig(LowerDevice, hdr, cap, sizeof(hdr)))) {
            break;
        }
        if (hdr[0] == 0x05u) {
            USHORT mctl = 0;
            if (NT_SUCCESS(W98ReadPciConfig(LowerDevice, &mctl, cap + 2u, sizeof(mctl))) &&
                (mctl & 0x0001u)) {
                mctl &= (USHORT)~0x0001u;
                W98WritePciConfig(LowerDevice, &mctl, cap + 2u, sizeof(mctl));
            }
        } else if (hdr[0] == 0x11u) {
            USHORT mxctl = 0;
            if (NT_SUCCESS(W98ReadPciConfig(LowerDevice, &mxctl, cap + 2u, sizeof(mxctl))) &&
                (mxctl & 0x8000u)) {
                mxctl &= (USHORT)~0x8000u;
                W98WritePciConfig(LowerDevice, &mxctl, cap + 2u, sizeof(mxctl));
            }
        }
        if (hdr[1] == 0u || (hdr[1] & 0xFCu) == cap) {
            break;
        }
        cap = (UCHAR)(hdr[1] & 0xFCu);
    }
}

/* Standard WDM Power pass-through for Win98 */
static __inline NTSTATUS W98DefaultPower(PDEVICE_OBJECT LowerDevice, PIRP Irp) {
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(LowerDevice, Irp);
}

#endif /* _WIN98_WDM_H_ */
