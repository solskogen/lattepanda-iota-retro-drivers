/*
 * gpioadl98.c - Windows 98 / 98SE WDM Driver for Intel Alder Lake-N GPIO Controller
 * Hardware: ACPI\INTC1057 (Intel PCH GPIO Communities)
 * Reference: Linux drivers/pinctrl/intel/pinctrl-alderlake.c & pinctrl-intel.c
 */

#include "../../common/win98_wdm.h"

/* Intel PCH GPIO Community registers - from Linux pinctrl-intel.c */
#define INTEL_GPIO_REVID        0x00
#define INTEL_GPIO_PADBAR       0x0C
#define PADCFG0_GPIOTXSTATE     (1u << 0)
#define PADCFG0_GPIORXSTATE     (1u << 1)
#define PADCFG0_GPIOTXDIS       (1u << 8)
#define PADCFG0_GPIORXDIS       (1u << 9)
#define PADCFG0_PMODE_MASK      (0x7u << 10)

#define MAX_COMMUNITIES         6

#define IOCTL_GPIO_READ_PAD     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x850, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_GPIO_WRITE_PAD    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x851, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _GPIO_PAD_REQ {
    ULONG Community;
    ULONG PadIndex;
    ULONG PadCfg0;
    ULONG PadCfg1;
} GPIO_PAD_REQ, *PGPIO_PAD_REQ;

typedef struct _GPIO_COMMUNITY {
    PVOID   MmioBase;
    ULONG   MmioLength;
    ULONG   PadBarOffset;
    BOOLEAN PadBarValid;
} GPIO_COMMUNITY;

typedef struct _GPIO_DEV_EXT {
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Pdo;
    PDEVICE_OBJECT LowerDevice;
    GPIO_COMMUNITY Comm[MAX_COMMUNITIES];
    ULONG          NumComm;
    KMUTEX         Lock;
    BOOLEAN        AllowWrites;
    BOOLEAN        Started;
    BOOLEAN        Removed;
    BOOLEAN        RemoveRefReleased;
    LONG           IoCount;
    KEVENT         RemoveEvent;
    UNICODE_STRING SymLink;
} GPIO_DEV_EXT, *PGPIO_DEV_EXT;

static BOOLEAN GpioAcquireIo(PGPIO_DEV_EXT ext) {
    InterlockedIncrement(&ext->IoCount);
    if (ext->Removed) {
        if (InterlockedDecrement(&ext->IoCount) == 0) {
            KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
        }
        return FALSE;
    }
    return TRUE;
}

static VOID GpioReleaseIo(PGPIO_DEV_EXT ext) {
    if (InterlockedDecrement(&ext->IoCount) == 0) {
        KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
    }
}

static NTSTATUS NTAPI GpioCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI GpioDeviceControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PGPIO_DEV_EXT ext = (PGPIO_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (!GpioAcquireIo(ext)) {
        return W98CompleteIrp(Irp, STATUS_DELETE_PENDING, 0);
    }

    if (code == IOCTL_GPIO_READ_PAD || code == IOCTL_GPIO_WRITE_PAD) {
        if (sp->Parameters.DeviceIoControl.InputBufferLength < sizeof(GPIO_PAD_REQ) ||
            sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(GPIO_PAD_REQ)) {
            GpioReleaseIo(ext);
            return W98CompleteIrp(Irp, STATUS_BUFFER_TOO_SMALL, 0);
        }
        KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
        if (!ext->Started || ext->Removed || ext->NumComm == 0) {
            KeReleaseMutex(&ext->Lock, FALSE);
            GpioReleaseIo(ext);
            return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);
        }
        {
            PGPIO_PAD_REQ req = (PGPIO_PAD_REQ)Irp->AssociatedIrp.SystemBuffer;
            if (req->Community < ext->NumComm) {
                GPIO_COMMUNITY *c = &ext->Comm[req->Community];
                ULONG off;
                if (!c->PadBarValid || !c->MmioBase) {
                    status = STATUS_DEVICE_CONFIGURATION_ERROR;
                } else if (c->MmioLength < 8u || c->PadBarOffset > c->MmioLength - 8u ||
                           req->PadIndex > (c->MmioLength - 8u - c->PadBarOffset) / 16u) {
                    status = STATUS_INVALID_PARAMETER;
                } else {
                    off = c->PadBarOffset + req->PadIndex * 16u; /* ADL-N uses 16-byte pad cfg stride */
                    if (code == IOCTL_GPIO_READ_PAD) {
                        req->PadCfg0 = w98_read32(c->MmioBase, off);
                        req->PadCfg1 = w98_read32(c->MmioBase, off + 4u);
                        status = STATUS_SUCCESS;
                        info = sizeof(GPIO_PAD_REQ);
                    } else if (!ext->AllowWrites) {
                        status = STATUS_ACCESS_DENIED;
                    } else {
                        /* Only allow safe GPIO mode TX state / direction changes */
                        ULONG cur = w98_read32(c->MmioBase, off);
                        if ((cur & PADCFG0_PMODE_MASK) == 0) {
                            ULONG nv = (cur & ~(PADCFG0_GPIOTXSTATE | PADCFG0_GPIOTXDIS)) |
                                       (req->PadCfg0 & (PADCFG0_GPIOTXSTATE | PADCFG0_GPIOTXDIS));
                            w98_write32(c->MmioBase, off, nv);
                            req->PadCfg0 = w98_read32(c->MmioBase, off);
                            status = STATUS_SUCCESS;
                            info = sizeof(GPIO_PAD_REQ);
                        } else {
                            status = STATUS_ACCESS_DENIED;
                        }
                    }
                }
            } else {
                status = STATUS_INVALID_PARAMETER;
            }
        }
        KeReleaseMutex(&ext->Lock, FALSE);
    }
    GpioReleaseIo(ext);
    return W98CompleteIrp(Irp, status, info);
}

static VOID GpioUnmapAllLocked(PGPIO_DEV_EXT ext) {
    ULONG i;
    ext->Started = FALSE;
    for (i = 0; i < ext->NumComm; i++) {
        ext->Comm[i].PadBarValid = FALSE;
        ext->Comm[i].PadBarOffset = 0;
        if (ext->Comm[i].MmioBase) {
            MmUnmapIoSpace(ext->Comm[i].MmioBase, ext->Comm[i].MmioLength);
            ext->Comm[i].MmioBase = NULL;
        }
        ext->Comm[i].MmioLength = 0;
    }
    ext->NumComm = 0;
}

static VOID GpioUnmapAll(PGPIO_DEV_EXT ext) {
    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    GpioUnmapAllLocked(ext);
    KeReleaseMutex(&ext->Lock, FALSE);
}

static NTSTATUS GpioStartDevice(PGPIO_DEV_EXT ext, PIRP Irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PCM_RESOURCE_LIST resList = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
    NTSTATUS status = W98ForwardIrpSynchronous(ext->LowerDevice, Irp);
    if (!NT_SUCCESS(status)) return status;

    KeWaitForSingleObject(&ext->Lock, Executive, KernelMode, FALSE, NULL);
    GpioUnmapAllLocked(ext);
    ext->AllowWrites = W98ReadDriverFlag(ext->Pdo, L"AllowWrites");
    if (resList && resList->Count > 0) {
        PCM_PARTIAL_RESOURCE_LIST partial = &resList->List[0].PartialResourceList;
        ULONG i;
        for (i = 0; i < partial->Count && ext->NumComm < MAX_COMMUNITIES; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = &partial->PartialDescriptors[i];
            if (desc->Type == CmResourceTypeMemory) {
                PVOID base = MmMapIoSpace(desc->u.Memory.Start, desc->u.Memory.Length, MmNonCached);
                if (base) {
                    GPIO_COMMUNITY *c = &ext->Comm[ext->NumComm++];
                    ULONG padbar = 0;
                    c->MmioBase = base;
                    c->MmioLength = desc->u.Memory.Length;
                    c->PadBarValid = FALSE;
                    c->PadBarOffset = 0;
                    if (c->MmioLength > INTEL_GPIO_PADBAR + 4u) {
                        padbar = w98_read32(base, INTEL_GPIO_PADBAR);
                        if ((padbar & 3u) == 0 && padbar >= 0x10u && padbar < c->MmioLength) {
                            c->PadBarOffset = padbar;
                            c->PadBarValid = TRUE;
                        }
                    }
                }
            }
        }
    }
    ext->Started = TRUE;
    KeReleaseMutex(&ext->Lock, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI GpioPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PGPIO_DEV_EXT ext = (PGPIO_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        return W98CompleteIrp(Irp, GpioStartDevice(ext, Irp), 0);
    case IRP_MN_STOP_DEVICE:
        GpioUnmapAll(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case 0x17: /* IRP_MN_SURPRISE_REMOVAL */
        ext->Removed = TRUE;
        GpioUnmapAll(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case IRP_MN_REMOVE_DEVICE:
        ext->Removed = TRUE;
        GpioUnmapAll(ext);
        if (!ext->RemoveRefReleased) {
            ext->RemoveRefReleased = TRUE;
            GpioReleaseIo(ext);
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

static NTSTATUS NTAPI GpioPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98DefaultPower(((PGPIO_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI GpioSystemControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98PassDownIrp(((PGPIO_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI GpioAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo) {
    UNICODE_STRING devName, symLink;
    PDEVICE_OBJECT fdo = NULL;
    PGPIO_DEV_EXT ext;
    NTSTATUS status;

    RtlInitUnicodeString(&devName, L"\\Device\\LPGPIO0");
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\LPGPIO0");
    status = IoCreateDevice(DriverObject, sizeof(GPIO_DEV_EXT), &devName,
                            FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
    if (!NT_SUCCESS(status)) return status;

    ext = (PGPIO_DEV_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(GPIO_DEV_EXT));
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

static VOID NTAPI GpioUnload(PDRIVER_OBJECT DriverObject) { UNREFERENCED_PARAMETER(DriverObject); }

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverExtension->AddDevice = GpioAddDevice;
    DriverObject->DriverUnload = GpioUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = GpioCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = GpioCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = GpioDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = GpioPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = GpioPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = GpioSystemControl;
    return STATUS_SUCCESS;
}
