/*
 * i2cdw98.c - Windows 98 / 98SE WDM Driver for Intel Alder Lake-N LPSS I2C
 * Hardware: PCI\VEN_8086&DEV_54E8 (Synopsys DesignWare I2C behind Intel LPSS)
 * Reference: Linux drivers/mfd/intel-lpss.c & drivers/i2c/busses/i2c-designware-master.c
 */

#include "../../common/win98_wdm.h"

/* Intel LPSS Private Register Block (BAR0 + 0x200) - from Linux intel-lpss.c */
#define LPSS_PRIV_OFFSET            0x200
#define LPSS_PRIV_RESETS            0x204
#define LPSS_PRIV_RESETS_FUNC       ((1u << 0) | (1u << 1))
#define LPSS_PRIV_RESETS_IDMA       (1u << 2)
#define LPSS_PRIV_ACTIVELTR         0x210
#define LPSS_PRIV_IDLELTR           0x214
#define LPSS_PRIV_REMAP_ADDR        0x240
#define LPSS_PRIV_CAPS              0x2FC

/* Synopsys DesignWare I2C registers (BAR0 + 0x000) - from Linux i2c-designware-core.h */
#define DW_IC_CON                   0x00
#define DW_IC_TAR                   0x04
#define DW_IC_DATA_CMD              0x10
#define DW_IC_SS_SCL_HCNT           0x14
#define DW_IC_SS_SCL_LCNT           0x18
#define DW_IC_FS_SCL_HCNT           0x1C
#define DW_IC_FS_SCL_LCNT           0x20
#define DW_IC_INTR_STAT             0x2C
#define DW_IC_INTR_MASK             0x30
#define DW_IC_RAW_INTR_STAT         0x34
#define DW_IC_RX_TL                 0x38
#define DW_IC_TX_TL                 0x3C
#define DW_IC_CLR_INTR              0x40
#define DW_IC_CLR_TX_ABRT           0x54
#define DW_IC_ENABLE                0x6C
#define DW_IC_STATUS                0x70
#define DW_IC_TXFLR                 0x74
#define DW_IC_RXFLR                 0x78
#define DW_IC_SDA_HOLD              0x7C
#define DW_IC_TX_ABRT_SOURCE        0x80
#define DW_IC_ENABLE_STATUS         0x9C
#define DW_IC_COMP_PARAM_1          0xF4
#define DW_IC_COMP_VERSION          0xF8
#define DW_IC_COMP_TYPE             0xFC

#define DW_IC_COMP_TYPE_VALUE       0x44570140u

#define DW_IC_CON_MASTER            0x01
#define DW_IC_CON_SPEED_STD         0x02
#define DW_IC_CON_SPEED_FAST        0x04
#define DW_IC_CON_RESTART_EN        0x20
#define DW_IC_CON_SLAVE_DISABLE     0x40

#define DW_IC_STATUS_ACTIVITY       0x01
#define DW_IC_STATUS_TFNF           0x02
#define DW_IC_STATUS_TFE            0x04
#define DW_IC_STATUS_RFNE           0x08

#define DW_IC_CMD_READ              0x0100
#define DW_IC_CMD_STOP              0x0200

#define IOCTL_LPI2C_XFER CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_LPI2C_INFO CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _LPI2C_XFER_REQ {
    USHORT Addr7;
    USHORT Flags;       /* reserved */
    USHORT WriteLen;
    USHORT ReadLen;
    UCHAR  WriteData[64];
    UCHAR  ReadData[64];
} LPI2C_XFER_REQ, *PLPI2C_XFER_REQ;

typedef struct _LPI2C_INFO {
    ULONG CompType;
    ULONG CompVersion;
    ULONG CompParam1;
    ULONG LpssCaps;
} LPI2C_INFO, *PLPI2C_INFO;

typedef struct _I2CDW_DEV_EXT {
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Pdo;
    PDEVICE_OBJECT LowerDevice;
    PVOID          MmioBase;
    ULONG          MmioLength;
    PHYSICAL_ADDRESS MmioPhys;
    ULONG          CompType;
    ULONG          CompVersion;
    ULONG          CompParam1;
    ULONG          LpssCaps;
    KMUTEX         BusMutex;
    UNICODE_STRING SymLink;
    BOOLEAN        AllowWrites;
    BOOLEAN        Started;
    BOOLEAN        Removed;
    BOOLEAN        RemoveRefReleased;
    LONG           IoCount;
    KEVENT         RemoveEvent;
} I2CDW_DEV_EXT, *PI2CDW_DEV_EXT;

static BOOLEAN I2cAcquireIo(PI2CDW_DEV_EXT ext) {
    InterlockedIncrement(&ext->IoCount);
    if (ext->Removed) {
        if (InterlockedDecrement(&ext->IoCount) == 0) {
            KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
        }
        return FALSE;
    }
    return TRUE;
}

static VOID I2cReleaseIo(PI2CDW_DEV_EXT ext) {
    if (InterlockedDecrement(&ext->IoCount) == 0) {
        KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID DwSetEnable(PI2CDW_DEV_EXT ext, BOOLEAN enable) {
    ULONG timeout = 1000;
    w98_write32(ext->MmioBase, DW_IC_ENABLE, enable ? 1u : 0u);
    while (timeout > 0) {
        ULONG st = w98_read32(ext->MmioBase, DW_IC_ENABLE_STATUS);
        if ((st & 1u) == (enable ? 1u : 0u)) {
            break;
        }
        w98_udelay(25);
        timeout--;
    }
}

static NTSTATUS DwInitHardware(PI2CDW_DEV_EXT ext) {
    /* Bring Intel LPSS wrapper out of reset without resetting an active bus */
    ULONG rst = w98_read32(ext->MmioBase, LPSS_PRIV_RESETS);
    if ((rst & (LPSS_PRIV_RESETS_FUNC | LPSS_PRIV_RESETS_IDMA)) !=
        (LPSS_PRIV_RESETS_FUNC | LPSS_PRIV_RESETS_IDMA)) {
        w98_write32(ext->MmioBase, LPSS_PRIV_RESETS,
                    rst | LPSS_PRIV_RESETS_FUNC | LPSS_PRIV_RESETS_IDMA);
        w98_udelay(100);
    }

    ext->LpssCaps = w98_read32(ext->MmioBase, LPSS_PRIV_CAPS);
    ext->CompType = w98_read32(ext->MmioBase, DW_IC_COMP_TYPE);
    ext->CompVersion = w98_read32(ext->MmioBase, DW_IC_COMP_VERSION);
    ext->CompParam1 = w98_read32(ext->MmioBase, DW_IC_COMP_PARAM_1);

    if (ext->CompType != DW_IC_COMP_TYPE_VALUE) {
        return STATUS_DEVICE_DOES_NOT_EXIST;
    }

    /* Disable controller before programming timing/mode */
    DwSetEnable(ext, FALSE);
    w98_write32(ext->MmioBase, DW_IC_INTR_MASK, 0);
    (VOID)w98_read32(ext->MmioBase, DW_IC_CLR_INTR);

    /* Preserve BIOS-programmed SCL/SDA timings if non-zero; fall back to 133 MHz defaults */
    if (w98_read32(ext->MmioBase, DW_IC_SS_SCL_HCNT) == 0) w98_write32(ext->MmioBase, DW_IC_SS_SCL_HCNT, 560);
    if (w98_read32(ext->MmioBase, DW_IC_SS_SCL_LCNT) == 0) w98_write32(ext->MmioBase, DW_IC_SS_SCL_LCNT, 640);
    if (w98_read32(ext->MmioBase, DW_IC_FS_SCL_HCNT) == 0) w98_write32(ext->MmioBase, DW_IC_FS_SCL_HCNT, 120);
    if (w98_read32(ext->MmioBase, DW_IC_FS_SCL_LCNT) == 0) w98_write32(ext->MmioBase, DW_IC_FS_SCL_LCNT, 200);
    if (w98_read32(ext->MmioBase, DW_IC_SDA_HOLD) == 0)    w98_write32(ext->MmioBase, DW_IC_SDA_HOLD, 30);

    w98_write32(ext->MmioBase, DW_IC_TX_TL, 0);
    w98_write32(ext->MmioBase, DW_IC_RX_TL, 0);

    /* Master mode, 400kHz fast mode, restart enabled, slave disabled */
    w98_write32(ext->MmioBase, DW_IC_CON,
        DW_IC_CON_MASTER | DW_IC_CON_SPEED_FAST | DW_IC_CON_RESTART_EN | DW_IC_CON_SLAVE_DISABLE);

    return STATUS_SUCCESS;
}

static NTSTATUS DwTransfer(PI2CDW_DEV_EXT ext, PLPI2C_XFER_REQ req) {
    ULONG i, timeout;
    USHORT wlen = req->WriteLen;
    USHORT rlen = req->ReadLen;

    if (req->Addr7 < 0x08u || req->Addr7 > 0x77u) {
        return STATUS_INVALID_PARAMETER;
    }
    if ((wlen == 0 && rlen == 0) || wlen > 64u || rlen > 64u) {
        return STATUS_INVALID_PARAMETER;
    }
    if (wlen > 0 && !ext->AllowWrites) {
        return STATUS_ACCESS_DENIED;
    }

    RtlZeroMemory(req->ReadData, sizeof(req->ReadData));
    DwSetEnable(ext, FALSE);
    w98_write32(ext->MmioBase, DW_IC_TAR, (ULONG)req->Addr7);
    (VOID)w98_read32(ext->MmioBase, DW_IC_CLR_INTR);
    DwSetEnable(ext, TRUE);

    /* Write phase */
    for (i = 0; i < wlen; i++) {
        ULONG cmd = (ULONG)req->WriteData[i];
        if (i + 1 == wlen && rlen == 0) {
            cmd |= DW_IC_CMD_STOP;
        }
        timeout = 10000;
        while (timeout > 0) {
            if (w98_read32(ext->MmioBase, DW_IC_RAW_INTR_STAT) & 0x40) {
                (VOID)w98_read32(ext->MmioBase, DW_IC_CLR_TX_ABRT);
                DwSetEnable(ext, FALSE);
                return STATUS_DEVICE_DATA_ERROR;
            }
            if (w98_read32(ext->MmioBase, DW_IC_STATUS) & DW_IC_STATUS_TFNF) {
                break;
            }
            w98_udelay(10);
            timeout--;
        }
        if (timeout == 0) {
            DwSetEnable(ext, FALSE);
            return STATUS_IO_TIMEOUT;
        }
        w98_write32(ext->MmioBase, DW_IC_DATA_CMD, cmd);
    }

    /* Read phase */
    for (i = 0; i < rlen; i++) {
        ULONG cmd = DW_IC_CMD_READ;
        if (i + 1 == rlen) {
            cmd |= DW_IC_CMD_STOP;
        }
        timeout = 10000;
        while (timeout > 0) {
            if (w98_read32(ext->MmioBase, DW_IC_RAW_INTR_STAT) & 0x40) {
                (VOID)w98_read32(ext->MmioBase, DW_IC_CLR_TX_ABRT);
                DwSetEnable(ext, FALSE);
                return STATUS_DEVICE_DATA_ERROR;
            }
            if (w98_read32(ext->MmioBase, DW_IC_STATUS) & DW_IC_STATUS_TFNF) {
                break;
            }
            w98_udelay(10);
            timeout--;
        }
        if (timeout == 0) {
            DwSetEnable(ext, FALSE);
            return STATUS_IO_TIMEOUT;
        }
        w98_write32(ext->MmioBase, DW_IC_DATA_CMD, cmd);

        timeout = 10000;
        while (timeout > 0) {
            if (w98_read32(ext->MmioBase, DW_IC_STATUS) & DW_IC_STATUS_RFNE) {
                break;
            }
            if (w98_read32(ext->MmioBase, DW_IC_RAW_INTR_STAT) & 0x40) {
                (VOID)w98_read32(ext->MmioBase, DW_IC_CLR_TX_ABRT);
                DwSetEnable(ext, FALSE);
                return STATUS_DEVICE_DATA_ERROR;
            }
            w98_udelay(10);
            timeout--;
        }
        if (timeout == 0) {
            DwSetEnable(ext, FALSE);
            return STATUS_IO_TIMEOUT;
        }
        req->ReadData[i] = (UCHAR)(w98_read32(ext->MmioBase, DW_IC_DATA_CMD) & 0xFF);
    }

    /* Wait for TX FIFO empty and bus idle */
    timeout = 10000;
    while (timeout > 0) {
        ULONG st = w98_read32(ext->MmioBase, DW_IC_STATUS);
        if ((st & DW_IC_STATUS_TFE) && !(st & DW_IC_STATUS_ACTIVITY)) {
            break;
        }
        w98_udelay(10);
        timeout--;
    }

    if (w98_read32(ext->MmioBase, DW_IC_RAW_INTR_STAT) & 0x40) {
        (VOID)w98_read32(ext->MmioBase, DW_IC_CLR_TX_ABRT);
        DwSetEnable(ext, FALSE);
        return STATUS_DEVICE_DATA_ERROR;
    }

    DwSetEnable(ext, FALSE);
    return (timeout == 0) ? STATUS_IO_TIMEOUT : STATUS_SUCCESS;
}

static NTSTATUS NTAPI I2cCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI I2cDeviceControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PI2CDW_DEV_EXT ext = (PI2CDW_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (!I2cAcquireIo(ext)) {
        return W98CompleteIrp(Irp, STATUS_DELETE_PENDING, 0);
    }

    KeWaitForSingleObject(&ext->BusMutex, Executive, KernelMode, FALSE, NULL);
    if (!ext->Started || ext->Removed || !ext->MmioBase) {
        KeReleaseMutex(&ext->BusMutex, FALSE);
        I2cReleaseIo(ext);
        return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);
    }

    if (code == IOCTL_LPI2C_INFO) {
        if (outLen >= sizeof(LPI2C_INFO)) {
            PLPI2C_INFO p = (PLPI2C_INFO)Irp->AssociatedIrp.SystemBuffer;
            p->CompType = ext->CompType;
            p->CompVersion = ext->CompVersion;
            p->CompParam1 = ext->CompParam1;
            p->LpssCaps = ext->LpssCaps;
            status = STATUS_SUCCESS;
            info = sizeof(LPI2C_INFO);
        } else {
            status = STATUS_BUFFER_TOO_SMALL;
        }
    } else if (code == IOCTL_LPI2C_XFER) {
        if (inLen >= sizeof(LPI2C_XFER_REQ) && outLen >= sizeof(LPI2C_XFER_REQ)) {
            status = DwTransfer(ext, (PLPI2C_XFER_REQ)Irp->AssociatedIrp.SystemBuffer);
            if (NT_SUCCESS(status)) {
                info = sizeof(LPI2C_XFER_REQ);
            }
        } else {
            status = STATUS_BUFFER_TOO_SMALL;
        }
    }
    KeReleaseMutex(&ext->BusMutex, FALSE);
    I2cReleaseIo(ext);

    return W98CompleteIrp(Irp, status, info);
}

static NTSTATUS I2cStartDevice(PI2CDW_DEV_EXT ext, PIRP Irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PCM_RESOURCE_LIST resList = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
    NTSTATUS status;

    status = W98ForwardIrpSynchronous(ext->LowerDevice, Irp);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    KeWaitForSingleObject(&ext->BusMutex, Executive, KernelMode, FALSE, NULL);
    ext->AllowWrites = W98ReadDriverFlag(ext->Pdo, L"AllowWrites");
    if (resList && resList->Count > 0) {
        PCM_PARTIAL_RESOURCE_LIST partial = &resList->List[0].PartialResourceList;
        ULONG i;
        for (i = 0; i < partial->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = &partial->PartialDescriptors[i];
            if (desc->Type == CmResourceTypeMemory && !ext->MmioBase) {
                ext->MmioPhys = desc->u.Memory.Start;
                ext->MmioLength = desc->u.Memory.Length;
                ext->MmioBase = MmMapIoSpace(ext->MmioPhys, ext->MmioLength, MmNonCached);
            }
        }
    }

    if (!ext->MmioBase || ext->MmioLength < 0x300) {
        if (ext->MmioBase) {
            MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
            ext->MmioBase = NULL;
        }
        KeReleaseMutex(&ext->BusMutex, FALSE);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = DwInitHardware(ext);
    if (NT_SUCCESS(status)) {
        ext->Started = TRUE;
    } else {
        MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
        ext->MmioBase = NULL;
    }
    KeReleaseMutex(&ext->BusMutex, FALSE);
    return status;
}

static VOID I2cStopResources(PI2CDW_DEV_EXT ext) {
    KeWaitForSingleObject(&ext->BusMutex, Executive, KernelMode, FALSE, NULL);
    ext->Started = FALSE;
    if (ext->MmioBase) {
        DwSetEnable(ext, FALSE);
        MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
        ext->MmioBase = NULL;
    }
    KeReleaseMutex(&ext->BusMutex, FALSE);
}

static NTSTATUS NTAPI I2cPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PI2CDW_DEV_EXT ext = (PI2CDW_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        status = I2cStartDevice(ext, Irp);
        return W98CompleteIrp(Irp, status, 0);

    case IRP_MN_STOP_DEVICE:
        I2cStopResources(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);

    case 0x17: /* IRP_MN_SURPRISE_REMOVAL */
        ext->Removed = TRUE;
        I2cStopResources(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);

    case IRP_MN_REMOVE_DEVICE:
        ext->Removed = TRUE;
        I2cStopResources(ext);
        if (!ext->RemoveRefReleased) {
            ext->RemoveRefReleased = TRUE;
            I2cReleaseIo(ext);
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

static NTSTATUS NTAPI I2cPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PI2CDW_DEV_EXT ext = (PI2CDW_DEV_EXT)DevObj->DeviceExtension;
    return W98DefaultPower(ext->LowerDevice, Irp);
}

static NTSTATUS NTAPI I2cSystemControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98PassDownIrp(((PI2CDW_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI I2cAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo) {
    UNICODE_STRING devName, symLink;
    PDEVICE_OBJECT fdo = NULL;
    PI2CDW_DEV_EXT ext;
    NTSTATUS status;

    RtlInitUnicodeString(&devName, L"\\Device\\LPI2C0");
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\LPI2C0");

    status = IoCreateDevice(DriverObject, sizeof(I2CDW_DEV_EXT), &devName,
                            FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ext = (PI2CDW_DEV_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(I2CDW_DEV_EXT));
    ext->Self = fdo;
    ext->Pdo = Pdo;
    ext->SymLink = symLink;
    ext->IoCount = 1;
    KeInitializeEvent(&ext->RemoveEvent, NotificationEvent, FALSE);
    KeInitializeMutex(&ext->BusMutex, 0);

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

static VOID NTAPI I2cUnload(PDRIVER_OBJECT DriverObject) {
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverExtension->AddDevice = I2cAddDevice;
    DriverObject->DriverUnload = I2cUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = I2cCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = I2cCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = I2cDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = I2cPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = I2cPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = I2cSystemControl;
    return STATUS_SUCCESS;
}
