/*
 * i801smb98.c - Windows 98 / 98SE WDM Driver for Intel Alder Lake-N i801 SMBus
 * Hardware: PCI\VEN_8086&DEV_54A3 (I/O BAR4 @ 0xEFA0, MMIO BAR0 @ 0x72220000)
 * Reference: Linux drivers/i2c/busses/i2c-i801.c
 */

#include "../../common/win98_wdm.h"
#include "../../common/hwcore/i801_core.h"

#define IOCTL_SMBUS_XFER CTL_CODE(FILE_DEVICE_UNKNOWN, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _SMBUS_XFER_REQ {
    UCHAR  Addr7;
    UCHAR  ReadWrite;   /* 0=write, 1=read */
    UCHAR  Command;
    UCHAR  Protocol;    /* 0=quick, 1=byte, 2=byte_data, 3=word_data */
    USHORT Data;
    USHORT Reserved;
} SMBUS_XFER_REQ, *PSMBUS_XFER_REQ;

typedef struct _I801_DEV_EXT {
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Pdo;
    PDEVICE_OBJECT LowerDevice;
    i801_dev_t     Core;
    KMUTEX         Lock;
    USHORT         IoBase;
    BOOLEAN        HasIoBase;
    BOOLEAN        AllowWrites;
    BOOLEAN        Started;
    BOOLEAN        Removed;
    BOOLEAN        RemoveRefReleased;
    LONG           IoCount;
    KEVENT         RemoveEvent;
    UNICODE_STRING SymLink;
} I801_DEV_EXT, *PI801_DEV_EXT;

static BOOLEAN SmbAcquireIo(PI801_DEV_EXT ext) {
    InterlockedIncrement(&ext->IoCount);
    if (ext->Removed) {
        if (InterlockedDecrement(&ext->IoCount) == 0) {
            KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
        }
        return FALSE;
    }
    return TRUE;
}

static VOID SmbReleaseIo(PI801_DEV_EXT ext) {
    if (InterlockedDecrement(&ext->IoCount) == 0) {
        KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
    }
}

static NTSTATUS I801StatusToNt(int rc) {
    switch (rc) {
    case I801_OK:          return STATUS_SUCCESS;
    case I801_ERR_BUSY:    return STATUS_DEVICE_BUSY;
    case I801_ERR_TIMEOUT: return STATUS_IO_TIMEOUT;
    case I801_ERR_PARAM:   return STATUS_INVALID_PARAMETER;
    default:               return STATUS_DEVICE_DATA_ERROR;
    }
}

static NTSTATUS I801Transaction(PI801_DEV_EXT ext, PSMBUS_XFER_REQ req) {
    uint16_t val = req->Data;
    int rc;

    if (req->Protocol > 3u || req->Addr7 < 0x08u || req->Addr7 > 0x77u) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!req->ReadWrite) {
        if ((req->Addr7 >= 0x30u && req->Addr7 <= 0x37u) ||
            (req->Addr7 >= 0x48u && req->Addr7 <= 0x4Fu) ||
            (req->Addr7 >= 0x50u && req->Addr7 <= 0x5Fu)) {
            return STATUS_ACCESS_DENIED;
        }
        if (!ext->AllowWrites) {
            return STATUS_ACCESS_DENIED;
        }
    }

    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    if (!ext->Started || ext->Removed || !ext->HasIoBase) {
        KeReleaseMutex(&ext->Lock, FALSE);
        return STATUS_DEVICE_NOT_READY;
    }
    rc = i801_xfer(&ext->Core, req->Addr7, req->ReadWrite, req->Command, req->Protocol, &val);
    KeReleaseMutex(&ext->Lock, FALSE);

    if (rc == I801_OK && req->ReadWrite) {
        req->Data = val;
    }
    return I801StatusToNt(rc);
}

static NTSTATUS NTAPI SmbCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI SmbDeviceControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PI801_DEV_EXT ext = (PI801_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (!SmbAcquireIo(ext)) {
        return W98CompleteIrp(Irp, STATUS_DELETE_PENDING, 0);
    }

    if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_SMBUS_XFER) {
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(SMBUS_XFER_REQ) &&
            sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(SMBUS_XFER_REQ)) {
            status = I801Transaction(ext, (PSMBUS_XFER_REQ)Irp->AssociatedIrp.SystemBuffer);
            if (NT_SUCCESS(status)) {
                info = sizeof(SMBUS_XFER_REQ);
            }
        } else {
            status = STATUS_BUFFER_TOO_SMALL;
        }
    }
    SmbReleaseIo(ext);
    return W98CompleteIrp(Irp, status, info);
}

static NTSTATUS SmbStartDevice(PI801_DEV_EXT ext, PIRP Irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PCM_RESOURCE_LIST resList = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
    UCHAR hostc = 0;
    NTSTATUS status;

    status = W98ForwardIrpSynchronous(ext->LowerDevice, Irp);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    ext->HasIoBase = FALSE;
    ext->IoBase = 0;
    ext->Started = FALSE;

    if (resList && resList->Count > 0) {
        PCM_PARTIAL_RESOURCE_LIST partial = &resList->List[0].PartialResourceList;
        ULONG i;
        for (i = 0; i < partial->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = &partial->PartialDescriptors[i];
            if (desc->Type == CmResourceTypePort &&
                desc->u.Port.Start.HighPart == 0 &&
                desc->u.Port.Length >= 8u) {
                ext->IoBase = (USHORT)desc->u.Port.Start.LowPart;
                ext->HasIoBase = TRUE;
                break;
            }
        }
    }

    if (!ext->HasIoBase) {
        KeReleaseMutex(&ext->Lock, FALSE);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Enable i801 SMBus host interface in PCI config register 0x40 */
    if (NT_SUCCESS(W98ReadPciConfig(ext->LowerDevice, &hostc, I801_SMBHSTCFG, 1))) {
        if (!(hostc & I801_SMBHSTCFG_HST_EN)) {
            hostc |= I801_SMBHSTCFG_HST_EN;
            W98WritePciConfig(ext->LowerDevice, &hostc, I801_SMBHSTCFG, 1);
        }
    }

    ext->AllowWrites = W98ReadDriverFlag(ext->Pdo, L"AllowWrites");

    if (i801_init(&ext->Core, ext->IoBase) != I801_OK) {
        ext->HasIoBase = FALSE;
        ext->IoBase = 0;
        KeReleaseMutex(&ext->Lock, FALSE);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    ext->Started = TRUE;
    KeReleaseMutex(&ext->Lock, FALSE);
    return STATUS_SUCCESS;
}

static VOID SmbStopResources(PI801_DEV_EXT ext) {
    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    ext->Started = FALSE;
    ext->HasIoBase = FALSE;
    ext->IoBase = 0;
    KeReleaseMutex(&ext->Lock, FALSE);
}

static NTSTATUS NTAPI SmbPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PI801_DEV_EXT ext = (PI801_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        status = SmbStartDevice(ext, Irp);
        return W98CompleteIrp(Irp, status, 0);
    case IRP_MN_STOP_DEVICE:
        SmbStopResources(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case 0x17: /* IRP_MN_SURPRISE_REMOVAL */
        ext->Removed = TRUE;
        SmbStopResources(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case IRP_MN_REMOVE_DEVICE:
        ext->Removed = TRUE;
        SmbStopResources(ext);
        if (!ext->RemoveRefReleased) {
            ext->RemoveRefReleased = TRUE;
            SmbReleaseIo(ext);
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

static NTSTATUS NTAPI SmbPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PI801_DEV_EXT ext = (PI801_DEV_EXT)DevObj->DeviceExtension;
    return W98DefaultPower(ext->LowerDevice, Irp);
}

static NTSTATUS NTAPI SmbSystemControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98PassDownIrp(((PI801_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI SmbAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo) {
    UNICODE_STRING devName, symLink;
    PDEVICE_OBJECT fdo = NULL;
    PI801_DEV_EXT ext;
    NTSTATUS status;

    RtlInitUnicodeString(&devName, L"\\Device\\LPSMBUS0");
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\LPSMBUS0");

    status = IoCreateDevice(DriverObject, sizeof(I801_DEV_EXT), &devName,
                            FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
    if (!NT_SUCCESS(status)) return status;

    ext = (PI801_DEV_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(I801_DEV_EXT));
    ext->Self = fdo;
    ext->Pdo = Pdo;
    ext->SymLink = symLink;
    ext->IoCount = 1;
    KeInitializeEvent(&ext->RemoveEvent, NotificationEvent, FALSE);
    KeInitializeMutex(&ext->Lock, 0);
    ext->LowerDevice = IoAttachDeviceToDeviceStack(fdo, Pdo);
    if (!ext->LowerDevice) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }

    IoCreateSymbolicLink(&symLink, &devName);
    fdo->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID NTAPI SmbUnload(PDRIVER_OBJECT DriverObject) { UNREFERENCED_PARAMETER(DriverObject); }

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverExtension->AddDevice = SmbAddDevice;
    DriverObject->DriverUnload = SmbUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = SmbCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = SmbCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = SmbDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = SmbPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = SmbPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = SmbSystemControl;
    return STATUS_SUCCESS;
}
