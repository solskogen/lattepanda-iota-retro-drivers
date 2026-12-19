/*
 * spiint98.c - Windows 98 / 98SE WDM Driver for Intel Alder Lake-N SPI Flash Controller
 * Hardware: PCI\VEN_8086&DEV_54A4 (MMIO BAR0 @ 0x70801000)
 * Reference: Linux drivers/spi/spi-intel.c (Hardware Sequencer read-only safe mode)
 */

#include "../../common/win98_wdm.h"

/* Intel PCH SPI Hardware Sequencer registers - from Linux spi-intel.c */
#define SPI_BFPREG              0x00
#define SPI_HSFSTS_CTL          0x04
#define SPI_FADDR               0x08
#define SPI_DLOCK               0x0C
#define SPI_FDATA(n)            (0x10 + ((n) * 4)) /* FDATA0..FDATA15 (64 bytes) */
#define SPI_FRACC               0x50
#define SPI_FREG(n)             (0x54 + ((n) * 4))
#define SPI_FDOC                0xB4
#define SPI_FDOD                0xB8
#define SPI_FLVALSIG            0x0FF0A55Au

#define HSFSTS_FDONE            (1u << 0)
#define HSFSTS_FCERR            (1u << 1)
#define HSFSTS_AEL              (1u << 2)
#define HSFSTS_SCIP             (1u << 5)
#define HSFSTS_FDV              (1u << 14)
#define HSFSTS_FLOCKDN          (1u << 15)
#define HSFCTL_FGO              (1u << 16)
#define HSFCTL_FCYCLE_READ      (0u << 17)
#define HSFCTL_FDBC_SHIFT       24

#define IOCTL_SPI_READ  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x820, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SPI_INFO  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x821, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _SPI_INFO_RESP {
    ULONG BfpReg;
    ULONG HsfStsCtl;
    ULONG Fracc;
    ULONG FregBios;
} SPI_INFO_RESP, *PSPI_INFO_RESP;

typedef struct _SPI_READ_REQ {
    ULONG Address;
    ULONG Length;    /* up to 64 bytes per hardware sequencer transaction */
    UCHAR Data[64];
} SPI_READ_REQ, *PSPI_READ_REQ;

typedef struct _SPIINT_DEV_EXT {
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT LowerDevice;
    PVOID          MmioBase;
    ULONG          MmioLength;
    ULONG          FlashSize;
    BOOLEAN        FlashDescValid;
    KMUTEX         Lock;
    BOOLEAN        Started;
    BOOLEAN        Removed;
    BOOLEAN        RemoveRefReleased;
    LONG           IoCount;
    KEVENT         RemoveEvent;
    UNICODE_STRING SymLink;
} SPIINT_DEV_EXT, *PSPIINT_DEV_EXT;

static BOOLEAN SpiAcquireIo(PSPIINT_DEV_EXT ext) {
    InterlockedIncrement(&ext->IoCount);
    if (ext->Removed) {
        if (InterlockedDecrement(&ext->IoCount) == 0) {
            KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
        }
        return FALSE;
    }
    return TRUE;
}

static VOID SpiReleaseIo(PSPIINT_DEV_EXT ext) {
    if (InterlockedDecrement(&ext->IoCount) == 0) {
        KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
    }
}

static NTSTATUS SpiHwSeqRead(PSPIINT_DEV_EXT ext, PSPI_READ_REQ req) {
    ULONG len = req->Length;
    ULONG timeout, val, i;

    if (!ext->FlashDescValid || ext->FlashSize == 0u) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (len == 0 || len > 64u || req->Address >= ext->FlashSize || len > ext->FlashSize - req->Address) {
        return STATUS_INVALID_PARAMETER;
    }

    /* Wait until SPI cycle not in progress */
    timeout = 10000;
    while (timeout > 0) {
        if (!(w98_read32(ext->MmioBase, SPI_HSFSTS_CTL) & HSFSTS_SCIP)) {
            break;
        }
        w98_udelay(10);
        timeout--;
    }
    if (timeout == 0) return STATUS_DEVICE_BUSY;

    /* Clear prior status bits (write 1 to clear) */
    w98_write32(ext->MmioBase, SPI_HSFSTS_CTL, HSFSTS_FDONE | HSFSTS_FCERR | HSFSTS_AEL);
    w98_write32(ext->MmioBase, SPI_FADDR, req->Address);

    /* Launch hardware sequencer read of len bytes (FDBC = len - 1) */
    val = HSFCTL_FGO | HSFCTL_FCYCLE_READ | (((len - 1) & 0x3Fu) << HSFCTL_FDBC_SHIFT);
    w98_write32(ext->MmioBase, SPI_HSFSTS_CTL, val);

    timeout = 50000;
    while (timeout > 0) {
        w98_udelay(5);
        val = w98_read32(ext->MmioBase, SPI_HSFSTS_CTL);
        if (val & (HSFSTS_FDONE | HSFSTS_FCERR | HSFSTS_AEL)) {
            break;
        }
        timeout--;
    }

    w98_write32(ext->MmioBase, SPI_HSFSTS_CTL, HSFSTS_FDONE | HSFSTS_FCERR | HSFSTS_AEL);

    if (timeout == 0) return STATUS_IO_TIMEOUT;
    if (val & (HSFSTS_FCERR | HSFSTS_AEL)) return STATUS_ACCESS_DENIED;

    for (i = 0; i < len; i += 4) {
        ULONG d = w98_read32(ext->MmioBase, SPI_FDATA(i / 4));
        ULONG remain = len - i;
        if (remain > 4) remain = 4;
        RtlCopyMemory(&req->Data[i], &d, remain);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI SpiCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI SpiDeviceControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PSPIINT_DEV_EXT ext = (PSPIINT_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (!SpiAcquireIo(ext)) {
        return W98CompleteIrp(Irp, STATUS_DELETE_PENDING, 0);
    }

    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    if (!ext->Started || ext->Removed || !ext->MmioBase) {
        KeReleaseMutex(&ext->Lock, FALSE);
        SpiReleaseIo(ext);
        return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);
    }

    if (code == IOCTL_SPI_INFO) {
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(SPI_INFO_RESP)) {
            PSPI_INFO_RESP r = (PSPI_INFO_RESP)Irp->AssociatedIrp.SystemBuffer;
            r->BfpReg = w98_read32(ext->MmioBase, SPI_BFPREG);
            r->HsfStsCtl = w98_read32(ext->MmioBase, SPI_HSFSTS_CTL);
            r->Fracc = w98_read32(ext->MmioBase, SPI_FRACC);
            r->FregBios = w98_read32(ext->MmioBase, SPI_FREG(1));
            status = STATUS_SUCCESS;
            info = sizeof(SPI_INFO_RESP);
        } else {
            status = STATUS_BUFFER_TOO_SMALL;
        }
    } else if (code == IOCTL_SPI_READ) {
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(SPI_READ_REQ) &&
            sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(SPI_READ_REQ)) {
            status = SpiHwSeqRead(ext, (PSPI_READ_REQ)Irp->AssociatedIrp.SystemBuffer);
            if (NT_SUCCESS(status)) info = sizeof(SPI_READ_REQ);
        } else {
            status = STATUS_BUFFER_TOO_SMALL;
        }
    }
    KeReleaseMutex(&ext->Lock, FALSE);
    SpiReleaseIo(ext);
    return W98CompleteIrp(Irp, status, info);
}

static ULONG SpiDetectFlashSize(PSPIINT_DEV_EXT ext) {
    ULONG flashSize = 0u;
    ULONG i;

    if (ext->MmioLength >= 0xBCu) {
        w98_write32(ext->MmioBase, SPI_FDOC, 0u);
        if (w98_read32(ext->MmioBase, SPI_FDOD) == SPI_FLVALSIG) {
            ULONG flmap0, nc, flcomp;
            w98_write32(ext->MmioBase, SPI_FDOC, 0x0004u);
            flmap0 = w98_read32(ext->MmioBase, SPI_FDOD);
            nc = ((flmap0 >> 8) & 3u) + 1u;
            if (nc > 2u) nc = 2u;

            w98_write32(ext->MmioBase, SPI_FDOC, (1u << 12));
            flcomp = w98_read32(ext->MmioBase, SPI_FDOD);
            for (i = 0u; i < nc; i++) {
                ULONG den = (flcomp >> (i * 4u)) & 0xFu;
                if (den <= 7u) {
                    flashSize += (0x80000u << den);
                }
            }
        }
    }

    if (flashSize == 0u) {
        ULONG maxEnd = 0u;
        for (i = 0u; i <= 5u; i++) {
            ULONG regOff = (i == 0u) ? SPI_BFPREG : SPI_FREG(i - 1u);
            ULONG freg, base, limit, end;
            if (regOff + 4u > ext->MmioLength) continue;
            freg = w98_read32(ext->MmioBase, regOff);
            base = freg & 0x7FFFu;
            limit = (freg >> 16) & 0x7FFFu;
            if (limit >= base) {
                end = (limit + 1u) << 12;
                if (end <= 0x04000000u && end > maxEnd) {
                    maxEnd = end;
                }
            }
        }
        flashSize = maxEnd;
    }

    if (flashSize > 0x04000000u) {
        flashSize = 0x04000000u;
    }
    return flashSize;
}

static NTSTATUS SpiStartDevice(PSPIINT_DEV_EXT ext, PIRP Irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PCM_RESOURCE_LIST resList = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
    NTSTATUS status = W98ForwardIrpSynchronous(ext->LowerDevice, Irp);
    ULONG hsf;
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
    if (!ext->MmioBase || ext->MmioLength < 0x60) {
        if (ext->MmioBase) {
            MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
            ext->MmioBase = NULL;
        }
        KeReleaseMutex(&ext->Lock, FALSE);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    hsf = w98_read32(ext->MmioBase, SPI_HSFSTS_CTL);
    ext->FlashDescValid = (hsf != 0xFFFFFFFFu && (hsf & HSFSTS_FDV) != 0u) ? TRUE : FALSE;
    ext->FlashSize = ext->FlashDescValid ? SpiDetectFlashSize(ext) : 0u;
    ext->Started = TRUE;
    KeReleaseMutex(&ext->Lock, FALSE);
    return STATUS_SUCCESS;
}

static VOID SpiStopResources(PSPIINT_DEV_EXT ext) {
    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    ext->Started = FALSE;
    ext->FlashDescValid = FALSE;
    ext->FlashSize = 0u;
    if (ext->MmioBase) {
        MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
        ext->MmioBase = NULL;
    }
    ext->MmioLength = 0u;
    KeReleaseMutex(&ext->Lock, FALSE);
}

static NTSTATUS NTAPI SpiPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PSPIINT_DEV_EXT ext = (PSPIINT_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        return W98CompleteIrp(Irp, SpiStartDevice(ext, Irp), 0);
    case IRP_MN_STOP_DEVICE:
        SpiStopResources(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case 0x17: /* IRP_MN_SURPRISE_REMOVAL */
        ext->Removed = TRUE;
        SpiStopResources(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case IRP_MN_REMOVE_DEVICE:
        ext->Removed = TRUE;
        SpiStopResources(ext);
        if (!ext->RemoveRefReleased) {
            ext->RemoveRefReleased = TRUE;
            SpiReleaseIo(ext);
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

static NTSTATUS NTAPI SpiPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98DefaultPower(((PSPIINT_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI SpiSystemControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98PassDownIrp(((PSPIINT_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI SpiAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo) {
    UNICODE_STRING devName, symLink;
    PDEVICE_OBJECT fdo = NULL;
    PSPIINT_DEV_EXT ext;
    NTSTATUS status;

    RtlInitUnicodeString(&devName, L"\\Device\\LPSPI0");
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\LPSPI0");
    status = IoCreateDevice(DriverObject, sizeof(SPIINT_DEV_EXT), &devName,
                            FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
    if (!NT_SUCCESS(status)) return status;

    ext = (PSPIINT_DEV_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(SPIINT_DEV_EXT));
    ext->Self = fdo;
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

static VOID NTAPI SpiUnload(PDRIVER_OBJECT DriverObject) { UNREFERENCED_PARAMETER(DriverObject); }

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverExtension->AddDevice = SpiAddDevice;
    DriverObject->DriverUnload = SpiUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = SpiCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = SpiCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = SpiDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = SpiPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = SpiPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = SpiSystemControl;
    return STATUS_SUCCESS;
}
