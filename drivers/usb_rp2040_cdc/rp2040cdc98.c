/*
 * rp2040cdc98.c - Windows 98 / 98SE WDM USB CDC-ACM Virtual COM Driver
 * Hardware: USB\VID_2E8A&PID_0005 (LattePanda Iota Onboard RP2040 / MicroPython)
 * Reference: Linux drivers/usb/class/cdc-acm.c & include/uapi/linux/usb/cdc.h
 */

#include "../../common/win98_wdm.h"
#include <usbdi.h>
#include <usbdlib.h>
#include "../../common/win98_usbd_helper.h"

#ifndef IRP_MN_SURPRISE_REMOVAL
#define IRP_MN_SURPRISE_REMOVAL 0x17
#endif

/* USB CDC-ACM class requests - from Linux include/uapi/linux/usb/cdc.h */
#define USB_CDC_REQ_SET_LINE_CODING         0x20
#define USB_CDC_REQ_GET_LINE_CODING         0x21
#define USB_CDC_REQ_SET_CONTROL_LINE_STATE  0x22
#define USB_CDC_REQ_SEND_BREAK              0x23

#define USB_CDC_CTRL_DTR                    0x01
#define USB_CDC_CTRL_RTS                    0x02

/* Standard Windows Serial IOCTLs (ntddser.h) */
#define IOCTL_SERIAL_SET_BAUD_RATE          CTL_CODE(FILE_DEVICE_SERIAL_PORT, 1, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_SET_QUEUE_SIZE         CTL_CODE(FILE_DEVICE_SERIAL_PORT, 2, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_SET_LINE_CONTROL       CTL_CODE(FILE_DEVICE_SERIAL_PORT, 3, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_SET_BREAK_ON           CTL_CODE(FILE_DEVICE_SERIAL_PORT, 4, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_SET_BREAK_OFF          CTL_CODE(FILE_DEVICE_SERIAL_PORT, 5, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_SET_TIMEOUTS           CTL_CODE(FILE_DEVICE_SERIAL_PORT, 7, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_GET_TIMEOUTS           CTL_CODE(FILE_DEVICE_SERIAL_PORT, 8, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_SET_DTR                CTL_CODE(FILE_DEVICE_SERIAL_PORT, 9, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_CLR_DTR                CTL_CODE(FILE_DEVICE_SERIAL_PORT, 10, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_SET_RTS                CTL_CODE(FILE_DEVICE_SERIAL_PORT, 12, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_CLR_RTS                CTL_CODE(FILE_DEVICE_SERIAL_PORT, 13, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_GET_WAIT_MASK          CTL_CODE(FILE_DEVICE_SERIAL_PORT, 16, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_SET_WAIT_MASK          CTL_CODE(FILE_DEVICE_SERIAL_PORT, 17, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_PURGE                  CTL_CODE(FILE_DEVICE_SERIAL_PORT, 19, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_GET_BAUD_RATE          CTL_CODE(FILE_DEVICE_SERIAL_PORT, 20, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_GET_LINE_CONTROL       CTL_CODE(FILE_DEVICE_SERIAL_PORT, 21, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_GET_CHARS              CTL_CODE(FILE_DEVICE_SERIAL_PORT, 22, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_SET_CHARS              CTL_CODE(FILE_DEVICE_SERIAL_PORT, 23, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_GET_HANDFLOW           CTL_CODE(FILE_DEVICE_SERIAL_PORT, 24, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_SET_HANDFLOW           CTL_CODE(FILE_DEVICE_SERIAL_PORT, 25, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_GET_MODEMSTATUS        CTL_CODE(FILE_DEVICE_SERIAL_PORT, 26, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_GET_COMMSTATUS         CTL_CODE(FILE_DEVICE_SERIAL_PORT, 27, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_GET_PROPERTIES         CTL_CODE(FILE_DEVICE_SERIAL_PORT, 29, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SERIAL_GET_DTRRTS             CTL_CODE(FILE_DEVICE_SERIAL_PORT, 30, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define SERIAL_PURGE_TXABORT                0x00000001u
#define SERIAL_PURGE_RXABORT                0x00000002u
#define SERIAL_PURGE_TXCLEAR                0x00000004u
#define SERIAL_PURGE_RXCLEAR                0x00000008u

#define SERIAL_DTR_STATE                    0x00000001u
#define SERIAL_RTS_STATE                    0x00000002u
#define SERIAL_CTS_STATE                    0x00000010u
#define SERIAL_DSR_STATE                    0x00000020u
#define SERIAL_DCD_STATE                    0x00000080u

#define SERIAL_ERROR_QUEUEOVERRUN           0x00000008u

#define CDC_RX_RING_SIZE                    512u

#pragma pack(push, 1)
typedef struct _CDC_LINE_CODING {
    ULONG dwDTERate;
    UCHAR bCharFormat;  /* 0=1 stop, 1=1.5 stop, 2=2 stop */
    UCHAR bParityType;  /* 0=none, 1=odd, 2=even, 3=mark, 4=space */
    UCHAR bDataBits;    /* 5,6,7,8 */
} CDC_LINE_CODING;
#pragma pack(pop)

typedef struct _SERIAL_LINE_CONTROL_W98 {
    UCHAR StopBits;
    UCHAR Parity;
    UCHAR WordLength;
} SERIAL_LINE_CONTROL_W98;

typedef struct _SERIAL_TIMEOUTS_W98 {
    ULONG ReadIntervalTimeout;
    ULONG ReadTotalTimeoutMultiplier;
    ULONG ReadTotalTimeoutConstant;
    ULONG WriteTotalTimeoutMultiplier;
    ULONG WriteTotalTimeoutConstant;
} SERIAL_TIMEOUTS_W98;

typedef struct _SERIAL_CHARS_W98 {
    UCHAR EofChar;
    UCHAR ErrorChar;
    UCHAR BreakChar;
    UCHAR EventChar;
    UCHAR XonChar;
    UCHAR XoffChar;
} SERIAL_CHARS_W98;

typedef struct _SERIAL_STATUS_W98 {
    ULONG   Errors;
    ULONG   HoldReasons;
    ULONG   AmountInInQueue;
    ULONG   AmountInOutQueue;
    BOOLEAN EofReceived;
    BOOLEAN WaitForImmediate;
} SERIAL_STATUS_W98;

typedef struct _SERIAL_HANDFLOW_W98 {
    ULONG ControlHandShake;
    ULONG FlowReplace;
    LONG  XonLimit;
    LONG  XoffLimit;
} SERIAL_HANDFLOW_W98;

typedef struct _SERIAL_QUEUE_SIZE_W98 {
    ULONG InSize;
    ULONG OutSize;
} SERIAL_QUEUE_SIZE_W98;

typedef struct _SERIAL_COMMPROP_W98 {
    USHORT PacketLength;
    USHORT PacketVersion;
    ULONG  ServiceMask;
    ULONG  Reserved1;
    ULONG  MaxTxQueue;
    ULONG  MaxRxQueue;
    ULONG  MaxBaud;
    ULONG  ProvSubType;
    ULONG  ProvCapabilities;
    ULONG  SettableParams;
    ULONG  SettableBaud;
    USHORT SettableData;
    USHORT SettableStopParity;
    ULONG  CurrentTxQueue;
    ULONG  CurrentRxQueue;
    ULONG  ProvSpec1;
    ULONG  ProvSpec2;
    WCHAR  ProvChar[1];
} SERIAL_COMMPROP_W98;

#define SERIAL_SP_SERIALCOMM 0x00000001u
#define SERIAL_PST_RS232     0x00000001u
#define SERIAL_BAUD_USER     0x10000000u

typedef struct _CDC_DEV_EXT {
    PDEVICE_OBJECT      Self;
    PDEVICE_OBJECT      LowerDevice;
    USBD_PIPE_HANDLE    BulkInPipe;
    USBD_PIPE_HANDLE    BulkOutPipe;
    USBD_PIPE_HANDLE    IntInPipe;
    USHORT              BulkInMaxPkt;
    UCHAR               CtrlIfaceNum;
    CDC_LINE_CODING     LineCoding;
    USHORT              CtrlLines;
    SERIAL_TIMEOUTS_W98 Timeouts;
    SERIAL_CHARS_W98    Chars;
    SERIAL_HANDFLOW_W98 HandFlow;
    BOOLEAN             Started;
    BOOLEAN             Removing;
    BOOLEAN             SymLinkCreated;
    UNICODE_STRING      SymLink;
#ifdef WIN2K
    BOOLEAN             IfSymLinkValid;
    UNICODE_STRING      IfSymLink;
    BOOLEAN             SerialMapWritten;
#endif

    LONG                IoCount;
    KEVENT              RemoveEvent;

    KSPIN_LOCK          RxLock;
    KEVENT              RxDataEvent;
    UCHAR               RxBuf[CDC_RX_RING_SIZE];
    ULONG               RxHead;
    ULONG               RxTail;
    ULONG               RxCount;
    ULONG               RxErrors;
    ULONG               PurgeSeq;
    ULONG               WaitMask;

    PIRP                BulkInIrp;
    PURB                BulkInUrb;
    PUCHAR              BulkInDmaBuf;
    LONG                BulkInIrpRef;
    ULONG               BulkInErrs;
    KEVENT              BulkInStopEvent;
    WORK_QUEUE_ITEM     BulkInWorkItem;
    LONG                BulkInWorkPending;
    KEVENT              BulkInWorkDoneEvent;
} CDC_DEV_EXT, *PCDC_DEV_EXT;

static BOOLEAN CdcAcquireIo(PCDC_DEV_EXT ext) {
    InterlockedIncrement(&ext->IoCount);
    if (ext->Removing) {
        if (InterlockedDecrement(&ext->IoCount) == 0) {
            KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
        }
        return FALSE;
    }
    return TRUE;
}

static VOID CdcReleaseIo(PCDC_DEV_EXT ext) {
    if (InterlockedDecrement(&ext->IoCount) == 0) {
        KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
    }
}

static NTSTATUS CdcSubmitUrbTimeout(PCDC_DEV_EXT ext, PURB urb, ULONG timeoutMs) {
    KEVENT event;
    IO_STATUS_BLOCK iosb;
    PIRP irp;
    PIO_STACK_LOCATION sp;
    NTSTATUS status;
    LARGE_INTEGER due;

    KeInitializeEvent(&event, NotificationEvent, FALSE);
    irp = IoBuildDeviceIoControlRequest(
        IOCTL_INTERNAL_USB_SUBMIT_URB, ext->LowerDevice,
        NULL, 0, NULL, 0, TRUE, &event, &iosb);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;

    sp = IoGetNextIrpStackLocation(irp);
    sp->Parameters.Others.Argument1 = urb;
    status = IoCallDriver(ext->LowerDevice, irp);
    if (status == STATUS_PENDING) {
        if (timeoutMs > 0) {
            due.QuadPart = -(LONGLONG)timeoutMs * 10000LL;
            status = KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, &due);
            if (status == STATUS_TIMEOUT) {
                IoCancelIrp(irp);
                KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
                return STATUS_TIMEOUT;
            }
        } else {
            KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        }
        status = iosb.Status;
    }
    return status;
}

static NTSTATUS CdcSubmitUrb(PCDC_DEV_EXT ext, PURB urb) {
    return CdcSubmitUrbTimeout(ext, urb, 5000);
}

static NTSTATUS CdcApplyLineCoding(PCDC_DEV_EXT ext) {
    struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST urb;
    RtlZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_CLASS_INTERFACE;
    urb.TransferFlags = USBD_TRANSFER_DIRECTION_OUT;
    urb.TransferBufferLength = sizeof(CDC_LINE_CODING);
    urb.TransferBuffer = &ext->LineCoding;
    urb.Request = USB_CDC_REQ_SET_LINE_CODING;
    urb.Value = 0;
    urb.Index = ext->CtrlIfaceNum;
    return CdcSubmitUrb(ext, (PURB)&urb);
}

static NTSTATUS CdcApplyCtrlLines(PCDC_DEV_EXT ext) {
    struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST urb;
    RtlZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_CLASS_INTERFACE;
    urb.TransferFlags = USBD_TRANSFER_DIRECTION_OUT;
    urb.Request = USB_CDC_REQ_SET_CONTROL_LINE_STATE;
    urb.Value = ext->CtrlLines;
    urb.Index = ext->CtrlIfaceNum;
    return CdcSubmitUrb(ext, (PURB)&urb);
}

static NTSTATUS CdcSendBreak(PCDC_DEV_EXT ext, USHORT durationMs) {
    struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST urb;
    RtlZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_CLASS_INTERFACE;
    urb.TransferFlags = USBD_TRANSFER_DIRECTION_OUT;
    urb.Request = USB_CDC_REQ_SEND_BREAK;
    urb.Value = durationMs;
    urb.Index = ext->CtrlIfaceNum;
    return CdcSubmitUrb(ext, (PURB)&urb);
}

static NTSTATUS CdcSelectConfig(PCDC_DEV_EXT ext) {
    struct _URB_CONTROL_DESCRIPTOR_REQUEST descUrb;
    USB_CONFIGURATION_DESCRIPTOR cfgHdr;
    PUSB_CONFIGURATION_DESCRIPTOR fullCfg;
    PUSB_INTERFACE_DESCRIPTOR ctrlIf, dataIf;
    USBD_INTERFACE_LIST_ENTRY ifList[3];
    PURB selUrb;
    NTSTATUS status;
    ULONG i, idx = 0;

    RtlZeroMemory(&descUrb, sizeof(descUrb));
    descUrb.Hdr.Length = sizeof(descUrb);
    descUrb.Hdr.Function = URB_FUNCTION_GET_DESCRIPTOR_FROM_DEVICE;
    descUrb.TransferBufferLength = sizeof(cfgHdr);
    descUrb.TransferBuffer = &cfgHdr;
    descUrb.DescriptorType = USB_CONFIGURATION_DESCRIPTOR_TYPE;
    status = CdcSubmitUrb(ext, (PURB)&descUrb);
    if (!NT_SUCCESS(status) || cfgHdr.wTotalLength < sizeof(cfgHdr)) {
        return NT_SUCCESS(status) ? STATUS_DEVICE_DATA_ERROR : status;
    }

    fullCfg = (PUSB_CONFIGURATION_DESCRIPTOR)W98AllocNonPaged(cfgHdr.wTotalLength);
    if (!fullCfg) return STATUS_INSUFFICIENT_RESOURCES;

    descUrb.TransferBufferLength = cfgHdr.wTotalLength;
    descUrb.TransferBuffer = fullCfg;
    status = CdcSubmitUrb(ext, (PURB)&descUrb);
    if (!NT_SUCCESS(status)) {
        W98Free(fullCfg);
        return status;
    }

    /* Locate CDC Control (class 0x02) and CDC Data (class 0x0A) interfaces */
    ctrlIf = W98UsbdParseConfigurationDescriptorEx(fullCfg, fullCfg, -1, -1, 0x02, -1, -1);
    dataIf = W98UsbdParseConfigurationDescriptorEx(fullCfg, fullCfg, -1, -1, 0x0A, -1, -1);

    RtlZeroMemory(ifList, sizeof(ifList));
    if (ctrlIf) {
        ext->CtrlIfaceNum = ctrlIf->bInterfaceNumber;
        ifList[idx++].InterfaceDescriptor = ctrlIf;
    }
    if (dataIf) {
        ifList[idx++].InterfaceDescriptor = dataIf;
    }
    if (idx == 0) {
        W98Free(fullCfg);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    selUrb = W98UsbdCreateConfigurationRequestEx(fullCfg, ifList);
    if (!selUrb) {
        W98Free(fullCfg);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = CdcSubmitUrb(ext, selUrb);
    if (NT_SUCCESS(status)) {
        ULONG j;
        for (j = 0; j < idx; j++) {
            PUSBD_INTERFACE_INFORMATION info = ifList[j].Interface;
            if (!info) continue;
            for (i = 0; i < info->NumberOfPipes; i++) {
                PUSBD_PIPE_INFORMATION p = &info->Pipes[i];
                if (p->PipeType == UsbdPipeTypeBulk) {
                    if (USB_ENDPOINT_DIRECTION_IN(p->EndpointAddress)) {
                        ext->BulkInPipe = p->PipeHandle;
                        ext->BulkInMaxPkt = p->MaximumPacketSize ? p->MaximumPacketSize : 64;
                        if (ext->BulkInMaxPkt > 512) ext->BulkInMaxPkt = 512;
                    } else {
                        ext->BulkOutPipe = p->PipeHandle;
                    }
                } else if (p->PipeType == UsbdPipeTypeInterrupt) {
                    ext->IntInPipe = p->PipeHandle;
                }
            }
        }
    }

    W98Free(selUrb);
    W98Free(fullCfg);
    return (ext->BulkInPipe && ext->BulkOutPipe) ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static NTSTATUS CdcSubmitBulkIn(PCDC_DEV_EXT ext);

static VOID CdcReleaseBulkInIrpRef(PCDC_DEV_EXT ext, PIRP irp) {
    if (InterlockedDecrement(&ext->BulkInIrpRef) == 0) {
        IoFreeIrp(irp);
        KeSetEvent(&ext->BulkInStopEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID NTAPI CdcBulkInWork(PVOID Context) {
    PCDC_DEV_EXT ext = (PCDC_DEV_EXT)Context;
    KIRQL irql;

    CdcSubmitBulkIn(ext);
    KeAcquireSpinLock(&ext->RxLock, &irql);
    ext->BulkInWorkPending = 0;
    KeSetEvent(&ext->BulkInWorkDoneEvent, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&ext->RxLock, irql);
}

static NTSTATUS NTAPI CdcBulkInCompletion(PDEVICE_OBJECT DevObj, PIRP Irp, PVOID Context) {
    PCDC_DEV_EXT ext = (PCDC_DEV_EXT)Context;
    NTSTATUS status = Irp->IoStatus.Status;
    KIRQL irql;
    BOOLEAN tookSlot = FALSE;
    BOOLEAN queueWork = FALSE;
    UNREFERENCED_PARAMETER(DevObj);

    KeAcquireSpinLock(&ext->RxLock, &irql);
    if (NT_SUCCESS(status) && ext->Started && !ext->Removing && ext->BulkInUrb && ext->BulkInDmaBuf) {
        struct _URB_BULK_OR_INTERRUPT_TRANSFER *urb = &ext->BulkInUrb->UrbBulkOrInterruptTransfer;
        ULONG got = urb->TransferBufferLength;
        ULONG i;

        ext->BulkInErrs = 0;
        for (i = 0; i < got; i++) {
            if (ext->RxCount < CDC_RX_RING_SIZE) {
                ext->RxBuf[ext->RxTail] = ext->BulkInDmaBuf[i];
                ext->RxTail = (ext->RxTail + 1u) % CDC_RX_RING_SIZE;
                ext->RxCount++;
            } else {
                ext->RxErrors |= SERIAL_ERROR_QUEUEOVERRUN;
                break;
            }
        }
        if (ext->RxCount > 0) {
            KeSetEvent(&ext->RxDataEvent, IO_NO_INCREMENT, FALSE);
        }
    } else if (!NT_SUCCESS(status) && ext->Started && !ext->Removing) {
        ext->BulkInErrs++;
    }

    if (ext->BulkInIrp == Irp) {
        ext->BulkInIrp = NULL;
        tookSlot = TRUE;
    }

    if ((NT_SUCCESS(status) || ext->BulkInErrs <= 8u) &&
        ext->Started && !ext->Removing && ext->BulkInWorkPending == 0) {
        ext->BulkInWorkPending = 1;
        KeClearEvent(&ext->BulkInWorkDoneEvent);
        queueWork = TRUE;
    }
    KeReleaseSpinLock(&ext->RxLock, irql);

    /* Drop BulkInIrpRef and free this IRP BEFORE queuing resubmit work */
    if (tookSlot) {
        InterlockedDecrement(&ext->BulkInIrpRef);
    }
    CdcReleaseBulkInIrpRef(ext, Irp);

    if (queueWork) {
        ExInitializeWorkItem(&ext->BulkInWorkItem, CdcBulkInWork, ext);
        ExQueueWorkItem(&ext->BulkInWorkItem, DelayedWorkQueue);
    }

    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS CdcSubmitBulkIn(PCDC_DEV_EXT ext) {
    struct _URB_BULK_OR_INTERRUPT_TRANSFER *urb;
    PIO_STACK_LOCATION sp;
    PIRP irp;
    KIRQL irql;
    NTSTATUS status;

    irp = IoAllocateIrp((CCHAR)(ext->LowerDevice->StackSize + 1), FALSE);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;

    KeAcquireSpinLock(&ext->RxLock, &irql);
    if (!ext->Started || ext->Removing || !ext->BulkInUrb || !ext->BulkInDmaBuf || ext->BulkInIrp != NULL) {
        KeReleaseSpinLock(&ext->RxLock, irql);
        IoFreeIrp(irp);
        return ext->BulkInIrp ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
    }
    KeClearEvent(&ext->BulkInStopEvent);
    ext->BulkInIrpRef = 2; /* 1 for completion, 1 for BulkInIrp pointer slot */
    ext->BulkInIrp = irp;
    KeReleaseSpinLock(&ext->RxLock, irql);

    urb = &ext->BulkInUrb->UrbBulkOrInterruptTransfer;
    RtlZeroMemory(urb, sizeof(*urb));
    urb->Hdr.Length = sizeof(*urb);
    urb->Hdr.Function = URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER;
    urb->PipeHandle = ext->BulkInPipe;
    urb->TransferFlags = USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK;
    urb->TransferBufferLength = ext->BulkInMaxPkt;
    urb->TransferBuffer = ext->BulkInDmaBuf;

    sp = IoGetNextIrpStackLocation(irp);
    sp->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    sp->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    sp->Parameters.Others.Argument1 = ext->BulkInUrb;

    IoSetCompletionRoutine(irp, CdcBulkInCompletion, ext, TRUE, TRUE, TRUE);
    status = IoCallDriver(ext->LowerDevice, irp);
    return (status == STATUS_PENDING) ? STATUS_SUCCESS : status;
}

static NTSTATUS CdcStartBulkIn(PCDC_DEV_EXT ext) {
    if (!ext->BulkInMaxPkt) ext->BulkInMaxPkt = 64;
    ext->BulkInErrs = 0;
    ext->BulkInDmaBuf = (PUCHAR)W98AllocNonPaged(ext->BulkInMaxPkt);
    ext->BulkInUrb = (PURB)W98AllocNonPaged(sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER));
    if (!ext->BulkInDmaBuf || !ext->BulkInUrb) {
        if (ext->BulkInUrb) { W98Free(ext->BulkInUrb); ext->BulkInUrb = NULL; }
        if (ext->BulkInDmaBuf) { W98Free(ext->BulkInDmaBuf); ext->BulkInDmaBuf = NULL; }
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return CdcSubmitBulkIn(ext);
}

static VOID CdcStopBulkIn(PCDC_DEV_EXT ext) {
    KIRQL irql;
    PIRP irp;

    KeAcquireSpinLock(&ext->RxLock, &irql);
    ext->Started = FALSE;
    KeReleaseSpinLock(&ext->RxLock, irql);

    KeWaitForSingleObject(&ext->BulkInWorkDoneEvent, Executive, KernelMode, FALSE, NULL);

    KeAcquireSpinLock(&ext->RxLock, &irql);
    irp = ext->BulkInIrp;
    ext->BulkInIrp = NULL;
    KeReleaseSpinLock(&ext->RxLock, irql);

    if (irp) {
        IoCancelIrp(irp);
        CdcReleaseBulkInIrpRef(ext, irp);
    }
    KeWaitForSingleObject(&ext->BulkInStopEvent, Executive, KernelMode, FALSE, NULL);
    KeWaitForSingleObject(&ext->BulkInWorkDoneEvent, Executive, KernelMode, FALSE, NULL);
    if (ext->BulkInUrb) {
        W98Free(ext->BulkInUrb);
        ext->BulkInUrb = NULL;
    }
    if (ext->BulkInDmaBuf) {
        W98Free(ext->BulkInDmaBuf);
        ext->BulkInDmaBuf = NULL;
    }
}

static ULONG CdcDrainRxRing(PCDC_DEV_EXT ext, PUCHAR dst, ULONG maxLen, PULONG purgeSeqOut) {
    KIRQL irql;
    ULONG copied = 0;

    KeAcquireSpinLock(&ext->RxLock, &irql);
    if (purgeSeqOut) *purgeSeqOut = ext->PurgeSeq;
    while (copied < maxLen && ext->RxCount > 0) {
        dst[copied++] = ext->RxBuf[ext->RxHead];
        ext->RxHead = (ext->RxHead + 1u) % CDC_RX_RING_SIZE;
        ext->RxCount--;
    }
    if (ext->RxCount == 0 && ext->Started && !ext->Removing) {
        KeClearEvent(&ext->RxDataEvent);
    }
    KeReleaseSpinLock(&ext->RxLock, irql);
    return copied;
}

static ULONG CdcComputeTimeoutMs(ULONG mult, ULONG constant, ULONG len) {
    if (mult == 0) return constant;
    if (len > (0xFFFFFFFFu - constant) / mult) return 0xFFFFFFFFu;
    return mult * len + constant;
}

static NTSTATUS NTAPI CdcCreate(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PCDC_DEV_EXT ext = (PCDC_DEV_EXT)DevObj->DeviceExtension;
    if (!CdcAcquireIo(ext)) return W98CompleteIrp(Irp, STATUS_DELETE_PENDING, 0);
    if (ext->Started) {
        ext->CtrlLines = USB_CDC_CTRL_DTR | USB_CDC_CTRL_RTS;
        CdcApplyLineCoding(ext);
        CdcApplyCtrlLines(ext);
    }
    CdcReleaseIo(ext);
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI CdcClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PCDC_DEV_EXT ext = (PCDC_DEV_EXT)DevObj->DeviceExtension;
    if (CdcAcquireIo(ext)) {
        if (ext->Started) {
            ext->CtrlLines = 0;
            CdcApplyCtrlLines(ext);
        }
        CdcReleaseIo(ext);
    }
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI CdcReadWrite(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PCDC_DEV_EXT ext = (PCDC_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    BOOLEAN isRead = (sp->MajorFunction == IRP_MJ_READ);
    ULONG len = isRead ? sp->Parameters.Read.Length : sp->Parameters.Write.Length;
    PUCHAR buf = (PUCHAR)Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG transferred = 0;

    if (!CdcAcquireIo(ext)) return W98CompleteIrp(Irp, STATUS_DELETE_PENDING, 0);
    if (!ext->Started) {
        CdcReleaseIo(ext);
        return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);
    }
    if (len == 0) {
        CdcReleaseIo(ext);
        return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
    }

    if (isRead) {
        SERIAL_TIMEOUTS_W98 to = ext->Timeouts;
        BOOLEAN immediateOnly = (to.ReadIntervalTimeout == 0xFFFFFFFFu &&
                                 to.ReadTotalTimeoutMultiplier == 0 &&
                                 to.ReadTotalTimeoutConstant == 0);
        BOOLEAN hasTotal = (to.ReadTotalTimeoutMultiplier != 0 || to.ReadTotalTimeoutConstant != 0);
        ULONG totalMs = hasTotal ? CdcComputeTimeoutMs(to.ReadTotalTimeoutMultiplier,
                                                       to.ReadTotalTimeoutConstant, len)
                                 : 0;
        ULONG startSeq = 0;
        LARGE_INTEGER deadline, now, waitDue;
        BOOLEAN useDeadline = FALSE;

        transferred = CdcDrainRxRing(ext, buf, len, &startSeq);
        if (!immediateOnly && transferred < len) {
            if (to.ReadIntervalTimeout == 0xFFFFFFFFu &&
                to.ReadTotalTimeoutMultiplier == 0xFFFFFFFFu &&
                to.ReadTotalTimeoutConstant > 0 &&
                to.ReadTotalTimeoutConstant < 0xFFFFFFFFu) {
                totalMs = to.ReadTotalTimeoutConstant;
                hasTotal = TRUE;
            }
            if (hasTotal) {
                KeQuerySystemTime(&now);
                deadline.QuadPart = now.QuadPart + (LONGLONG)totalMs * 10000LL;
                useDeadline = TRUE;
            }

            while (transferred < len) {
                PLARGE_INTEGER pWait = NULL;
                LARGE_INTEGER ivDue;
                ULONG curSeq = startSeq;
                ULONG got;

                if (!ext->Started || ext->Removing) {
                    status = STATUS_CANCELLED;
                    break;
                }
                {
                    KIRQL irql;
                    KeAcquireSpinLock(&ext->RxLock, &irql);
                    curSeq = ext->PurgeSeq;
                    KeReleaseSpinLock(&ext->RxLock, irql);
                    if (curSeq != startSeq) {
                        status = STATUS_CANCELLED;
                        break;
                    }
                }

                /* Stop once data is buffered unless caller specified interval/total wait */
                if (transferred > 0 && to.ReadIntervalTimeout == 0 && !hasTotal) {
                    break;
                }
                if (transferred > 0 && to.ReadIntervalTimeout == 0xFFFFFFFFu &&
                    to.ReadTotalTimeoutMultiplier == 0xFFFFFFFFu) {
                    break;
                }

                if (transferred > 0 && to.ReadIntervalTimeout > 0 &&
                    to.ReadIntervalTimeout < 0xFFFFFFFFu) {
                    ivDue.QuadPart = -(LONGLONG)to.ReadIntervalTimeout * 10000LL;
                    waitDue = ivDue;
                    pWait = &waitDue;
                }
                if (useDeadline) {
                    KeQuerySystemTime(&now);
                    if (now.QuadPart >= deadline.QuadPart) {
                        break;
                    }
                    {
                        LARGE_INTEGER rem;
                        rem.QuadPart = now.QuadPart - deadline.QuadPart; /* negative */
                        if (!pWait || rem.QuadPart > waitDue.QuadPart) {
                            waitDue = rem;
                            pWait = &waitDue;
                        }
                    }
                }

                status = KeWaitForSingleObject(&ext->RxDataEvent, Executive, KernelMode, FALSE, pWait);
                if (!ext->Started || ext->Removing) {
                    status = STATUS_CANCELLED;
                    break;
                }
                if (status == STATUS_TIMEOUT) {
                    break;
                }

                got = CdcDrainRxRing(ext, buf + transferred, len - transferred, &curSeq);
                if (curSeq != startSeq) {
                    status = STATUS_CANCELLED;
                    break;
                }
                transferred += got;
            }
        }

        if (status == STATUS_CANCELLED) {
            transferred = 0;
        } else if (transferred > 0) {
            status = STATUS_SUCCESS;
        } else if (immediateOnly || status == STATUS_TIMEOUT || useDeadline) {
            status = immediateOnly ? STATUS_SUCCESS : STATUS_TIMEOUT;
        }
    } else {
        struct _URB_BULK_OR_INTERRUPT_TRANSFER urb;
        ULONG writeMs = CdcComputeTimeoutMs(ext->Timeouts.WriteTotalTimeoutMultiplier,
                                            ext->Timeouts.WriteTotalTimeoutConstant, len);
        RtlZeroMemory(&urb, sizeof(urb));
        urb.Hdr.Length = sizeof(urb);
        urb.Hdr.Function = URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER;
        urb.PipeHandle = ext->BulkOutPipe;
        urb.TransferFlags = USBD_TRANSFER_DIRECTION_OUT;
        urb.TransferBufferLength = len;
        urb.TransferBuffer = buf;

        status = CdcSubmitUrbTimeout(ext, (PURB)&urb, writeMs);
        transferred = NT_SUCCESS(status) ? urb.TransferBufferLength : 0;
    }

    CdcReleaseIo(ext);
    return W98CompleteIrp(Irp, status, transferred);
}

static NTSTATUS NTAPI CdcDeviceControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PCDC_DEV_EXT ext = (PCDC_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    PVOID buf = Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR info = 0;

    if (!CdcAcquireIo(ext)) return W98CompleteIrp(Irp, STATUS_DELETE_PENDING, 0);
    if (!ext->Started) {
        CdcReleaseIo(ext);
        return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);
    }

    switch (code) {
    case IOCTL_SERIAL_SET_BAUD_RATE:
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(ULONG)) {
            ext->LineCoding.dwDTERate = *(PULONG)buf;
            status = CdcApplyLineCoding(ext);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_SET_QUEUE_SIZE:
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(SERIAL_QUEUE_SIZE_W98)) {
            status = STATUS_SUCCESS;
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_SET_BREAK_ON:
        status = CdcSendBreak(ext, 0xFFFFu);
        break;
    case IOCTL_SERIAL_SET_BREAK_OFF:
        status = CdcSendBreak(ext, 0u);
        break;
    case IOCTL_SERIAL_GET_WAIT_MASK:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(ULONG)) {
            *(PULONG)buf = ext->WaitMask;
            info = sizeof(ULONG);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_SET_WAIT_MASK:
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(ULONG)) {
            ext->WaitMask = *(PULONG)buf;
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_GET_PROPERTIES:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(SERIAL_COMMPROP_W98)) {
            SERIAL_COMMPROP_W98 *cp = (SERIAL_COMMPROP_W98 *)buf;
            RtlZeroMemory(cp, sizeof(*cp));
            cp->PacketLength = sizeof(SERIAL_COMMPROP_W98);
            cp->PacketVersion = 2;
            cp->ServiceMask = SERIAL_SP_SERIALCOMM;
            cp->MaxTxQueue = 4096u;
            cp->MaxRxQueue = CDC_RX_RING_SIZE;
            cp->MaxBaud = SERIAL_BAUD_USER;
            cp->ProvSubType = SERIAL_PST_RS232;
            cp->ProvCapabilities = 0x0000007Fu;
            cp->SettableParams = 0x0000003Fu;
            cp->SettableBaud = 0x1000FFFFu;
            cp->SettableData = 0x000Fu;
            cp->SettableStopParity = 0x1F07u;
            cp->CurrentTxQueue = 4096u;
            cp->CurrentRxQueue = CDC_RX_RING_SIZE;
            info = sizeof(SERIAL_COMMPROP_W98);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_GET_BAUD_RATE:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(ULONG)) {
            *(PULONG)buf = ext->LineCoding.dwDTERate;
            info = sizeof(ULONG);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_SET_LINE_CONTROL:
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(SERIAL_LINE_CONTROL_W98)) {
            SERIAL_LINE_CONTROL_W98 *lc = (SERIAL_LINE_CONTROL_W98 *)buf;
            ext->LineCoding.bCharFormat = lc->StopBits;
            ext->LineCoding.bParityType = lc->Parity;
            ext->LineCoding.bDataBits = lc->WordLength;
            status = CdcApplyLineCoding(ext);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_GET_LINE_CONTROL:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(SERIAL_LINE_CONTROL_W98)) {
            SERIAL_LINE_CONTROL_W98 *lc = (SERIAL_LINE_CONTROL_W98 *)buf;
            lc->StopBits = ext->LineCoding.bCharFormat;
            lc->Parity = ext->LineCoding.bParityType;
            lc->WordLength = ext->LineCoding.bDataBits;
            info = sizeof(SERIAL_LINE_CONTROL_W98);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_SET_DTR:
        ext->CtrlLines |= USB_CDC_CTRL_DTR; status = CdcApplyCtrlLines(ext); break;
    case IOCTL_SERIAL_CLR_DTR:
        ext->CtrlLines &= ~USB_CDC_CTRL_DTR; status = CdcApplyCtrlLines(ext); break;
    case IOCTL_SERIAL_SET_RTS:
        ext->CtrlLines |= USB_CDC_CTRL_RTS; status = CdcApplyCtrlLines(ext); break;
    case IOCTL_SERIAL_CLR_RTS:
        ext->CtrlLines &= ~USB_CDC_CTRL_RTS; status = CdcApplyCtrlLines(ext); break;
    case IOCTL_SERIAL_SET_TIMEOUTS:
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(SERIAL_TIMEOUTS_W98)) {
            RtlCopyMemory(&ext->Timeouts, buf, sizeof(SERIAL_TIMEOUTS_W98));
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_GET_TIMEOUTS:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(SERIAL_TIMEOUTS_W98)) {
            RtlCopyMemory(buf, &ext->Timeouts, sizeof(SERIAL_TIMEOUTS_W98));
            info = sizeof(SERIAL_TIMEOUTS_W98);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_SET_CHARS:
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(SERIAL_CHARS_W98)) {
            RtlCopyMemory(&ext->Chars, buf, sizeof(SERIAL_CHARS_W98));
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_GET_CHARS:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(SERIAL_CHARS_W98)) {
            RtlCopyMemory(buf, &ext->Chars, sizeof(SERIAL_CHARS_W98));
            info = sizeof(SERIAL_CHARS_W98);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_SET_HANDFLOW:
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(SERIAL_HANDFLOW_W98)) {
            RtlCopyMemory(&ext->HandFlow, buf, sizeof(SERIAL_HANDFLOW_W98));
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_GET_HANDFLOW:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(SERIAL_HANDFLOW_W98)) {
            RtlCopyMemory(buf, &ext->HandFlow, sizeof(SERIAL_HANDFLOW_W98));
            info = sizeof(SERIAL_HANDFLOW_W98);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_GET_MODEMSTATUS:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(ULONG)) {
            *(PULONG)buf = SERIAL_CTS_STATE | SERIAL_DSR_STATE | SERIAL_DCD_STATE;
            info = sizeof(ULONG);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_GET_DTRRTS:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(ULONG)) {
            ULONG bits = 0;
            if (ext->CtrlLines & USB_CDC_CTRL_DTR) bits |= SERIAL_DTR_STATE;
            if (ext->CtrlLines & USB_CDC_CTRL_RTS) bits |= SERIAL_RTS_STATE;
            *(PULONG)buf = bits;
            info = sizeof(ULONG);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_GET_COMMSTATUS:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(SERIAL_STATUS_W98)) {
            SERIAL_STATUS_W98 *st = (SERIAL_STATUS_W98 *)buf;
            KIRQL irql;
            RtlZeroMemory(st, sizeof(*st));
            KeAcquireSpinLock(&ext->RxLock, &irql);
            st->Errors = ext->RxErrors;
            ext->RxErrors = 0;
            st->AmountInInQueue = ext->RxCount;
            KeReleaseSpinLock(&ext->RxLock, irql);
            info = sizeof(SERIAL_STATUS_W98);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    case IOCTL_SERIAL_PURGE:
        if (sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(ULONG)) {
            ULONG mask = *(PULONG)buf;
            KIRQL irql;
            KeAcquireSpinLock(&ext->RxLock, &irql);
            if (mask & SERIAL_PURGE_RXCLEAR) {
                ext->RxHead = 0;
                ext->RxTail = 0;
                ext->RxCount = 0;
                KeClearEvent(&ext->RxDataEvent);
            }
            if (mask & SERIAL_PURGE_RXABORT) {
                ext->PurgeSeq++;
                KeSetEvent(&ext->RxDataEvent, IO_NO_INCREMENT, FALSE);
            }
            KeReleaseSpinLock(&ext->RxLock, irql);
        } else status = STATUS_BUFFER_TOO_SMALL;
        break;
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
    CdcReleaseIo(ext);
    return W98CompleteIrp(Irp, status, info);
}

static NTSTATUS NTAPI CdcPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PCDC_DEV_EXT ext = (PCDC_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        status = W98ForwardIrpSynchronous(ext->LowerDevice, Irp);
        if (NT_SUCCESS(status)) {
            status = CdcSelectConfig(ext);
            if (NT_SUCCESS(status)) {
                ext->LineCoding.dwDTERate = 115200;
                ext->LineCoding.bCharFormat = 0;
                ext->LineCoding.bParityType = 0;
                ext->LineCoding.bDataBits = 8;
                ext->CtrlLines = USB_CDC_CTRL_DTR | USB_CDC_CTRL_RTS;
                CdcApplyLineCoding(ext);
                CdcApplyCtrlLines(ext);
                ext->Started = TRUE;
                status = CdcStartBulkIn(ext);
                if (!NT_SUCCESS(status)) {
                    CdcStopBulkIn(ext);
                }
            }
        }
        return W98CompleteIrp(Irp, status, 0);
    case IRP_MN_STOP_DEVICE:
        ext->Started = FALSE;
        KeSetEvent(&ext->RxDataEvent, IO_NO_INCREMENT, FALSE);
        CdcStopBulkIn(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case IRP_MN_SURPRISE_REMOVAL:
        ext->Removing = TRUE;
        ext->Started = FALSE;
        KeSetEvent(&ext->RxDataEvent, IO_NO_INCREMENT, FALSE);
        CdcStopBulkIn(ext);
#ifdef WIN2K
        if (ext->IfSymLinkValid) {
            IoSetDeviceInterfaceState(&ext->IfSymLink, FALSE);
        }
        if (ext->SerialMapWritten) {
            RtlDeleteRegistryValue(RTL_REGISTRY_DEVICEMAP, L"SERIALCOMM", L"\\Device\\RP2040COM");
            ext->SerialMapWritten = FALSE;
        }
#endif
        if (ext->SymLinkCreated) {
            IoDeleteSymbolicLink(&ext->SymLink);
            ext->SymLinkCreated = FALSE;
        }
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);
    case IRP_MN_REMOVE_DEVICE:
        ext->Removing = TRUE;
        ext->Started = FALSE;
        KeSetEvent(&ext->RxDataEvent, IO_NO_INCREMENT, FALSE);
        CdcStopBulkIn(ext);
        CdcReleaseIo(ext);
        KeWaitForSingleObject(&ext->RemoveEvent, Executive, KernelMode, FALSE, NULL);
#ifdef WIN2K
        if (ext->IfSymLinkValid) {
            IoSetDeviceInterfaceState(&ext->IfSymLink, FALSE);
            RtlFreeUnicodeString(&ext->IfSymLink);
            ext->IfSymLinkValid = FALSE;
        }
        if (ext->SerialMapWritten) {
            RtlDeleteRegistryValue(RTL_REGISTRY_DEVICEMAP, L"SERIALCOMM", L"\\Device\\RP2040COM");
            ext->SerialMapWritten = FALSE;
        }
#endif
        if (ext->SymLinkCreated) {
            IoDeleteSymbolicLink(&ext->SymLink);
            ext->SymLinkCreated = FALSE;
        }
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

static NTSTATUS NTAPI CdcPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98DefaultPower(((PCDC_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI CdcAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo) {
    UNICODE_STRING devName, symLink;
    PDEVICE_OBJECT fdo = NULL;
    PCDC_DEV_EXT ext;
    NTSTATUS status;

    RtlInitUnicodeString(&devName, L"\\Device\\RP2040COM");
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\COM5");
    status = IoCreateDevice(DriverObject, sizeof(CDC_DEV_EXT), &devName,
                            FILE_DEVICE_SERIAL_PORT, 0, TRUE, &fdo);
    if (!NT_SUCCESS(status)) return status;

    ext = (PCDC_DEV_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(CDC_DEV_EXT));
    ext->Self = fdo;
    ext->SymLink = symLink;
    ext->IoCount = 1;
    ext->Chars.XonChar = 0x11;
    ext->Chars.XoffChar = 0x13;
    ext->HandFlow.XonLimit = 128;
    ext->HandFlow.XoffLimit = 128;
    KeInitializeEvent(&ext->RemoveEvent, NotificationEvent, FALSE);
    KeInitializeSpinLock(&ext->RxLock);
    KeInitializeEvent(&ext->RxDataEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&ext->BulkInStopEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&ext->BulkInWorkDoneEvent, NotificationEvent, TRUE);

    ext->LowerDevice = IoAttachDeviceToDeviceStack(fdo, Pdo);
    if (!ext->LowerDevice) { IoDeleteDevice(fdo); return STATUS_NO_SUCH_DEVICE; }
    if (NT_SUCCESS(IoCreateSymbolicLink(&symLink, &devName))) {
        ext->SymLinkCreated = TRUE;
    }
#ifdef WIN2K
    {
        static const GUID kComPortGuid =
            { 0x86E0D1E0, 0x8089, 0x11D0, { 0x9C, 0xE4, 0x08, 0x00, 0x3E, 0x30, 0x1F, 0x73 } };
        if (NT_SUCCESS(IoRegisterDeviceInterface(Pdo, &kComPortGuid, NULL, &ext->IfSymLink))) {
            ext->IfSymLinkValid = TRUE;
            IoSetDeviceInterfaceState(&ext->IfSymLink, TRUE);
        }
        if (NT_SUCCESS(RtlWriteRegistryValue(RTL_REGISTRY_DEVICEMAP, L"SERIALCOMM",
                                             L"\\Device\\RP2040COM", REG_SZ,
                                             L"COM5", sizeof(L"COM5")))) {
            ext->SerialMapWritten = TRUE;
        }
    }
#endif
    fdo->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI CdcCleanup(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PCDC_DEV_EXT ext = (PCDC_DEV_EXT)DevObj->DeviceExtension;
    KIRQL oldIrql;
    KeAcquireSpinLock(&ext->RxLock, &oldIrql);
    ext->PurgeSeq++;
    KeReleaseSpinLock(&ext->RxLock, oldIrql);
    KeSetEvent(&ext->RxDataEvent, IO_NO_INCREMENT, FALSE);
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI CdcSystemControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    return W98PassDownIrp(((PCDC_DEV_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static VOID NTAPI CdcUnload(PDRIVER_OBJECT DriverObject) { UNREFERENCED_PARAMETER(DriverObject); }

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverExtension->AddDevice = CdcAddDevice;
    DriverObject->DriverUnload = CdcUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = CdcCreate;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = CdcClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = CdcCleanup;
    DriverObject->MajorFunction[IRP_MJ_READ] = CdcReadWrite;
    DriverObject->MajorFunction[IRP_MJ_WRITE] = CdcReadWrite;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = CdcDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = CdcPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = CdcPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = CdcSystemControl;
    return STATUS_SUCCESS;
}
