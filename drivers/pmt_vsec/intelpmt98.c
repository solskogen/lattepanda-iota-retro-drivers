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
