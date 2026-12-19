/*
 * mei98.c - Windows 98 / 98SE WDM Driver for Intel Alder Lake-N HECI / MEI
 * Hardware: PCI\VEN_8086&DEV_54E0 (MMIO BAR0 @ 0x72222000)
 * Reference: Linux drivers/misc/mei/hw-me.c & hw-me-regs.h
 */

#include "../../common/win98_wdm.h"

/* Intel MEI / HECI MMIO registers - from Linux drivers/misc/mei/hw-me-regs.h */
#define MEI_H_CB_WW         0x00    /* Host Circular Buffer Write Window */
#define MEI_H_CSR           0x04    /* Host Control Status Register */
#define MEI_ME_CB_RW        0x08    /* ME Circular Buffer Read Window */
#define MEI_ME_CSR_HA       0x0C    /* ME Control Status Register (Host Access) */
#define MEI_H_D0I3C         0x800   /* D0i3 Control */

#define H_IE                (1u << 0)
#define H_IS                (1u << 1)
#define H_IG                (1u << 2)
#define H_RDY               (1u << 3)
#define H_RST               (1u << 4)
#define H_CBD_SHIFT         24
#define H_CBWP_SHIFT        16
#define H_CBRP_SHIFT        8

#define ME_RDY_HRA          (1u << 3)
#define ME_RST_HRA          (1u << 4)
#define ME_CBRP_SHIFT       8
#define ME_CBWP_SHIFT       16
#define ME_CBD_SHIFT        24

#define IOCTL_MEI_STATUS    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x830, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MEI_SEND      CTL_CODE(FILE_DEVICE_UNKNOWN, 0x831, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MEI_RECV      CTL_CODE(FILE_DEVICE_UNKNOWN, 0x832, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _MEI_STATUS_INFO {
    ULONG HostCsr;
    ULONG MeCsr;
    ULONG Hfs1;
    ULONG Ready;
} MEI_STATUS_INFO, *PMEI_STATUS_INFO;

typedef struct _MEI_MSG_BUF {
    ULONG Header;
    ULONG DataLen;
    UCHAR Data[256];
} MEI_MSG_BUF, *PMEI_MSG_BUF;

typedef struct _MEI_DEV_EXT {
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Pdo;
    PDEVICE_OBJECT LowerDevice;
    PVOID          MmioBase;
    ULONG          MmioLength;
    ULONG          HostBufDepth;
    KMUTEX         Lock;
    BOOLEAN        AllowSend;
    BOOLEAN        MeReady;
    BOOLEAN        Started;
    BOOLEAN        Removed;
    BOOLEAN        RemoveRefReleased;
    LONG           IoCount;
    KEVENT         RemoveEvent;
    UNICODE_STRING SymLink;
} MEI_DEV_EXT, *PMEI_DEV_EXT;

static BOOLEAN MeiAcquireIo(PMEI_DEV_EXT ext) {
    InterlockedIncrement(&ext->IoCount);
    if (ext->Removed) {
        if (InterlockedDecrement(&ext->IoCount) == 0) {
            KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
        }
        return FALSE;
    }
    return TRUE;
}

static VOID MeiReleaseIo(PMEI_DEV_EXT ext) {
    if (InterlockedDecrement(&ext->IoCount) == 0) {
        KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
    }
}

static NTSTATUS MeiHwReset(PMEI_DEV_EXT ext) {
    ULONG hcsr, mecsr, timeout;

    /* Exit D0i3 cleanly while honoring CIP (bit 0) handshake */
    if (ext->MmioLength >= MEI_H_D0I3C + 4u) {
        ULONG d0i3 = w98_read32(ext->MmioBase, MEI_H_D0I3C);
        if (d0i3 != 0xFFFFFFFFu) {
            timeout = 50;
            while ((d0i3 & 0x01u) && timeout-- > 0) {
                w98_mdelay(1);
                d0i3 = w98_read32(ext->MmioBase, MEI_H_D0I3C);
                if (d0i3 == 0xFFFFFFFFu)
                    break;
            }
            if (d0i3 != 0xFFFFFFFFu && (d0i3 & 0x04u)) {
                w98_write32(ext->MmioBase, MEI_H_D0I3C, d0i3 & ~0x04u);
                timeout = 50;
                while (timeout-- > 0) {
                    w98_mdelay(1);
                    d0i3 = w98_read32(ext->MmioBase, MEI_H_D0I3C);
                    if (d0i3 == 0xFFFFFFFFu || !(d0i3 & 0x01u))
                        break;
                }
            }
        }
    }

    /* Assert host reset & interrupt generate; W1C H_IS */
    hcsr = w98_read32(ext->MmioBase, MEI_H_CSR);
    hcsr |= H_RST | H_IG | H_IS;
    hcsr &= ~(H_RDY | H_IE);
    w98_write32(ext->MmioBase, MEI_H_CSR, hcsr);

    /* Wait for ME to acknowledge reset (ME_RST_HRA or ME_RDY_HRA cleared), max 50ms */
    timeout = 50;
    while (timeout > 0) {
        mecsr = w98_read32(ext->MmioBase, MEI_ME_CSR_HA);
        if (!(mecsr & ME_RDY_HRA) || (mecsr & ME_RST_HRA)) {
            break;
        }
        w98_mdelay(1);
        timeout--;
    }

    /* Release reset, assert H_RDY + H_IG, W1C H_IS */
    hcsr = w98_read32(ext->MmioBase, MEI_H_CSR);
    hcsr &= ~(H_RST | H_IE);
    hcsr |= H_RDY | H_IG | H_IS;
    w98_write32(ext->MmioBase, MEI_H_CSR, hcsr);

    timeout = 500;
    ext->MeReady = FALSE;
    while (timeout > 0) {
        mecsr = w98_read32(ext->MmioBase, MEI_ME_CSR_HA);
        if ((mecsr & ME_RDY_HRA) && !(mecsr & ME_RST_HRA)) {
            ext->MeReady = TRUE;
            break;
        }
        w98_mdelay(1);
        timeout--;
    }
    hcsr = w98_read32(ext->MmioBase, MEI_H_CSR);
    if (hcsr != 0xFFFFFFFFu) {
        if (hcsr & H_IS) {
            w98_write32(ext->MmioBase, MEI_H_CSR, (hcsr & ~(H_IG | H_IE)) | H_IS);
        }
        ext->HostBufDepth = (hcsr >> H_CBD_SHIFT) & 0xFF;
    } else {
        ext->HostBufDepth = 0;
    }
    return ext->MeReady ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

static NTSTATUS MeiSendMsg(PMEI_DEV_EXT ext, PMEI_MSG_BUF msg) {
    ULONG dwords, i, hcsr, hrp, hwp, filled, freeSlots;
    if (!ext->AllowSend) return STATUS_ACCESS_DENIED;
    if (!ext->MeReady) return STATUS_DEVICE_NOT_READY;
    if (msg->DataLen > sizeof(msg->Data)) return STATUS_INVALID_PARAMETER;
    if ((((msg->Header >> 16) & 0x1FFu) != msg->DataLen) || ((msg->Header & 0x80000000u) == 0u)) {
        return STATUS_INVALID_PARAMETER;
    }

    hcsr = w98_read32(ext->MmioBase, MEI_H_CSR);
    if (!(hcsr & H_RDY)) return STATUS_DEVICE_NOT_READY;
    ext->HostBufDepth = (hcsr >> H_CBD_SHIFT) & 0xFF;

    dwords = (msg->DataLen + 3) / 4;
    if (dwords + 1 > ext->HostBufDepth) return STATUS_INSUFFICIENT_RESOURCES;

    hrp = (hcsr >> H_CBRP_SHIFT) & 0xFF;
    hwp = (hcsr >> H_CBWP_SHIFT) & 0xFF;
    filled = (hwp - hrp) & 0xFF;
    freeSlots = (filled <= ext->HostBufDepth) ? (ext->HostBufDepth - filled) : 0;
    if (dwords + 1 > freeSlots) return STATUS_DEVICE_BUSY;

    w98_write32(ext->MmioBase, MEI_H_CB_WW, msg->Header);
    for (i = 0; i < dwords; i++) {
        ULONG dw = 0;
        ULONG rem = msg->DataLen - i * 4;
        if (rem > 4) rem = 4;
        RtlCopyMemory(&dw, &msg->Data[i * 4], rem);
        w98_write32(ext->MmioBase, MEI_H_CB_WW, dw);
    }

    hcsr = (w98_read32(ext->MmioBase, MEI_H_CSR) & ~H_IS) | H_IG;
    w98_write32(ext->MmioBase, MEI_H_CSR, hcsr);
    return STATUS_SUCCESS;
}

static NTSTATUS MeiRecvMsg(PMEI_DEV_EXT ext, PMEI_MSG_BUF msg) {
    ULONG mecsr, rp, wp, avail, dwords, totalDwords, i, len, hdrLen, hcsr;
    RtlZeroMemory(msg, sizeof(*msg));
    if (!ext->MeReady) return STATUS_DEVICE_NOT_READY;

    hcsr = w98_read32(ext->MmioBase, MEI_H_CSR);
    if (!(hcsr & H_RDY)) {
        ext->MeReady = FALSE;
        return STATUS_DEVICE_NOT_READY;
    }

    mecsr = w98_read32(ext->MmioBase, MEI_ME_CSR_HA);
    if (!(mecsr & ME_RDY_HRA)) {
        ext->MeReady = FALSE;
        return STATUS_DEVICE_NOT_READY;
    }

    rp = (mecsr >> ME_CBRP_SHIFT) & 0xFF;
    wp = (mecsr >> ME_CBWP_SHIFT) & 0xFF;
    avail = (wp - rp) & 0xFF;
    if (avail == 0) return STATUS_NO_MORE_ENTRIES;

    msg->Header = w98_read32(ext->MmioBase, MEI_ME_CB_RW);
    hdrLen = (msg->Header >> 16) & 0x1FF;
    totalDwords = (hdrLen + 3) / 4;

    if (hdrLen > sizeof(msg->Data) || totalDwords + 1 > avail) {
        ULONG drain = avail - 1;
        if (totalDwords < drain) drain = totalDwords;
        for (i = 0; i < drain; i++) {
            (VOID)w98_read32(ext->MmioBase, MEI_ME_CB_RW);
        }
        hcsr = w98_read32(ext->MmioBase, MEI_H_CSR) | H_IG | H_IS;
        w98_write32(ext->MmioBase, MEI_H_CSR, hcsr);
        return (hdrLen > sizeof(msg->Data)) ? STATUS_BUFFER_TOO_SMALL : STATUS_DEVICE_DATA_ERROR;
    }

    len = hdrLen;
    msg->DataLen = len;
    dwords = totalDwords;
    for (i = 0; i < dwords; i++) {
        ULONG dw = w98_read32(ext->MmioBase, MEI_ME_CB_RW);
        ULONG rem = len - i * 4;
        if (rem > 4) rem = 4;
        RtlCopyMemory(&msg->Data[i * 4], &dw, rem);
    }

    /* Notify ME that host drained ME CB entries and W1C H_IS */
    hcsr = w98_read32(ext->MmioBase, MEI_H_CSR) | H_IG | H_IS;
    w98_write32(ext->MmioBase, MEI_H_CSR, hcsr);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI MeiCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI MeiDeviceControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PMEI_DEV_EXT ext = (PMEI_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (!MeiAcquireIo(ext)) {
        return W98CompleteIrp(Irp, STATUS_DELETE_PENDING, 0);
    }

    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    if (!ext->Started || ext->Removed || !ext->MmioBase) {
        KeReleaseMutex(&ext->Lock, FALSE);
        MeiReleaseIo(ext);
        return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);
    }

    if (code == IOCTL_MEI_STATUS) {
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(MEI_STATUS_INFO)) {
            PMEI_STATUS_INFO st = (PMEI_STATUS_INFO)Irp->AssociatedIrp.SystemBuffer;
            st->HostCsr = w98_read32(ext->MmioBase, MEI_H_CSR);
            st->MeCsr = w98_read32(ext->MmioBase, MEI_ME_CSR_HA);
            st->Hfs1 = 0;
            W98ReadPciConfig(ext->LowerDevice, &st->Hfs1, 0x40, 4);
            st->Ready = ext->MeReady ? 1 : 0;
            status = STATUS_SUCCESS;
            info = sizeof(MEI_STATUS_INFO);
        } else status = STATUS_BUFFER_TOO_SMALL;
    } else if (code == IOCTL_MEI_SEND) {
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(MEI_MSG_BUF)) {
            status = MeiSendMsg(ext, (PMEI_MSG_BUF)Irp->AssociatedIrp.SystemBuffer);
        } else status = STATUS_BUFFER_TOO_SMALL;
    } else if (code == IOCTL_MEI_RECV) {
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(MEI_MSG_BUF)) {
            status = MeiRecvMsg(ext, (PMEI_MSG_BUF)Irp->AssociatedIrp.SystemBuffer);
            if (NT_SUCCESS(status)) info = sizeof(MEI_MSG_BUF);
        } else status = STATUS_BUFFER_TOO_SMALL;
    }
    KeReleaseMutex(&ext->Lock, FALSE);
    MeiReleaseIo(ext);
    return W98CompleteIrp(Irp, status, info);
}

static VOID MeiStopResources(PMEI_DEV_EXT ext) {
    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    ext->Started = FALSE;
    ext->MeReady = FALSE;
    if (ext->MmioBase) {
        MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
        ext->MmioBase = NULL;
    }
    ext->MmioLength = 0u;
    KeReleaseMutex(&ext->Lock, FALSE);
}

static NTSTATUS MeiStartDevice(PMEI_DEV_EXT ext, PIRP Irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PCM_RESOURCE_LIST resList = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
    NTSTATUS status = W98ForwardIrpSynchronous(ext->LowerDevice, Irp);
    if (!NT_SUCCESS(status)) return status;

    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    if (ext->MmioBase) {
        MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
        ext->MmioBase = NULL;
    }
    ext->MmioLength = 0u;
    ext->Started = FALSE;
    ext->MeReady = FALSE;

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
    if (!ext->MmioBase || ext->MmioLength < 0x10) {
        if (ext->MmioBase) {
            MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
            ext->MmioBase = NULL;
        }
        ext->MmioLength = 0u;
        KeReleaseMutex(&ext->Lock, FALSE);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ext->AllowSend = W98ReadDriverFlag(ext->Pdo, L"AllowSend");
    {
        ULONG mecsr = w98_read32(ext->MmioBase, MEI_ME_CSR_HA);
        ULONG hcsr = w98_read32(ext->MmioBase, MEI_H_CSR);
        if (mecsr == 0xFFFFFFFFu || hcsr == 0xFFFFFFFFu) {
            ext->MeReady = FALSE;
        } else if ((mecsr & ME_RDY_HRA) && !(mecsr & ME_RST_HRA) && (hcsr & H_RDY)) {
            ext->MeReady = TRUE;
            ext->HostBufDepth = (hcsr >> H_CBD_SHIFT) & 0xFF;
        } else if (ext->AllowSend) {
            (VOID)MeiHwReset(ext);
        } else {
            ext->MeReady = FALSE;
            ext->HostBufDepth = (hcsr >> H_CBD_SHIFT) & 0xFF;
        }
    }
    ext->Started = TRUE;
    KeReleaseMutex(&ext->Lock, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI MeiPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PMEI_DEV_EXT ext = (PMEI_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        return W98CompleteIrp(Irp, MeiStartDevice(ext, Irp), 0);
    case IRP_MN_STOP_DEVICE:
        MeiStopResources(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case 0x17: /* IRP_MN_SURPRISE_REMOVAL */
        ext->Removed = TRUE;
        MeiStopResources(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case IRP_MN_REMOVE_DEVICE:
        ext->Removed = TRUE;
        MeiStopResources(ext);
        if (!ext->RemoveRefReleased) {
            ext->RemoveRefReleased = TRUE;
            MeiReleaseIo(ext);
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

static NTSTATUS NTAPI MeiPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98DefaultPower(((PMEI_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI MeiSystemControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98PassDownIrp(((PMEI_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI MeiAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo) {
    UNICODE_STRING devName, symLink;
    PDEVICE_OBJECT fdo = NULL;
    PMEI_DEV_EXT ext;
    NTSTATUS status;

    RtlInitUnicodeString(&devName, L"\\Device\\LPMEI0");
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\LPMEI0");
    status = IoCreateDevice(DriverObject, sizeof(MEI_DEV_EXT), &devName,
                            FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
    if (!NT_SUCCESS(status)) return status;

    ext = (PMEI_DEV_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(MEI_DEV_EXT));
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

static VOID NTAPI MeiUnload(PDRIVER_OBJECT DriverObject) { UNREFERENCED_PARAMETER(DriverObject); }

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverExtension->AddDevice = MeiAddDevice;
    DriverObject->DriverUnload = MeiUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = MeiCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = MeiCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = MeiDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = MeiPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = MeiPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = MeiSystemControl;
    return STATUS_SUCCESS;
}
