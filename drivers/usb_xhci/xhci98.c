/*
 * xhci98.c - Windows 98 / 98SE Monolithic WDM xHCI 1.2 USB Host Stack
 *
 * Hardware: PCI\VEN_8086&DEV_54ED (Intel Alder Lake-N PCH USB 3.2 xHCI)
 * Core:     common/hwcore/xhci_core.c + common/hwcore/osal_win98.c
 *
 * Architecture:
 *   Windows 98 has no xHCI support and its internal USBD/USBHUB host-controller
 *   interface is undocumented. xhci98.sys is therefore a self-contained monolithic
 *   USB bus driver: it drives xHCI hardware, enumerates root and external hub
 *   trees (up to 5 tiers) via xhci_core, and creates a child PDO per USB device
 *   (and per interface for composite devices with bDeviceClass==0 &&
 *   bNumInterfaces>1). Standard Win98 USB class/function drivers (inbox
 *   hidusb.sys, usbsto98.sys, r8153_98.sys, rpcdc98.sys) bind to these
 *   PDOs by HardwareID/CompatibleID and submit standard URBs via
 *   IOCTL_INTERNAL_USB_SUBMIT_URB.
 */

#include "../../common/win98_wdm.h"
#include <usbdi.h>
#include "xhci_core.h"

/* Diagnostic FDO IOCTLs (preserved from earlier monitor driver) */
#define IOCTL_XHCI_INFO         CTL_CODE(FILE_DEVICE_UNKNOWN, 0x870, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_XHCI_PORT_STATUS  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x871, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define XHCI_PIPE_MAGIC         0x50495045u /* 'PIPE' */
#define XHCI_MAX_PDOS           128
#define XHCI_HOTPLUG_PERIOD_MS  1000
#define XHCI_POLL_PERIOD_MS     4

#ifndef USBD_PORT_ENABLED
#define USBD_PORT_ENABLED       0x00000001u
#endif
#ifndef USBD_PORT_CONNECTED
#define USBD_PORT_CONNECTED     0x00000002u
#endif

typedef struct _XHCI_INFO_RESP {
    USHORT HciVersion;
    UCHAR  MaxSlots;
    UCHAR  MaxPorts;
    ULONG  UsbCmd;
    ULONG  UsbSts;
    ULONG  EventsProcessed;
} XHCI_INFO_RESP, *PXHCI_INFO_RESP;

typedef struct _XHCI_PORT_REQ {
    ULONG PortIndex;
    ULONG PortSc;
} XHCI_PORT_REQ, *PXHCI_PORT_REQ;

struct _XHCI_FDO_EXT;
struct _XHCI_PDO_EXT;

/* Common header distinguishing FDO vs child USB device/interface PDO */
typedef struct _XHCI_COMMON_EXT {
    BOOLEAN                IsPdo;
    struct _XHCI_FDO_EXT  *Fdo;
} XHCI_COMMON_EXT, *PXHCI_COMMON_EXT;

typedef struct _XHCI_PIPE_OBJ {
    ULONG   Magic;
    BOOLEAN Active;
    UCHAR   SlotId;
    UCHAR   Dci;
    UCHAR   EndpointAddress;
    UCHAR   TransferType;
    UCHAR   Interval;
    UCHAR   InterfaceNumber;
    UCHAR   AlternateSetting;
    USHORT  MaxPacketSize;
    USHORT  RawMaxPacketSize;
    UCHAR   SsMaxBurst;
    UCHAR   SsMult;
    USHORT  SsBytesPerInt;
} XHCI_PIPE_OBJ, *PXHCI_PIPE_OBJ;

typedef struct _XHCI_PDO_EXT {
    XHCI_COMMON_EXT  Common;
    PDEVICE_OBJECT   Self;
    BOOLEAN          Present;
    BOOLEAN          Seen;       /* Still attached on bus */
    BOOLEAN          Removed;       /* PnP REMOVE received */
    BOOLEAN          Started;
    BOOLEAN          IsHub;
    BOOLEAN          IsComposite;   /* Single interface of a composite device */
    UCHAR            SlotId;
    ULONG            DevGen;        /* Matches xhci_device_t.dev_gen */
    UCHAR            InterfaceNumber;
    UCHAR            Tier;
    UCHAR            PortPath[XHCI_MAX_HUB_TIERS + 1];

    /* Cached descriptors / IDs captured at enumeration */
    USHORT           VendorId;
    USHORT           ProductId;
    USHORT           BcdDevice;
    UCHAR            DevClass;
    UCHAR            DevSubClass;
    UCHAR            DevProtocol;
    UCHAR            IfClass;
    UCHAR            IfSubClass;
    UCHAR            IfProtocol;
    UCHAR            ActiveConfig;

    /* Synthesized single-interface config descriptor for composite PDOs */
    PUCHAR           SynthCfgDesc;
    USHORT           SynthCfgLen;

    /* Active pipes for this PDO */
    XHCI_PIPE_OBJ    Pipes[XHCI_MAX_EPS];
} XHCI_PDO_EXT, *PXHCI_PDO_EXT;

typedef struct _XHCI_PENDING_REQ {
    LIST_ENTRY            DoneLink;
    struct _XHCI_FDO_EXT *Fdo;
    PXHCI_PDO_EXT         Pdo;
    PIRP                  Irp;
    PURB                  Urb;
    xhci_td_t            *Td;
    PULONG                UrbLenField;
    ULONG                 TransferFlags;
    BOOLEAN               IsCtrl;
    BOOLEAN               Completed;
    BOOLEAN               CancelCleared;
    BOOLEAN               ReadyForCancelComplete;
    NTSTATUS              FinalStatus;
    USBD_STATUS           FinalUsbdStatus;
    ULONG                 ActualLen;
} XHCI_PENDING_REQ, *PXHCI_PENDING_REQ;

typedef struct _XHCI_FDO_EXT {
    XHCI_COMMON_EXT   Common;
    PDEVICE_OBJECT    Self;
    PDEVICE_OBJECT    Pdo;          /* PCI PDO */
    PDEVICE_OBJECT    LowerDevice;
    UNICODE_STRING    SymLink;

    PUCHAR            MmioBase;
    ULONG             MmioLength;
    BOOLEAN           Takeover;
#ifdef WIN2K
    BOOLEAN           BootUsbStorage;
#endif
    BOOLEAN           Started;
    BOOLEAN           Stopping;

    /* Passive-mode cached caps (when Takeover == FALSE) */
    USHORT            PassiveVersion;
    UCHAR             PassiveMaxSlots;
    UCHAR             PassiveMaxPorts;
    PUCHAR            PassiveOpBase;

    /* Portable xHCI core */
    xhci_ctrl_t       Hc;

    /* Synchronization */
    KSPIN_LOCK        Lock;
    KMUTEX            EnumMutex;    /* Serializes PASSIVE_LEVEL sync core ops */
    KEVENT            WakeEvent;    /* Signaled by DPC to wake sync waiters */
    KIRQL             LockHeldIrql;
    BOOLEAN           YieldCanDropLock;

    /* Completed async transfer IRPs waiting to be completed outside Lock */
    LIST_ENTRY        DoneIrpList;

    /* Interrupt & DPC (plus polling timer fallback if IRQ unavailable) */
    PKINTERRUPT       InterruptObj;
    KDPC              EvtDpc;
    KTIMER            PollTimer;
    KDPC              PollDpc;
    BOOLEAN           PollingMode;

    /* Hot-plug timer + work item */
    KTIMER            HotplugTimer;
    KDPC              HotplugDpc;
    WORK_QUEUE_ITEM   HotplugWork;
    LONG              HotplugQueued;
    KEVENT            HotplugIdleEvent;
    LONG              PendingPipeResetWork;
    KEVENT            PipeResetDoneEvent;
    LONG              ActiveDpcs;
    KEVENT            DpcIdleEvent;

    /* Child PDO table */
    PDEVICE_OBJECT    Pdos[XHCI_MAX_PDOS];
    ULONG             NumPdos;
} XHCI_FDO_EXT, *PXHCI_FDO_EXT;

/* ---- Win98-safe helpers (zero CRT/XP imports) --------------------------- */

static PVOID W98GetMdlVa(PMDL Mdl) {
    if (!Mdl) return NULL;
    if (Mdl->MdlFlags & (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL)) {
        return Mdl->MappedSystemVa;
    }
#ifdef WIN2K
    return MmMapLockedPagesSpecifyCache(Mdl, KernelMode, MmCached, NULL, FALSE, NormalPagePriority);
#else
    return MmMapLockedPages(Mdl, KernelMode);
#endif
}

static PVOID W98GetUrbBuffer(PVOID TransferBuffer, PMDL TransferBufferMDL) {
    if (TransferBuffer) return TransferBuffer;
    if (TransferBufferMDL) return W98GetMdlVa(TransferBufferMDL);
    return NULL;
}

static ULONG W98AppendWStr(WCHAR *dst, ULONG pos, ULONG cap, const WCHAR *src) {
    while (*src && pos + 1 < cap) {
        dst[pos++] = *src++;
    }
    dst[pos] = L'\0';
    return pos;
}

static ULONG W98AppendHex(WCHAR *dst, ULONG pos, ULONG cap, ULONG val, ULONG digits) {
    static const WCHAR hex[] = L"0123456789ABCDEF";
    ULONG i;
    for (i = 0; i < digits && pos + 1 < cap; i++) {
        ULONG shift = (digits - 1u - i) * 4u;
        dst[pos++] = hex[(val >> shift) & 0xFu];
    }
    dst[pos] = L'\0';
    return pos;
}

static USBD_STATUS XhciCompToUsbdStatus(uint8_t comp, ULONG transferFlags, BOOLEAN isCtrl) {
    switch (comp) {
    case XHCI_COMP_SUCCESS:
        return USBD_STATUS_SUCCESS;
    case XHCI_COMP_SHORT_PACKET:
        if (isCtrl || (transferFlags & USBD_SHORT_TRANSFER_OK)) {
            return USBD_STATUS_SUCCESS;
        }
        return USBD_STATUS_ERROR_SHORT_TRANSFER;
    case XHCI_COMP_STALL:
        return USBD_STATUS_STALL_PID;
    case XHCI_COMP_BABBLE:
        return USBD_STATUS_BABBLE_DETECTED;
    case XHCI_COMP_DATA_BUF_ERR:
        return USBD_STATUS_DATA_BUFFER_ERROR;
    case XHCI_COMP_USB_TX_ERR:
    case XHCI_COMP_SPLIT_TX_ERR:
        return USBD_STATUS_XACT_ERROR;
    case XHCI_COMP_CANCELLED:
        return USBD_STATUS_CANCELED;
    case XHCI_COMP_DEV_GONE:
        return USBD_STATUS_DEVICE_GONE;
    case XHCI_COMP_TIMEOUT:
        return USBD_STATUS_TIMEOUT;
    default:
        return USBD_STATUS_INTERNAL_HC_ERROR;
    }
}

static NTSTATUS UsbdToNtStatus(USBD_STATUS us) {
    if (USBD_SUCCESS(us)) return STATUS_SUCCESS;
    if (us == USBD_STATUS_CANCELED) return STATUS_CANCELLED;
    if (us == USBD_STATUS_DEVICE_GONE) return STATUS_DEVICE_NOT_CONNECTED;
    if (us == USBD_STATUS_TIMEOUT) return STATUS_IO_TIMEOUT;
    if (us == USBD_STATUS_INVALID_PARAMETER || us == USBD_STATUS_INVALID_PIPE_HANDLE) {
        return STATUS_INVALID_PARAMETER;
    }
    if (us == USBD_STATUS_NOT_SUPPORTED || us == USBD_STATUS_INVALID_URB_FUNCTION) {
        return STATUS_NOT_SUPPORTED;
    }
    if (us == USBD_STATUS_INSUFFICIENT_RESOURCES) return STATUS_INSUFFICIENT_RESOURCES;
    return STATUS_UNSUCCESSFUL;
}

/* ---- Forward declarations ----------------------------------------------- */
static VOID XhciDrainCompletedIrps(PXHCI_FDO_EXT ext);
static VOID NTAPI XhciCancelIrp(PDEVICE_OBJECT DevObj, PIRP Irp);
static VOID XhciSyncPdoList(PXHCI_FDO_EXT ext);
static VOID XhciCleanup(PXHCI_FDO_EXT ext, BOOLEAN isRemove);

/* ---- Spinlock + Sync Yield Helpers -------------------------------------- */

static VOID XhciAcquireSyncCoreLock(PXHCI_FDO_EXT ext) {
    KeAcquireSpinLock(&ext->Lock, &ext->LockHeldIrql);
    ext->YieldCanDropLock = (ext->LockHeldIrql == PASSIVE_LEVEL) ? TRUE : FALSE;
}

static VOID XhciReleaseSyncCoreLock(PXHCI_FDO_EXT ext) {
    KIRQL oldIrql = ext->LockHeldIrql;
    ext->YieldCanDropLock = FALSE;
    KeReleaseSpinLock(&ext->Lock, oldIrql);
    XhciDrainCompletedIrps(ext);
}

static void XhciDropLockForDma(void *ctx, uintptr_t *saved) {
    PXHCI_FDO_EXT ext = (PXHCI_FDO_EXT)ctx;
    if (ext->YieldCanDropLock && ext->LockHeldIrql == PASSIVE_LEVEL) {
        KIRQL oldIrql = ext->LockHeldIrql;
        ext->YieldCanDropLock = FALSE;
        KeReleaseSpinLock(&ext->Lock, oldIrql);
        *saved = 1;
    } else {
        *saved = 0;
    }
}

static void XhciReacquireLockAfterDma(void *ctx, uintptr_t saved) {
    PXHCI_FDO_EXT ext = (PXHCI_FDO_EXT)ctx;
    if (saved) {
        KeAcquireSpinLock(&ext->Lock, &ext->LockHeldIrql);
        ext->YieldCanDropLock = (ext->LockHeldIrql == PASSIVE_LEVEL) ? TRUE : FALSE;
    }
}

/* Called by xhci_core during synchronous waits (enum, config, hub ops, reset) */
static uint32_t XhciWin98Yield(void *ctx, uint32_t us) {
    PXHCI_FDO_EXT ext = (PXHCI_FDO_EXT)ctx;
    LARGE_INTEGER t0, t1;

    KeQuerySystemTime(&t0);
    xhci_handle_events(&ext->Hc);

    if (ext->YieldCanDropLock && ext->LockHeldIrql == PASSIVE_LEVEL) {
        LARGE_INTEGER timeout;
        KIRQL oldIrql = ext->LockHeldIrql;

        ext->YieldCanDropLock = FALSE;
        KeClearEvent(&ext->WakeEvent);
        KeReleaseSpinLock(&ext->Lock, oldIrql);

        XhciDrainCompletedIrps(ext);

        if (us >= 1000u) {
            timeout.QuadPart = -((LONGLONG)us * 10LL);
            KeDelayExecutionThread(KernelMode, FALSE, &timeout);
        } else {
            /* Wake immediately when DPC signals WakeEvent, fallback 1ms */
            timeout.QuadPart = -10000LL;
            KeWaitForSingleObject(&ext->WakeEvent, Executive, KernelMode, FALSE, &timeout);
        }

        KeAcquireSpinLock(&ext->Lock, &ext->LockHeldIrql);
        ext->YieldCanDropLock = (ext->LockHeldIrql == PASSIVE_LEVEL) ? TRUE : FALSE;
        xhci_handle_events(&ext->Hc);
    } else {
        uint32_t rem = us;
        while (rem > 50u) {
            KeStallExecutionProcessor(50);
            rem -= 50u;
        }
        if (rem) KeStallExecutionProcessor(rem);
        xhci_handle_events(&ext->Hc);
    }

    KeQuerySystemTime(&t1);
    {
        LONGLONG diff100ns = t1.QuadPart - t0.QuadPart;
        if (diff100ns > (LONGLONG)us * 10LL) {
            ULONG d32 = (diff100ns > 10000000LL) ? 10000000u : (ULONG)diff100ns;
            uint32_t elapsedUs = (uint32_t)(d32 / 10u);
            return (elapsedUs > us) ? elapsedUs : us;
        }
    }
    return us;
}

/* ---- Async Transfer Completion & Cancellation --------------------------- */

static void XhciAsyncTransferDone(void *ctx, uint8_t comp_code, uint32_t actual_len) {
    PXHCI_PENDING_REQ req = (PXHCI_PENDING_REQ)ctx;
    PXHCI_FDO_EXT fdo;
    USBD_STATUS us;

    if (!req || req->Completed) return;
    fdo = req->Fdo;

    us = XhciCompToUsbdStatus(comp_code, req->TransferFlags, req->IsCtrl);
    req->Completed       = TRUE;
    req->Td              = NULL;
    req->ActualLen       = actual_len;
    req->FinalUsbdStatus = us;
    req->FinalStatus     = UsbdToNtStatus(us);

    /* Never call IoCompleteRequest while holding fdo->Lock! Queue for drain. */
    InsertTailList(&fdo->DoneIrpList, &req->DoneLink);
}

/* Complete all finished async IRPs AFTER dropping fdo->Lock */
static VOID XhciDrainCompletedIrps(PXHCI_FDO_EXT ext) {
    for (;;) {
        KIRQL oldIrql;
        PLIST_ENTRY entry;
        PXHCI_PENDING_REQ req;
        PIRP irp;
        PDRIVER_CANCEL oldCancel;

        KeAcquireSpinLock(&ext->Lock, &oldIrql);
        if (IsListEmpty(&ext->DoneIrpList)) {
            KeReleaseSpinLock(&ext->Lock, oldIrql);
            break;
        }
        entry = RemoveHeadList(&ext->DoneIrpList);
        req = CONTAINING_RECORD(entry, XHCI_PENDING_REQ, DoneLink);
        irp = req->Irp;

        /* Check if cancel routine already claimed this IRP */
        oldCancel = IoSetCancelRoutine(irp, NULL);
        if (oldCancel == NULL && irp->Cancel && !req->CancelCleared) {
            /* XhciCancelIrp is running (waiting for ext->Lock); hand completion to it */
            req->ReadyForCancelComplete = TRUE;
            KeReleaseSpinLock(&ext->Lock, oldIrql);
            continue;
        }
        irp->Tail.Overlay.DriverContext[0] = NULL;
        KeReleaseSpinLock(&ext->Lock, oldIrql);

        if (req->Urb) {
            req->Urb->UrbHeader.Status = req->FinalUsbdStatus;
            if (req->UrbLenField) {
                *req->UrbLenField = req->ActualLen;
            }
        }
        W98CompleteIrp(irp, req->FinalStatus, 0);
        W98Free(req);
    }
}

static VOID NTAPI XhciCancelIrp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PXHCI_COMMON_EXT common = (PXHCI_COMMON_EXT)DevObj->DeviceExtension;
    PXHCI_FDO_EXT fdo = common->Fdo;
    PXHCI_PENDING_REQ req;
    KIRQL oldIrql;
    BOOLEAN completeNow = FALSE;
    NTSTATUS finalStatus = STATUS_CANCELLED;
    USBD_STATUS finalUsbd = USBD_STATUS_CANCELED;
    ULONG actualLen = 0;
    PURB urb = NULL;
    PULONG lenField = NULL;

    /* Always drop CancelSpinLock FIRST to prevent lock inversion with fdo->Lock */
    IoReleaseCancelSpinLock(Irp->CancelIrql);

    KeAcquireSpinLock(&fdo->Lock, &oldIrql);
    req = (PXHCI_PENDING_REQ)Irp->Tail.Overlay.DriverContext[0];
    if (req) {
        if (req->ReadyForCancelComplete) {
            /* Normal completion raced with cancel and deferred finalization to us */
            Irp->Tail.Overlay.DriverContext[0] = NULL;
            urb         = req->Urb;
            lenField    = req->UrbLenField;
            finalStatus = req->FinalStatus;
            finalUsbd   = req->FinalUsbdStatus;
            actualLen   = req->ActualLen;
            completeNow = TRUE;
        } else if (!req->Completed && req->Td) {
            /* TD still in-flight: cancel in xhci_core (which calls XhciAsyncTransferDone) */
            xhci_cancel_td(&fdo->Hc, req->Td);
            if (req->Completed) {
                RemoveEntryList(&req->DoneLink);
                finalStatus = req->FinalStatus;
                finalUsbd   = req->FinalUsbdStatus;
            } else {
                /* xhci_cancel_td failed: detach callback & complete IRP immediately so it never leaks */
                if (req->Td->in_use && req->Td->cb_ctx == req) {
                    req->Td->cb = NULL;
                    req->Td->cb_ctx = NULL;
                }
                req->Completed = TRUE;
                finalStatus = STATUS_CANCELLED;
                finalUsbd   = USBD_STATUS_CANCELED;
            }
            Irp->Tail.Overlay.DriverContext[0] = NULL;
            urb         = req->Urb;
            lenField    = req->UrbLenField;
            actualLen   = req->ActualLen;
            completeNow = TRUE;
        } else if (req->Completed) {
            /* Completed and still sitting in DoneIrpList */
            RemoveEntryList(&req->DoneLink);
            Irp->Tail.Overlay.DriverContext[0] = NULL;
            urb         = req->Urb;
            lenField    = req->UrbLenField;
            finalStatus = req->FinalStatus;
            finalUsbd   = req->FinalUsbdStatus;
            actualLen   = req->ActualLen;
            completeNow = TRUE;
        }
    }
    KeReleaseSpinLock(&fdo->Lock, oldIrql);

    if (completeNow) {
        if (urb) {
            urb->UrbHeader.Status = finalUsbd;
            if (lenField) *lenField = actualLen;
        }
        W98CompleteIrp(Irp, finalStatus, 0);
        W98Free(req);
    }

    XhciDrainCompletedIrps(fdo);
}

/* ---- ISR, Event DPC, Hot-Plug Timer & Work Item ------------------------- */

static VOID XhciQueueHotplugWork(PXHCI_FDO_EXT ext) {
    if (ext->Stopping || !ext->Started || !ext->Takeover) return;
    if (InterlockedExchange(&ext->HotplugQueued, 1) == 0) {
        KeClearEvent(&ext->HotplugIdleEvent);
        ExQueueWorkItem(&ext->HotplugWork, DelayedWorkQueue);
    }
}

static VOID NTAPI XhciHotplugWorkRoutine(PVOID Context) {
    PXHCI_FDO_EXT ext = (PXHCI_FDO_EXT)Context;
    int changes = 0;

    if (!ext->Stopping && ext->Started && ext->Takeover) {
        KeWaitForSingleObject(&ext->EnumMutex, Executive, KernelMode, FALSE, NULL);
        if (!ext->Stopping && ext->Started) {
            XhciAcquireSyncCoreLock(ext);
            changes = xhci_poll_ports(&ext->Hc);
            XhciReleaseSyncCoreLock(ext);

            if (changes > 0) {
                XhciSyncPdoList(ext);
                IoInvalidateDeviceRelations(ext->Pdo, BusRelations);
            }
        }
        KeReleaseMutex(&ext->EnumMutex, FALSE);
    }

    InterlockedExchange(&ext->HotplugQueued, 0);
    KeSetEvent(&ext->HotplugIdleEvent, IO_NO_INCREMENT, FALSE);
}

static VOID NTAPI XhciHotplugTimerDpc(PKDPC Dpc, PVOID DeferredContext, PVOID Arg1, PVOID Arg2) {
    PXHCI_FDO_EXT ext = (PXHCI_FDO_EXT)DeferredContext;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    XhciQueueHotplugWork(ext);
}

static VOID NTAPI XhciEvtDpc(PKDPC Dpc, PVOID DeferredContext, PVOID Arg1, PVOID Arg2) {
    PXHCI_FDO_EXT ext = (PXHCI_FDO_EXT)DeferredContext;
    uint32_t evts;
    BOOLEAN portChanged;
    KIRQL oldIrql;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    KeAcquireSpinLock(&ext->Lock, &oldIrql);
    if (ext->Stopping || !ext->Hc.initialized) {
        KeReleaseSpinLock(&ext->Lock, oldIrql);
        return;
    }
    if (++ext->ActiveDpcs == 1) {
        KeClearEvent(&ext->DpcIdleEvent);
    }
    evts = xhci_handle_events(&ext->Hc);
    portChanged = ext->Hc.port_change_seen ? TRUE : FALSE;
    if (evts > 0 || portChanged || ext->Hc.hse_seen) {
        KeSetEvent(&ext->WakeEvent, IO_NO_INCREMENT, FALSE);
    }
    KeReleaseSpinLock(&ext->Lock, oldIrql);

    /* Complete all finished IRPs strictly AFTER dropping ext->Lock */
    XhciDrainCompletedIrps(ext);

    if (portChanged) {
        XhciQueueHotplugWork(ext);
    }

    KeAcquireSpinLock(&ext->Lock, &oldIrql);
    if (--ext->ActiveDpcs == 0) {
        KeSetEvent(&ext->DpcIdleEvent, IO_NO_INCREMENT, FALSE);
    }
    KeReleaseSpinLock(&ext->Lock, oldIrql);
}

static BOOLEAN NTAPI XhciIsr(PKINTERRUPT Interrupt, PVOID ServiceContext) {
    PXHCI_FDO_EXT ext = (PXHCI_FDO_EXT)ServiceContext;
    UNREFERENCED_PARAMETER(Interrupt);

    if (ext->Stopping || !ext->Hc.running) return FALSE;
    if (!xhci_ack_irq(&ext->Hc)) return FALSE;

    KeInsertQueueDpc(&ext->EvtDpc, NULL, NULL);
    return TRUE;
}

/* ---- Descriptor Parsing & Composite Config Synthesis -------------------- */

static void XhciFindIfaceInfo(const xhci_device_t *dev, UCHAR ifNum,
                              UCHAR *cls, UCHAR *sub, UCHAR *proto)
{
    uint32_t off = 0;
    *cls   = dev->dev_desc.bDeviceClass;
    *sub   = dev->dev_desc.bDeviceSubClass;
    *proto = dev->dev_desc.bDeviceProtocol;
    if (!dev->cfg_desc) return;

    while (off + 2u <= dev->cfg_desc_len) {
        uint8_t blen  = dev->cfg_desc[off];
        uint8_t btype = dev->cfg_desc[off + 1u];
        if (blen < 2u || off + blen > dev->cfg_desc_len) break;
        if (btype == USB_DT_INTERFACE && blen >= sizeof(usb_iface_desc_t)) {
            const usb_iface_desc_t *id = (const usb_iface_desc_t *)&dev->cfg_desc[off];
            if (id->bInterfaceNumber == ifNum && id->bAlternateSetting == 0) {
                *cls   = id->bInterfaceClass;
                *sub   = id->bInterfaceSubClass;
                *proto = id->bInterfaceProtocol;
                return;
            }
        }
        off += blen;
    }
}

/* Synthesize a single-interface configuration descriptor for a composite PDO */
static PUCHAR XhciBuildCompositeCfgDesc(const xhci_device_t *dev, UCHAR ifNum, PUSHORT outLen) {
    uint32_t off, total;
    PUCHAR out;
    int copying = 0;

    *outLen = 0;
    if (!dev->cfg_desc || dev->cfg_desc_len < sizeof(usb_cfg_desc_t)) return NULL;

    /* Pass 1: measure */
    total = sizeof(usb_cfg_desc_t);
    off = dev->cfg_desc[0];
    while (off + 2u <= dev->cfg_desc_len) {
        uint8_t blen  = dev->cfg_desc[off];
        uint8_t btype = dev->cfg_desc[off + 1u];
        if (blen < 2u || off + blen > dev->cfg_desc_len) break;
        if (btype == USB_DT_INTERFACE && blen >= sizeof(usb_iface_desc_t)) {
            const usb_iface_desc_t *id = (const usb_iface_desc_t *)&dev->cfg_desc[off];
            copying = (id->bInterfaceNumber == ifNum);
        }
        if (copying) total += blen;
        off += blen;
    }

    out = (PUCHAR)W98AllocNonPaged(total);
    if (!out) return NULL;

    /* Pass 2: copy */
    RtlCopyMemory(out, dev->cfg_desc, sizeof(usb_cfg_desc_t));
    {
        usb_cfg_desc_t *cd = (usb_cfg_desc_t *)out;
        cd->wTotalLength   = (uint16_t)total;
        cd->bNumInterfaces = 1;
    }
    {
        uint32_t dst = sizeof(usb_cfg_desc_t);
        copying = 0;
        off = dev->cfg_desc[0];
        while (off + 2u <= dev->cfg_desc_len) {
            uint8_t blen  = dev->cfg_desc[off];
            uint8_t btype = dev->cfg_desc[off + 1u];
            if (blen < 2u || off + blen > dev->cfg_desc_len) break;
            if (btype == USB_DT_INTERFACE && blen >= sizeof(usb_iface_desc_t)) {
                const usb_iface_desc_t *id = (const usb_iface_desc_t *)&dev->cfg_desc[off];
                copying = (id->bInterfaceNumber == ifNum);
            }
            if (copying) {
                RtlCopyMemory(out + dst, dev->cfg_desc + off, blen);
                dst += blen;
            }
            off += blen;
        }
    }

    *outLen = (USHORT)total;
    return out;
}

/* ---- Child PDO Lifecycle & Bus Enumeration Sync ------------------------- */

static PDEVICE_OBJECT XhciFindPdo(PXHCI_FDO_EXT ext, UCHAR slotId, ULONG devGen,
                                  BOOLEAN isComposite, UCHAR ifNum)
{
    ULONG i;
    for (i = 0; i < ext->NumPdos; i++) {
        PDEVICE_OBJECT pdo = ext->Pdos[i];
        PXHCI_PDO_EXT pe;
        if (!pdo) continue;
        pe = (PXHCI_PDO_EXT)pdo->DeviceExtension;
        if (pe->SlotId == slotId && pe->DevGen == devGen &&
            pe->IsComposite == isComposite && pe->InterfaceNumber == ifNum) {
            return pdo;
        }
    }
    return NULL;
}

static PDEVICE_OBJECT XhciCreateChildPdo(PXHCI_FDO_EXT ext, const xhci_device_t *dev,
                                         BOOLEAN isComposite, UCHAR ifNum)
{
    PDEVICE_OBJECT pdo = NULL;
    PXHCI_PDO_EXT pe;
    NTSTATUS st;

    if (ext->NumPdos >= XHCI_MAX_PDOS) return NULL;

    st = IoCreateDevice(ext->Self->DriverObject, sizeof(XHCI_PDO_EXT), NULL,
                        FILE_DEVICE_BUS_EXTENDER, FILE_AUTOGENERATED_DEVICE_NAME,
                        FALSE, &pdo);
    if (!NT_SUCCESS(st) || !pdo) return NULL;

    pe = (PXHCI_PDO_EXT)pdo->DeviceExtension;
    RtlZeroMemory(pe, sizeof(XHCI_PDO_EXT));
    pe->Common.IsPdo    = TRUE;
    pe->Common.Fdo      = ext;
    pe->Self            = pdo;
    pe->Present         = TRUE;
    pe->IsHub           = dev->is_hub ? TRUE : FALSE;
    pe->IsComposite     = isComposite;
    pe->SlotId          = dev->slot_id;
    pe->DevGen          = dev->dev_gen;
    pe->InterfaceNumber = ifNum;
    pe->Tier            = dev->tier;
    RtlCopyMemory(pe->PortPath, dev->port_path, sizeof(pe->PortPath));

    pe->VendorId        = dev->dev_desc.idVendor;
    pe->ProductId       = dev->dev_desc.idProduct;
    pe->BcdDevice       = dev->dev_desc.bcdDevice;
    pe->DevClass        = dev->dev_desc.bDeviceClass;
    pe->DevSubClass     = dev->dev_desc.bDeviceSubClass;
    pe->DevProtocol     = dev->dev_desc.bDeviceProtocol;

    XhciFindIfaceInfo(dev, ifNum, &pe->IfClass, &pe->IfSubClass, &pe->IfProtocol);
    if (isComposite) {
        pe->SynthCfgDesc = XhciBuildCompositeCfgDesc(dev, ifNum, &pe->SynthCfgLen);
    }

    pdo->Flags |= DO_POWER_PAGABLE;
    pdo->Flags &= ~DO_DEVICE_INITIALIZING;
    ext->Pdos[ext->NumPdos++] = pdo;
    return pdo;
}

/* Reconcile ext->Pdos[] with xhci_core's live hc->devs[] table (EnumMutex held) */
static VOID XhciSyncPdoList(PXHCI_FDO_EXT ext) {
    ULONG i;
    uint8_t s;

    /* Mark all existing PDOs tentatively unseen without dropping Present during live I/O */
    for (i = 0; i < ext->NumPdos; i++) {
        if (ext->Pdos[i]) {
            ((PXHCI_PDO_EXT)ext->Pdos[i]->DeviceExtension)->Seen = FALSE;
        }
    }

    /* Walk every active xhci_core slot */
    for (s = 1; s <= ext->Hc.max_slots; s++) {
        xhci_device_t *dev = ext->Hc.devs[s];
        BOOLEAN composite = FALSE;
        UCHAR numIfaces = 1;

        if (!dev || !dev->in_use) continue;
#ifdef WIN2K
        /* Monolithic xHCI manages external hubs internally; suppress hub PDOs so
         * Win2000's signed inbox usbhub.sys never tries to bind to them. */
        if (dev->is_hub) continue;
#endif

        if (dev->dev_desc.bDeviceClass == 0 && dev->cfg_desc &&
            dev->cfg_desc_len >= sizeof(usb_cfg_desc_t)) {
            const usb_cfg_desc_t *cd = (const usb_cfg_desc_t *)dev->cfg_desc;
            if (cd->bNumInterfaces > 1) {
                composite = TRUE;
                numIfaces = cd->bNumInterfaces;
            }
        }

        if (composite) {
            /* Create/retain one PDO per interface (MI_xx) */
            UCHAR mi;
            for (mi = 0; mi < numIfaces; mi++) {
                PDEVICE_OBJECT pdo = XhciFindPdo(ext, s, dev->dev_gen, TRUE, mi);
                if (pdo) {
                    PXHCI_PDO_EXT pe = (PXHCI_PDO_EXT)pdo->DeviceExtension;
                    pe->Seen = TRUE;
                    pe->Present = TRUE;
                } else {
                    PDEVICE_OBJECT created = XhciCreateChildPdo(ext, dev, TRUE, mi);
                    if (created) {
                        ((PXHCI_PDO_EXT)created->DeviceExtension)->Seen = TRUE;
                    }
                }
            }
        } else {
            PDEVICE_OBJECT pdo = XhciFindPdo(ext, s, dev->dev_gen, FALSE, 0);
            if (pdo) {
                PXHCI_PDO_EXT pe = (PXHCI_PDO_EXT)pdo->DeviceExtension;
                pe->Seen = TRUE;
                pe->Present = TRUE;
            } else {
                PDEVICE_OBJECT created = XhciCreateChildPdo(ext, dev, FALSE, 0);
                if (created) {
                    ((PXHCI_PDO_EXT)created->DeviceExtension)->Seen = TRUE;
                }
            }
        }
    }

    {
        KIRQL oldIrql;
        KeAcquireSpinLock(&ext->Lock, &oldIrql);
        for (i = 0; i < ext->NumPdos; i++) {
            if (ext->Pdos[i]) {
                PXHCI_PDO_EXT pe = (PXHCI_PDO_EXT)ext->Pdos[i]->DeviceExtension;
                if (!pe->Seen) {
                    pe->Present = FALSE;
                }
            }
        }
        KeReleaseSpinLock(&ext->Lock, oldIrql);
    }
}

static VOID XhciRemovePdoFromArray(PXHCI_FDO_EXT ext, PDEVICE_OBJECT Pdo) {
    ULONG i, j;
    for (i = 0; i < ext->NumPdos; i++) {
        if (ext->Pdos[i] == Pdo) {
            for (j = i; j + 1 < ext->NumPdos; j++) {
                ext->Pdos[j] = ext->Pdos[j + 1];
            }
            ext->NumPdos--;
            ext->Pdos[ext->NumPdos] = NULL;
            break;
        }
    }
}

/* ---- URB Handling on Child PDOs ----------------------------------------- */

static NTSTATUS XhciSubmitAsyncTransfer(
    PXHCI_PDO_EXT pdo,
    PIRP Irp,
    PURB Urb,
    BOOLEAN isCtrl,
    const usb_setup_pkt_t *setup,
    UCHAR dci,
    PVOID buf,
    ULONG len,
    int isIn,
    ULONG transferFlags,
    PULONG urbLenField)
{
    PXHCI_FDO_EXT fdo = pdo->Common.Fdo;
    PXHCI_PENDING_REQ req;
    KIRQL oldIrql;
    xhci_td_t *td = NULL;
    int rc;

    if (!pdo->Present || fdo->Stopping) {
        Urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
        return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_CONNECTED, 0);
    }

    req = (PXHCI_PENDING_REQ)W98AllocNonPaged(sizeof(XHCI_PENDING_REQ));
    if (!req) {
        Urb->UrbHeader.Status = USBD_STATUS_INSUFFICIENT_RESOURCES;
        return W98CompleteIrp(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    }

    req->Fdo           = fdo;
    req->Pdo           = pdo;
    req->Irp           = Irp;
    req->Urb           = Urb;
    req->UrbLenField   = urbLenField;
    req->TransferFlags = transferFlags;
    req->IsCtrl        = isCtrl;

    Urb->UrbHeader.Status = USBD_STATUS_PENDING;

    KeAcquireSpinLock(&fdo->Lock, &oldIrql);

    /* Validate live slot generation under fdo->Lock to prevent SlotId reuse races */
    {
        xhci_device_t *dev = xhci_get_device(&fdo->Hc, pdo->SlotId);
        if (!pdo->Present || fdo->Stopping || !dev || !dev->in_use || dev->dev_gen != pdo->DevGen) {
            KeReleaseSpinLock(&fdo->Lock, oldIrql);
            W98Free(req);
            Urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
            return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_CONNECTED, 0);
        }
        if (isCtrl) {
            if (dev->eps[0].halted) {
                xhci_reset_endpoint(&fdo->Hc, pdo->SlotId, 1);
            }
            rc = xhci_submit_control(&fdo->Hc, pdo->SlotId, setup, buf, len,
                                     XhciAsyncTransferDone, req, &td);
        } else {
            rc = xhci_submit_transfer(&fdo->Hc, pdo->SlotId, dci, buf, len, isIn,
                                      XhciAsyncTransferDone, req, &td);
        }
    }

    if (rc != XHCI_OK) {
        USBD_STATUS us = (rc == XHCI_ERR_STALL) ? USBD_STATUS_ENDPOINT_HALTED :
                         (rc == XHCI_ERR_NO_DEV) ? USBD_STATUS_DEVICE_GONE :
                         (rc == XHCI_ERR_RING_FULL) ? USBD_STATUS_INSUFFICIENT_RESOURCES :
                         USBD_STATUS_INTERNAL_HC_ERROR;
        KeReleaseSpinLock(&fdo->Lock, oldIrql);
        XhciDrainCompletedIrps(fdo);
        W98Free(req);
        Urb->UrbHeader.Status = us;
        return W98CompleteIrp(Irp, UsbdToNtStatus(us), 0);
    }

    req->Td = td;
    Irp->Tail.Overlay.DriverContext[0] = req;
    IoMarkIrpPending(Irp);
    IoSetCancelRoutine(Irp, XhciCancelIrp);

    if (Irp->Cancel) {
        if (IoSetCancelRoutine(Irp, NULL) != NULL) {
            /* Cancel routine was cleared by us; XhciCancelIrp will never run */
            req->CancelCleared = TRUE;
            if (!req->Completed && req->Td) {
                xhci_cancel_td(&fdo->Hc, req->Td);
                if (!req->Completed) {
                    if (req->Td->in_use && req->Td->cb_ctx == req) {
                        req->Td->cb = NULL;
                        req->Td->cb_ctx = NULL;
                    }
                    req->Completed = TRUE;
                    req->FinalStatus = STATUS_CANCELLED;
                    req->FinalUsbdStatus = USBD_STATUS_CANCELED;
                    InsertTailList(&fdo->DoneIrpList, &req->DoneLink);
                }
            }
        }
    }

    KeReleaseSpinLock(&fdo->Lock, oldIrql);
    XhciDrainCompletedIrps(fdo);
    return STATUS_PENDING;
}

static PXHCI_PIPE_OBJ XhciValidatePipe(PXHCI_PDO_EXT pdo, USBD_PIPE_HANDLE handle) {
    ULONG i;
    for (i = 0; i < XHCI_MAX_EPS; i++) {
        if ((USBD_PIPE_HANDLE)&pdo->Pipes[i] == handle &&
            pdo->Pipes[i].Magic == XHCI_PIPE_MAGIC &&
            pdo->Pipes[i].Active) {
            return &pdo->Pipes[i];
        }
    }
    return NULL;
}

static PXHCI_PIPE_OBJ XhciAllocPipeSlot(PXHCI_PDO_EXT pdo, UCHAR dci) {
    if (dci < 2 || dci > XHCI_MAX_EPS) return NULL;
    return &pdo->Pipes[dci - 1u];
}

/* Populate a USBD_INTERFACE_INFORMATION from cfg_desc and collect xhci_ep_config_t */
static NTSTATUS XhciParseAndFillInterface(
    PXHCI_PDO_EXT pdo,
    const uint8_t *cfgBuf,
    uint32_t cfgLen,
    PUSBD_INTERFACE_INFORMATION ifInfo,
    xhci_ep_config_t *epOut,
    uint32_t *epCount,
    uint32_t maxEps)
{
    uint32_t off = 0;
    const usb_iface_desc_t *foundIf = NULL;
    uint32_t pipeIdx = 0;

    if (!cfgBuf || cfgLen < sizeof(usb_cfg_desc_t)) return STATUS_DEVICE_DATA_ERROR;

    while (off + 2u <= cfgLen) {
        uint8_t blen  = cfgBuf[off];
        uint8_t btype = cfgBuf[off + 1u];
        if (blen < 2u || off + blen > cfgLen) break;

        if (btype == USB_DT_INTERFACE && blen >= sizeof(usb_iface_desc_t)) {
            const usb_iface_desc_t *id = (const usb_iface_desc_t *)&cfgBuf[off];
            if (foundIf) break; /* reached next interface */
            if (id->bInterfaceNumber == ifInfo->InterfaceNumber &&
                id->bAlternateSetting == ifInfo->AlternateSetting) {
                foundIf = id;
                ifInfo->Class           = id->bInterfaceClass;
                ifInfo->SubClass        = id->bInterfaceSubClass;
                ifInfo->Protocol        = id->bInterfaceProtocol;
                ifInfo->Reserved        = 0;
                ifInfo->InterfaceHandle = (USBD_INTERFACE_HANDLE)(ULONG_PTR)
                    (0x1F000000u | ((ULONG)id->bInterfaceNumber << 8) | id->bAlternateSetting);
            }
        } else if (foundIf && btype == USB_DT_ENDPOINT && blen >= sizeof(usb_ep_desc_t)) {
            const usb_ep_desc_t *ed = (const usb_ep_desc_t *)&cfgBuf[off];
            UCHAR dci = xhci_ep_addr_to_dci(ed->bEndpointAddress);
            PXHCI_PIPE_OBJ pObj = XhciAllocPipeSlot(pdo, dci);

            if (pObj && *epCount < maxEps) {
                xhci_ep_config_t *ec = &epOut[*epCount];
                uint8_t xferType = ed->bmAttributes & 0x3u;
                RtlZeroMemory(ec, sizeof(*ec));
                ec->ep_addr    = ed->bEndpointAddress;
                ec->attributes = ed->bmAttributes;
                ec->max_packet = ed->wMaxPacketSize;
                ec->interval   = ed->bInterval;

                /* Check immediately following SuperSpeed Endpoint Companion descriptor */
                if (off + blen + 6u <= cfgLen && cfgBuf[off + blen + 1u] == USB_DT_SS_EP_COMP) {
                    const uint8_t *ss = &cfgBuf[off + blen];
                    ec->ss_max_burst     = ss[2];
                    ec->ss_mult          = ss[3];
                    ec->ss_bytes_per_int = (uint16_t)ss[4] | ((uint16_t)ss[5] << 8);
                }

                pObj->Magic            = XHCI_PIPE_MAGIC;
                pObj->Active           = TRUE;
                pObj->SlotId           = pdo->SlotId;
                pObj->Dci              = dci;
                pObj->EndpointAddress  = ed->bEndpointAddress;
                pObj->TransferType     = xferType;
                pObj->Interval         = ed->bInterval;
                pObj->InterfaceNumber  = foundIf->bInterfaceNumber;
                pObj->AlternateSetting = foundIf->bAlternateSetting;
                pObj->MaxPacketSize    = ed->wMaxPacketSize & 0x07FFu;
                pObj->RawMaxPacketSize = ed->wMaxPacketSize;
                pObj->SsMaxBurst       = ec->ss_max_burst;
                pObj->SsMult           = ec->ss_mult;
                pObj->SsBytesPerInt    = ec->ss_bytes_per_int;

                if ((ULONG_PTR)&ifInfo->Pipes[pipeIdx + 1] <= (ULONG_PTR)ifInfo + ifInfo->Length) {
                    PUSBD_PIPE_INFORMATION pi = &ifInfo->Pipes[pipeIdx];
                    pi->MaximumPacketSize = ed->wMaxPacketSize & 0x07FFu;
                    pi->EndpointAddress   = ed->bEndpointAddress;
                    pi->Interval          = ed->bInterval;
                    pi->PipeType          = (USBD_PIPE_TYPE)xferType;
                    pi->PipeHandle        = (USBD_PIPE_HANDLE)pObj;
                    if (pi->MaximumTransferSize == 0 || pi->MaximumTransferSize > 65536u) {
                        pi->MaximumTransferSize = 65536u;
                    }
                }
                (*epCount)++;
                pipeIdx++;
            }
        }
        off += blen;
    }

    if (!foundIf) return STATUS_INVALID_PARAMETER;
    ifInfo->NumberOfPipes = pipeIdx;
    return STATUS_SUCCESS;
}

static NTSTATUS XhciHandleSelectConfig(PXHCI_PDO_EXT pdo, PURB urb) {
    PXHCI_FDO_EXT fdo = pdo->Common.Fdo;
    struct _URB_SELECT_CONFIGURATION *sc = &urb->UrbSelectConfiguration;
    xhci_ep_config_t epCfgs[XHCI_MAX_EPS];
    uint32_t epCount = 0;
    uint32_t dropMask = 0;
    ULONG i;
    int rc;

    KeWaitForSingleObject(&fdo->EnumMutex, Executive, KernelMode, FALSE, NULL);
    XhciAcquireSyncCoreLock(fdo);

    {
        xhci_device_t *dev = xhci_get_device(&fdo->Hc, pdo->SlotId);
        if (!pdo->Present || !dev || !dev->in_use || dev->dev_gen != pdo->DevGen) {
            XhciReleaseSyncCoreLock(fdo);
            KeReleaseMutex(&fdo->EnumMutex, FALSE);
            urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
            return STATUS_DEVICE_NOT_CONNECTED;
        }
    }

    /* NULL ConfigurationDescriptor => unconfigure */
    if (!sc->ConfigurationDescriptor) {
        for (i = 0; i < XHCI_MAX_EPS; i++) {
            if (pdo->Pipes[i].Active) {
                dropMask |= (1u << pdo->Pipes[i].Dci);
                pdo->Pipes[i].Active = FALSE;
            }
        }
        if (pdo->IsComposite) {
            if (dropMask) {
                xhci_configure_endpoints(&fdo->Hc, pdo->SlotId, NULL, 0, dropMask);
            }
        } else {
            xhci_control_xfer_sync(&fdo->Hc, pdo->SlotId, 0x00, USB_REQ_SET_CONFIG, 0, 0,
                                   NULL, 0, NULL, NULL, 1000);
            xhci_deconfigure_device(&fdo->Hc, pdo->SlotId);
        }
        pdo->ActiveConfig = 0;
        sc->ConfigurationHandle = NULL;
        urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
        XhciReleaseSyncCoreLock(fdo);
        KeReleaseMutex(&fdo->EnumMutex, FALSE);
        return STATUS_SUCCESS;
    }

    /* Configure device & requested interfaces */
    {
        xhci_device_t *dev = xhci_get_device(&fdo->Hc, pdo->SlotId);
        UCHAR cfgVal = sc->ConfigurationDescriptor->bConfigurationValue;
        const uint8_t *cfgBuf = dev->cfg_desc ? dev->cfg_desc : (const uint8_t *)sc->ConfigurationDescriptor;
        uint32_t cfgLen = dev->cfg_desc ? dev->cfg_desc_len : sc->ConfigurationDescriptor->wTotalLength;
        PUCHAR urbEnd = (PUCHAR)urb + urb->UrbHeader.Length;
        PUSBD_INTERFACE_INFORMATION ifInfo = &sc->Interface;
        NTSTATUS parseSt = STATUS_SUCCESS;

        /* Drop only this PDO's previous endpoints */
        for (i = 0; i < XHCI_MAX_EPS; i++) {
            if (pdo->Pipes[i].Active) {
                dropMask |= (1u << pdo->Pipes[i].Dci);
                pdo->Pipes[i].Active = FALSE;
            }
        }

        /* Walk packed USBD_INTERFACE_INFORMATION entries */
        while ((PUCHAR)ifInfo + FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes) <= urbEnd &&
               ifInfo->Length >= FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes) &&
               (PUCHAR)ifInfo + ifInfo->Length <= urbEnd) {
            parseSt = XhciParseAndFillInterface(pdo, cfgBuf, cfgLen, ifInfo,
                                                epCfgs, &epCount, XHCI_MAX_EPS);
            if (!NT_SUCCESS(parseSt)) break;
            ifInfo = (PUSBD_INTERFACE_INFORMATION)((PUCHAR)ifInfo + ifInfo->Length);
        }

        if (!NT_SUCCESS(parseSt)) {
            for (i = 0; i < XHCI_MAX_EPS; i++) pdo->Pipes[i].Active = FALSE;
            urb->UrbHeader.Status = USBD_STATUS_INTERFACE_NOT_FOUND;
            XhciReleaseSyncCoreLock(fdo);
            KeReleaseMutex(&fdo->EnumMutex, FALSE);
            return STATUS_INVALID_PARAMETER;
        }

        /* Issue SET_CONFIGURATION (for composite PDOs, only if not already set) */
        if (!pdo->IsComposite || dev->active_config != cfgVal) {
            rc = xhci_control_xfer_sync(&fdo->Hc, pdo->SlotId, 0x00, USB_REQ_SET_CONFIG,
                                        cfgVal, 0, NULL, 0, NULL, NULL, 1500);
            if (rc != XHCI_OK) {
                for (i = 0; i < XHCI_MAX_EPS; i++) pdo->Pipes[i].Active = FALSE;
                urb->UrbHeader.Status = USBD_STATUS_SET_CONFIG_FAILED;
                XhciReleaseSyncCoreLock(fdo);
                KeReleaseMutex(&fdo->EnumMutex, FALSE);
                return STATUS_UNSUCCESSFUL;
            }
            dev->active_config = cfgVal;
        }

        /* Issue SET_INTERFACE for any non-zero alternate settings */
        ifInfo = &sc->Interface;
        while ((PUCHAR)ifInfo + FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes) <= urbEnd &&
               ifInfo->Length >= FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes) &&
               (PUCHAR)ifInfo + ifInfo->Length <= urbEnd) {
            if (ifInfo->AlternateSetting != 0) {
                xhci_control_xfer_sync(&fdo->Hc, pdo->SlotId, 0x01, USB_REQ_SET_INTERFACE,
                                       ifInfo->AlternateSetting, ifInfo->InterfaceNumber,
                                       NULL, 0, NULL, NULL, 1000);
            }
            ifInfo = (PUSBD_INTERFACE_INFORMATION)((PUCHAR)ifInfo + ifInfo->Length);
        }

        /* Configure xHCI endpoints */
        if (epCount > 0 || dropMask != 0) {
            rc = xhci_configure_endpoints(&fdo->Hc, pdo->SlotId, epCfgs, epCount, dropMask);
            if (rc != XHCI_OK) {
                for (i = 0; i < XHCI_MAX_EPS; i++) pdo->Pipes[i].Active = FALSE;
                urb->UrbHeader.Status = USBD_STATUS_SET_CONFIG_FAILED;
                XhciReleaseSyncCoreLock(fdo);
                KeReleaseMutex(&fdo->EnumMutex, FALSE);
                return STATUS_UNSUCCESSFUL;
            }
        }

        pdo->ActiveConfig = cfgVal;
        sc->ConfigurationHandle = (USBD_CONFIGURATION_HANDLE)(ULONG_PTR)(0xC0000000u | cfgVal);
        urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
    }

    XhciReleaseSyncCoreLock(fdo);
    KeReleaseMutex(&fdo->EnumMutex, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS XhciHandleSelectInterface(PXHCI_PDO_EXT pdo, PURB urb) {
    PXHCI_FDO_EXT fdo = pdo->Common.Fdo;
    PUSBD_INTERFACE_INFORMATION ifInfo = &urb->UrbSelectInterface.Interface;
    xhci_ep_config_t epCfgs[XHCI_MAX_EPS];
    uint32_t epCount = 0;
    uint32_t dropMask = 0;
    xhci_device_t *dev;
    ULONG i;
    NTSTATUS parseSt;
    int rc;

    KeWaitForSingleObject(&fdo->EnumMutex, Executive, KernelMode, FALSE, NULL);
    XhciAcquireSyncCoreLock(fdo);

    dev = xhci_get_device(&fdo->Hc, pdo->SlotId);
    if (!pdo->Present || !dev || !dev->in_use || dev->dev_gen != pdo->DevGen || !dev->cfg_desc) {
        XhciReleaseSyncCoreLock(fdo);
        KeReleaseMutex(&fdo->EnumMutex, FALSE);
        urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    /* Drop old pipes belonging to this InterfaceNumber */
    for (i = 0; i < XHCI_MAX_EPS; i++) {
        if (pdo->Pipes[i].Active && pdo->Pipes[i].InterfaceNumber == ifInfo->InterfaceNumber) {
            dropMask |= (1u << pdo->Pipes[i].Dci);
            pdo->Pipes[i].Active = FALSE;
        }
    }

    parseSt = XhciParseAndFillInterface(pdo, dev->cfg_desc, dev->cfg_desc_len,
                                        ifInfo, epCfgs, &epCount, XHCI_MAX_EPS);
    if (!NT_SUCCESS(parseSt)) {
        for (i = 0; i < XHCI_MAX_EPS; i++) {
            if (pdo->Pipes[i].InterfaceNumber == ifInfo->InterfaceNumber) pdo->Pipes[i].Active = FALSE;
        }
        urb->UrbHeader.Status = USBD_STATUS_INTERFACE_NOT_FOUND;
        XhciReleaseSyncCoreLock(fdo);
        KeReleaseMutex(&fdo->EnumMutex, FALSE);
        return STATUS_INVALID_PARAMETER;
    }

    rc = xhci_control_xfer_sync(&fdo->Hc, pdo->SlotId, 0x01, USB_REQ_SET_INTERFACE,
                                ifInfo->AlternateSetting, ifInfo->InterfaceNumber,
                                NULL, 0, NULL, NULL, 1000);
    if (rc != XHCI_OK) {
        for (i = 0; i < XHCI_MAX_EPS; i++) {
            if (pdo->Pipes[i].InterfaceNumber == ifInfo->InterfaceNumber) pdo->Pipes[i].Active = FALSE;
        }
        urb->UrbHeader.Status = USBD_STATUS_REQUEST_FAILED;
        XhciReleaseSyncCoreLock(fdo);
        KeReleaseMutex(&fdo->EnumMutex, FALSE);
        return STATUS_UNSUCCESSFUL;
    }

    if (epCount > 0 || dropMask != 0) {
        rc = xhci_configure_endpoints(&fdo->Hc, pdo->SlotId, epCfgs, epCount, dropMask);
        if (rc != XHCI_OK) {
            for (i = 0; i < XHCI_MAX_EPS; i++) {
                if (pdo->Pipes[i].InterfaceNumber == ifInfo->InterfaceNumber) pdo->Pipes[i].Active = FALSE;
            }
            urb->UrbHeader.Status = USBD_STATUS_REQUEST_FAILED;
            XhciReleaseSyncCoreLock(fdo);
            KeReleaseMutex(&fdo->EnumMutex, FALSE);
            return STATUS_UNSUCCESSFUL;
        }
    }

    urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
    XhciReleaseSyncCoreLock(fdo);
    KeReleaseMutex(&fdo->EnumMutex, FALSE);
    return STATUS_SUCCESS;
}

typedef struct _XHCI_PIPE_RESET_WORK {
    WORK_QUEUE_ITEM WorkItem;
    PXHCI_PDO_EXT   Pdo;
    PIRP            Irp;
    PURB            Urb;
    USHORT          Fn;
    UCHAR           Dci;
    UCHAR           EpAddr;
} XHCI_PIPE_RESET_WORK, *PXHCI_PIPE_RESET_WORK;

static int XhciExecutePipeResetSync(PXHCI_PDO_EXT pdo, USHORT fn, UCHAR dci, UCHAR epAddr) {
    PXHCI_FDO_EXT fdo = pdo->Common.Fdo;
    xhci_device_t *dev;
    int rc = XHCI_OK;

    KeWaitForSingleObject(&fdo->EnumMutex, Executive, KernelMode, FALSE, NULL);
    XhciAcquireSyncCoreLock(fdo);
    dev = xhci_get_device(&fdo->Hc, pdo->SlotId);
    if (!pdo->Present || fdo->Stopping || !dev || !dev->in_use || dev->dev_gen != pdo->DevGen) {
        XhciReleaseSyncCoreLock(fdo);
        KeReleaseMutex(&fdo->EnumMutex, FALSE);
        return XHCI_ERR_NO_DEV;
    }
    if (fn != URB_FUNCTION_SYNC_CLEAR_STALL) {
        rc = xhci_reset_endpoint(&fdo->Hc, pdo->SlotId, dci);
    }
    if (rc == XHCI_OK && fn != URB_FUNCTION_SYNC_RESET_PIPE) {
        rc = xhci_control_xfer_sync(&fdo->Hc, pdo->SlotId, 0x02, USB_REQ_CLEAR_FEATURE,
                                    0, epAddr, NULL, 0, NULL, NULL, 1000);
    }
    XhciReleaseSyncCoreLock(fdo);
    KeReleaseMutex(&fdo->EnumMutex, FALSE);
    return rc;
}

static VOID NTAPI XhciPipeResetWorkRoutine(PVOID Context) {
    PXHCI_PIPE_RESET_WORK w = (PXHCI_PIPE_RESET_WORK)Context;
    PXHCI_FDO_EXT fdo = w->Pdo->Common.Fdo;
    int rc = XhciExecutePipeResetSync(w->Pdo, w->Fn, w->Dci, w->EpAddr);
    w->Urb->UrbHeader.Status = (rc == XHCI_OK) ? USBD_STATUS_SUCCESS :
                               (rc == XHCI_ERR_NO_DEV) ? USBD_STATUS_DEVICE_GONE :
                               USBD_STATUS_REQUEST_FAILED;
    W98CompleteIrp(w->Irp, (rc == XHCI_OK) ? STATUS_SUCCESS :
                           (rc == XHCI_ERR_NO_DEV) ? STATUS_DEVICE_NOT_CONNECTED :
                           STATUS_UNSUCCESSFUL, 0);
    W98Free(w);
    if (InterlockedDecrement(&fdo->PendingPipeResetWork) == 0) {
        KeSetEvent(&fdo->PipeResetDoneEvent, IO_NO_INCREMENT, FALSE);
    }
}

static NTSTATUS XhciHandleUrb(PXHCI_PDO_EXT pdo, PIRP Irp, PURB urb) {
    PXHCI_FDO_EXT fdo = pdo->Common.Fdo;
    usb_setup_pkt_t setup;
    PVOID buf;
    ULONG len;

    if (!urb) return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
    if (!pdo->Present || fdo->Stopping) {
        urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
        return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_CONNECTED, 0);
    }

    switch (urb->UrbHeader.Function) {
    case URB_FUNCTION_SELECT_CONFIGURATION: {
        NTSTATUS st = XhciHandleSelectConfig(pdo, urb);
        return W98CompleteIrp(Irp, st, 0);
    }
    case URB_FUNCTION_SELECT_INTERFACE: {
        NTSTATUS st = XhciHandleSelectInterface(pdo, urb);
        return W98CompleteIrp(Irp, st, 0);
    }

    case URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER: {
        struct _URB_BULK_OR_INTERRUPT_TRANSFER *r = &urb->UrbBulkOrInterruptTransfer;
        PXHCI_PIPE_OBJ pipe = XhciValidatePipe(pdo, r->PipeHandle);
        int isIn;
        if (!pipe) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PIPE_HANDLE;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }
        buf = W98GetUrbBuffer(r->TransferBuffer, r->TransferBufferMDL);
        if (r->TransferBufferLength > 0 && !buf) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }
        isIn = (pipe->EndpointAddress & 0x80u) ? 1 : 0;
        return XhciSubmitAsyncTransfer(pdo, Irp, urb, FALSE, NULL, pipe->Dci,
                                       buf, r->TransferBufferLength, isIn,
                                       r->TransferFlags, &r->TransferBufferLength);
    }

    case URB_FUNCTION_CONTROL_TRANSFER: {
        struct _URB_CONTROL_TRANSFER *r = &urb->UrbControlTransfer;
        RtlCopyMemory(&setup, r->SetupPacket, 8);
        buf = W98GetUrbBuffer(r->TransferBuffer, r->TransferBufferMDL);
        if (r->TransferBufferLength > 0 && !buf) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }
        return XhciSubmitAsyncTransfer(pdo, Irp, urb, TRUE, &setup, 1,
                                       buf, r->TransferBufferLength,
                                       (setup.bmRequestType & 0x80u) ? 1 : 0,
                                       r->TransferFlags, &r->TransferBufferLength);
    }

    case URB_FUNCTION_GET_DESCRIPTOR_FROM_DEVICE:
    case URB_FUNCTION_GET_DESCRIPTOR_FROM_INTERFACE:
    case URB_FUNCTION_GET_DESCRIPTOR_FROM_ENDPOINT: {
        struct _URB_CONTROL_DESCRIPTOR_REQUEST *r = &urb->UrbControlDescriptorRequest;
        buf = W98GetUrbBuffer(r->TransferBuffer, r->TransferBufferMDL);
        if (r->TransferBufferLength > 0 && !buf) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }
        if (r->TransferBufferLength > 0 && !buf) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }

        /* For composite interface PDOs, return synthesized single-interface config desc */
        if (urb->UrbHeader.Function == URB_FUNCTION_GET_DESCRIPTOR_FROM_DEVICE &&
            r->DescriptorType == USB_CONFIGURATION_DESCRIPTOR_TYPE &&
            pdo->IsComposite && pdo->SynthCfgDesc) {
            ULONG copyLen = r->TransferBufferLength < pdo->SynthCfgLen
                            ? r->TransferBufferLength : pdo->SynthCfgLen;
            RtlCopyMemory(buf, pdo->SynthCfgDesc, copyLen);
            r->TransferBufferLength = copyLen;
            urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
            return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
        }

        setup.bmRequestType = (urb->UrbHeader.Function == URB_FUNCTION_GET_DESCRIPTOR_FROM_DEVICE) ? 0x80u :
                              (urb->UrbHeader.Function == URB_FUNCTION_GET_DESCRIPTOR_FROM_INTERFACE) ? 0x81u : 0x82u;
        setup.bRequest = USB_REQ_GET_DESCRIPTOR;
        setup.wValue   = (USHORT)(((USHORT)r->DescriptorType << 8) | r->Index);
        setup.wIndex   = r->LanguageId;
        setup.wLength  = (USHORT)r->TransferBufferLength;
        return XhciSubmitAsyncTransfer(pdo, Irp, urb, TRUE, &setup, 1,
                                       buf, r->TransferBufferLength, 1,
                                       USBD_SHORT_TRANSFER_OK, &r->TransferBufferLength);
    }

    case URB_FUNCTION_SET_DESCRIPTOR_TO_DEVICE:
    case URB_FUNCTION_SET_DESCRIPTOR_TO_INTERFACE:
    case URB_FUNCTION_SET_DESCRIPTOR_TO_ENDPOINT: {
        struct _URB_CONTROL_DESCRIPTOR_REQUEST *r = &urb->UrbControlDescriptorRequest;
        buf = W98GetUrbBuffer(r->TransferBuffer, r->TransferBufferMDL);
        if (r->TransferBufferLength > 0 && !buf) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }
        setup.bmRequestType = (urb->UrbHeader.Function == URB_FUNCTION_SET_DESCRIPTOR_TO_DEVICE) ? 0x00u :
                              (urb->UrbHeader.Function == URB_FUNCTION_SET_DESCRIPTOR_TO_INTERFACE) ? 0x01u : 0x02u;
        setup.bRequest = 0x07; /* SET_DESCRIPTOR */
        setup.wValue   = (USHORT)(((USHORT)r->DescriptorType << 8) | r->Index);
        setup.wIndex   = r->LanguageId;
        setup.wLength  = (USHORT)r->TransferBufferLength;
        return XhciSubmitAsyncTransfer(pdo, Irp, urb, TRUE, &setup, 1,
                                       buf, r->TransferBufferLength, 0,
                                       0, &r->TransferBufferLength);
    }

    case URB_FUNCTION_SET_FEATURE_TO_DEVICE:
    case URB_FUNCTION_SET_FEATURE_TO_INTERFACE:
    case URB_FUNCTION_SET_FEATURE_TO_ENDPOINT:
    case URB_FUNCTION_SET_FEATURE_TO_OTHER:
    case URB_FUNCTION_CLEAR_FEATURE_TO_DEVICE:
    case URB_FUNCTION_CLEAR_FEATURE_TO_INTERFACE:
    case URB_FUNCTION_CLEAR_FEATURE_TO_ENDPOINT:
    case URB_FUNCTION_CLEAR_FEATURE_TO_OTHER: {
        struct _URB_CONTROL_FEATURE_REQUEST *r = &urb->UrbControlFeatureRequest;
        USHORT fn = urb->UrbHeader.Function;
        BOOLEAN isSet = (fn == URB_FUNCTION_SET_FEATURE_TO_DEVICE ||
                         fn == URB_FUNCTION_SET_FEATURE_TO_INTERFACE ||
                         fn == URB_FUNCTION_SET_FEATURE_TO_ENDPOINT ||
                         fn == URB_FUNCTION_SET_FEATURE_TO_OTHER);
        UCHAR recip = 0;
        if (fn == URB_FUNCTION_SET_FEATURE_TO_INTERFACE || fn == URB_FUNCTION_CLEAR_FEATURE_TO_INTERFACE) recip = 1;
        else if (fn == URB_FUNCTION_SET_FEATURE_TO_ENDPOINT || fn == URB_FUNCTION_CLEAR_FEATURE_TO_ENDPOINT) recip = 2;
        else if (fn == URB_FUNCTION_SET_FEATURE_TO_OTHER || fn == URB_FUNCTION_CLEAR_FEATURE_TO_OTHER) recip = 3;

        setup.bmRequestType = recip;
        setup.bRequest      = isSet ? USB_REQ_SET_FEATURE : USB_REQ_CLEAR_FEATURE;
        setup.wValue        = r->FeatureSelector;
        setup.wIndex        = r->Index;
        setup.wLength       = 0;
        return XhciSubmitAsyncTransfer(pdo, Irp, urb, TRUE, &setup, 1,
                                       NULL, 0, 0, 0, NULL);
    }

    case URB_FUNCTION_GET_STATUS_FROM_DEVICE:
    case URB_FUNCTION_GET_STATUS_FROM_INTERFACE:
    case URB_FUNCTION_GET_STATUS_FROM_ENDPOINT:
    case URB_FUNCTION_GET_STATUS_FROM_OTHER: {
        struct _URB_CONTROL_GET_STATUS_REQUEST *r = &urb->UrbControlGetStatusRequest;
        USHORT fn = urb->UrbHeader.Function;
        UCHAR recip = (fn == URB_FUNCTION_GET_STATUS_FROM_DEVICE) ? 0u :
                      (fn == URB_FUNCTION_GET_STATUS_FROM_INTERFACE) ? 1u :
                      (fn == URB_FUNCTION_GET_STATUS_FROM_ENDPOINT) ? 2u : 3u;
        buf = W98GetUrbBuffer(r->TransferBuffer, r->TransferBufferMDL);
        len = r->TransferBufferLength ? r->TransferBufferLength : 2u;
        if (!buf) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }
        setup.bmRequestType = (UCHAR)(0x80u | recip);
        setup.bRequest      = USB_REQ_GET_STATUS;
        setup.wValue        = 0;
        setup.wIndex        = r->Index;
        setup.wLength       = (USHORT)len;
        return XhciSubmitAsyncTransfer(pdo, Irp, urb, TRUE, &setup, 1,
                                       buf, len, 1, USBD_SHORT_TRANSFER_OK,
                                       &r->TransferBufferLength);
    }

    case URB_FUNCTION_VENDOR_DEVICE:
    case URB_FUNCTION_VENDOR_INTERFACE:
    case URB_FUNCTION_VENDOR_ENDPOINT:
    case URB_FUNCTION_VENDOR_OTHER:
    case URB_FUNCTION_CLASS_DEVICE:
    case URB_FUNCTION_CLASS_INTERFACE:
    case URB_FUNCTION_CLASS_ENDPOINT:
    case URB_FUNCTION_CLASS_OTHER: {
        struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST *r = &urb->UrbControlVendorClassRequest;
        USHORT fn = urb->UrbHeader.Function;
        UCHAR typeBits = (fn == URB_FUNCTION_CLASS_DEVICE || fn == URB_FUNCTION_CLASS_INTERFACE ||
                          fn == URB_FUNCTION_CLASS_ENDPOINT || fn == URB_FUNCTION_CLASS_OTHER)
                         ? 0x20u : 0x40u;
        UCHAR recip = 0;
        int isIn = (r->TransferFlags & USBD_TRANSFER_DIRECTION_IN) ? 1 : 0;

        if (fn == URB_FUNCTION_VENDOR_INTERFACE || fn == URB_FUNCTION_CLASS_INTERFACE) recip = 1;
        else if (fn == URB_FUNCTION_VENDOR_ENDPOINT || fn == URB_FUNCTION_CLASS_ENDPOINT) recip = 2;
        else if (fn == URB_FUNCTION_VENDOR_OTHER || fn == URB_FUNCTION_CLASS_OTHER) recip = 3;

        buf = W98GetUrbBuffer(r->TransferBuffer, r->TransferBufferMDL);
        if (r->TransferBufferLength > 0 && !buf) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }

        setup.bmRequestType = (UCHAR)((isIn ? 0x80u : 0x00u) | typeBits | recip |
                                      (r->RequestTypeReservedBits & 0x1Fu));
        setup.bRequest      = r->Request;
        setup.wValue        = r->Value;
        setup.wIndex        = r->Index;
        setup.wLength       = (USHORT)r->TransferBufferLength;
        return XhciSubmitAsyncTransfer(pdo, Irp, urb, TRUE, &setup, 1,
                                       buf, r->TransferBufferLength, isIn,
                                       r->TransferFlags, &r->TransferBufferLength);
    }

    case URB_FUNCTION_GET_CONFIGURATION: {
        struct _URB_CONTROL_GET_CONFIGURATION_REQUEST *r = &urb->UrbControlGetConfigurationRequest;
        buf = W98GetUrbBuffer(r->TransferBuffer, r->TransferBufferMDL);
        if (!buf || r->TransferBufferLength < 1) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }
        setup.bmRequestType = 0x80;
        setup.bRequest      = USB_REQ_GET_CONFIG;
        setup.wValue        = 0;
        setup.wIndex        = 0;
        setup.wLength       = 1;
        return XhciSubmitAsyncTransfer(pdo, Irp, urb, TRUE, &setup, 1,
                                       buf, 1, 1, USBD_SHORT_TRANSFER_OK,
                                       &r->TransferBufferLength);
    }

    case URB_FUNCTION_GET_INTERFACE: {
        struct _URB_CONTROL_GET_INTERFACE_REQUEST *r = &urb->UrbControlGetInterfaceRequest;
        buf = W98GetUrbBuffer(r->TransferBuffer, r->TransferBufferMDL);
        if (!buf || r->TransferBufferLength < 1) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }
        setup.bmRequestType = 0x81;
        setup.bRequest      = USB_REQ_GET_INTERFACE;
        setup.wValue        = 0;
        setup.wIndex        = r->Interface;
        setup.wLength       = 1;
        return XhciSubmitAsyncTransfer(pdo, Irp, urb, TRUE, &setup, 1,
                                       buf, 1, 1, USBD_SHORT_TRANSFER_OK,
                                       &r->TransferBufferLength);
    }

    case URB_FUNCTION_ABORT_PIPE: {
        PXHCI_PIPE_OBJ pipe = XhciValidatePipe(pdo, urb->UrbPipeRequest.PipeHandle);
        KIRQL oldIrql;
        if (!pipe) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PIPE_HANDLE;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }
        KeAcquireSpinLock(&fdo->Lock, &oldIrql);
        {
            xhci_device_t *dev = xhci_get_device(&fdo->Hc, pdo->SlotId);
            if (pdo->Present && dev && dev->in_use && dev->dev_gen == pdo->DevGen) {
                xhci_stop_endpoint(&fdo->Hc, pdo->SlotId, pipe->Dci);
            }
        }
        KeReleaseSpinLock(&fdo->Lock, oldIrql);
        XhciDrainCompletedIrps(fdo);
        urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
        return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
    }

    case URB_FUNCTION_SYNC_RESET_PIPE_AND_CLEAR_STALL:
    case URB_FUNCTION_SYNC_RESET_PIPE:
    case URB_FUNCTION_SYNC_CLEAR_STALL: {
        PXHCI_PIPE_OBJ pipe = XhciValidatePipe(pdo, urb->UrbPipeRequest.PipeHandle);
        USHORT fn = urb->UrbHeader.Function;
        int rc;
        if (!pipe) {
            urb->UrbHeader.Status = USBD_STATUS_INVALID_PIPE_HANDLE;
            return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
        }
        if (KeGetCurrentIrql() > PASSIVE_LEVEL) {
            PXHCI_PIPE_RESET_WORK w = (PXHCI_PIPE_RESET_WORK)W98AllocNonPaged(sizeof(XHCI_PIPE_RESET_WORK));
            if (!w) {
                urb->UrbHeader.Status = USBD_STATUS_INSUFFICIENT_RESOURCES;
                return W98CompleteIrp(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
            }
            w->Pdo    = pdo;
            w->Irp    = Irp;
            w->Urb    = urb;
            w->Fn     = fn;
            w->Dci    = pipe->Dci;
            w->EpAddr = pipe->EndpointAddress;
            ExInitializeWorkItem(&w->WorkItem, XhciPipeResetWorkRoutine, w);
            if (InterlockedIncrement(&fdo->PendingPipeResetWork) == 1) {
                KeClearEvent(&fdo->PipeResetDoneEvent);
            }
            IoMarkIrpPending(Irp);
            ExQueueWorkItem(&w->WorkItem, DelayedWorkQueue);
            return STATUS_PENDING;
        }
        rc = XhciExecutePipeResetSync(pdo, fn, pipe->Dci, pipe->EndpointAddress);
        urb->UrbHeader.Status = (rc == XHCI_OK) ? USBD_STATUS_SUCCESS :
                                (rc == XHCI_ERR_NO_DEV) ? USBD_STATUS_DEVICE_GONE :
                                USBD_STATUS_REQUEST_FAILED;
        return W98CompleteIrp(Irp, (rc == XHCI_OK) ? STATUS_SUCCESS :
                                   (rc == XHCI_ERR_NO_DEV) ? STATUS_DEVICE_NOT_CONNECTED :
                                   STATUS_UNSUCCESSFUL, 0);
    }

    case URB_FUNCTION_GET_CURRENT_FRAME_NUMBER:
        urb->UrbGetCurrentFrameNumber.FrameNumber = xhci_get_frame_number(&fdo->Hc);
        urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
        return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);

    default:
        urb->UrbHeader.Status = USBD_STATUS_INVALID_URB_FUNCTION;
        return W98CompleteIrp(Irp, STATUS_NOT_SUPPORTED, 0);
    }
}

static NTSTATUS XhciResetPdoPort(PXHCI_PDO_EXT pdo, BOOLEAN cycle) {
    PXHCI_FDO_EXT fdo = pdo->Common.Fdo;
    xhci_ep_config_t epCfgs[XHCI_MAX_EPS];
    uint32_t epCount = 0;
    ULONG i;
    int rc;

    KeWaitForSingleObject(&fdo->EnumMutex, Executive, KernelMode, FALSE, NULL);
    XhciAcquireSyncCoreLock(fdo);

    {
        xhci_device_t *curDev = xhci_get_device(&fdo->Hc, pdo->SlotId);
        if (!pdo->Present || !curDev || !curDev->in_use || curDev->dev_gen != pdo->DevGen) {
            XhciReleaseSyncCoreLock(fdo);
            KeReleaseMutex(&fdo->EnumMutex, FALSE);
            return STATUS_DEVICE_NOT_CONNECTED;
        }
    }

    if (cycle) {
        /* Cycle port: disconnect & re-enumerate, then trigger PnP re-enumeration */
        xhci_disconnect_device(&fdo->Hc, pdo->SlotId);
        xhci_poll_ports(&fdo->Hc);
        XhciReleaseSyncCoreLock(fdo);
        XhciSyncPdoList(fdo);
        KeReleaseMutex(&fdo->EnumMutex, FALSE);
        IoInvalidateDeviceRelations(fdo->Pdo, BusRelations);
        return STATUS_SUCCESS;
    }

    rc = xhci_reset_device_port(&fdo->Hc, pdo->SlotId);
    if (rc == XHCI_OK && pdo->ActiveConfig != 0) {
        xhci_device_t *dev = xhci_get_device(&fdo->Hc, pdo->SlotId);
        if (dev && dev->dev_gen == pdo->DevGen) {
            ULONG pIdx;
            xhci_control_xfer_sync(&fdo->Hc, pdo->SlotId, 0x00, USB_REQ_SET_CONFIG,
                                   pdo->ActiveConfig, 0, NULL, 0, NULL, NULL, 1500);
            dev->active_config = pdo->ActiveConfig;
            /* Collect pipes from all sibling PDOs sharing this SlotId + DevGen */
            for (pIdx = 0; pIdx < fdo->NumPdos; pIdx++) {
                PDEVICE_OBJECT pObj = fdo->Pdos[pIdx];
                PXHCI_PDO_EXT pe;
                if (!pObj) continue;
                pe = (PXHCI_PDO_EXT)pObj->DeviceExtension;
                if (!pe->Present || pe->SlotId != pdo->SlotId || pe->DevGen != pdo->DevGen) continue;
                for (i = 0; i < XHCI_MAX_EPS && epCount < XHCI_MAX_EPS; i++) {
                    if (pe->Pipes[i].Active) {
                        RtlZeroMemory(&epCfgs[epCount], sizeof(epCfgs[epCount]));
                        epCfgs[epCount].ep_addr          = pe->Pipes[i].EndpointAddress;
                        epCfgs[epCount].attributes       = pe->Pipes[i].TransferType;
                        epCfgs[epCount].max_packet       = pe->Pipes[i].RawMaxPacketSize ? pe->Pipes[i].RawMaxPacketSize : pe->Pipes[i].MaxPacketSize;
                        epCfgs[epCount].interval         = pe->Pipes[i].Interval;
                        epCfgs[epCount].ss_max_burst     = pe->Pipes[i].SsMaxBurst;
                        epCfgs[epCount].ss_mult          = pe->Pipes[i].SsMult;
                        epCfgs[epCount].ss_bytes_per_int = pe->Pipes[i].SsBytesPerInt;
                        epCount++;
                    }
                }
            }
            if (epCount > 0) {
                xhci_configure_endpoints(&fdo->Hc, pdo->SlotId, epCfgs, epCount, 0);
            }
        }
    }

    XhciReleaseSyncCoreLock(fdo);
    KeReleaseMutex(&fdo->EnumMutex, FALSE);
    return (rc == XHCI_OK) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static NTSTATUS NTAPI XhciInternalIoctl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PXHCI_COMMON_EXT common = (PXHCI_COMMON_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;

    if (!common->IsPdo) {
        return W98CompleteIrp(Irp, STATUS_NOT_SUPPORTED, 0);
    }

    {
        PXHCI_PDO_EXT pdo = (PXHCI_PDO_EXT)DevObj->DeviceExtension;
        switch (code) {
        case IOCTL_INTERNAL_USB_SUBMIT_URB:
            return XhciHandleUrb(pdo, Irp, (PURB)sp->Parameters.Others.Argument1);

        case IOCTL_INTERNAL_USB_GET_PORT_STATUS: {
            PULONG portStatus = (PULONG)sp->Parameters.Others.Argument1;
            if (!portStatus) return W98CompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
            *portStatus = pdo->Present ? (USBD_PORT_ENABLED | USBD_PORT_CONNECTED) : 0;
            return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
        }

        case IOCTL_INTERNAL_USB_RESET_PORT:
            return W98CompleteIrp(Irp, XhciResetPdoPort(pdo, FALSE), 0);

        case IOCTL_INTERNAL_USB_CYCLE_PORT:
            return W98CompleteIrp(Irp, XhciResetPdoPort(pdo, TRUE), 0);

        default:
            return W98CompleteIrp(Irp, STATUS_NOT_SUPPORTED, 0);
        }
    }
}

/* ---- PDO PnP Dispatch --------------------------------------------------- */

static PVOID XhciBuildQueryId(PXHCI_PDO_EXT pdo, BUS_QUERY_ID_TYPE idType) {
    WCHAR tmp[256];
    ULONG pos = 0;
    ULONG bytes;
    PVOID out;

    RtlZeroMemory(tmp, sizeof(tmp));

    switch (idType) {
    case BusQueryDeviceID:
        pos = W98AppendWStr(tmp, pos, 250, L"USB\\VID_");
        pos = W98AppendHex(tmp, pos, 250, pdo->VendorId, 4);
        pos = W98AppendWStr(tmp, pos, 250, L"&PID_");
        pos = W98AppendHex(tmp, pos, 250, pdo->ProductId, 4);
        if (pdo->IsComposite) {
            pos = W98AppendWStr(tmp, pos, 250, L"&MI_");
            pos = W98AppendHex(tmp, pos, 250, pdo->InterfaceNumber, 2);
        }
        bytes = (pos + 1u) * sizeof(WCHAR);
        break;

    case BusQueryHardwareIDs:
        /* Multi-SZ: USB\VID_xxxx&PID_xxxx&REV_xxxx[&MI_xx], USB\VID_xxxx&PID_xxxx[&MI_xx] */
        pos = W98AppendWStr(tmp, pos, 240, L"USB\\VID_");
        pos = W98AppendHex(tmp, pos, 240, pdo->VendorId, 4);
        pos = W98AppendWStr(tmp, pos, 240, L"&PID_");
        pos = W98AppendHex(tmp, pos, 240, pdo->ProductId, 4);
        pos = W98AppendWStr(tmp, pos, 240, L"&REV_");
        pos = W98AppendHex(tmp, pos, 240, pdo->BcdDevice, 4);
        if (pdo->IsComposite) {
            pos = W98AppendWStr(tmp, pos, 240, L"&MI_");
            pos = W98AppendHex(tmp, pos, 240, pdo->InterfaceNumber, 2);
        }
        tmp[pos++] = L'\0';

        pos = W98AppendWStr(tmp, pos, 240, L"USB\\VID_");
        pos = W98AppendHex(tmp, pos, 240, pdo->VendorId, 4);
        pos = W98AppendWStr(tmp, pos, 240, L"&PID_");
        pos = W98AppendHex(tmp, pos, 240, pdo->ProductId, 4);
        if (pdo->IsComposite) {
            pos = W98AppendWStr(tmp, pos, 240, L"&MI_");
            pos = W98AppendHex(tmp, pos, 240, pdo->InterfaceNumber, 2);
        }
        tmp[pos++] = L'\0';
#ifdef WIN2K
        {
            UCHAR cls = (pdo->IsComposite || pdo->DevClass == 0) ? pdo->IfClass : pdo->DevClass;
            UCHAR pro = (pdo->IsComposite || pdo->DevClass == 0) ? pdo->IfProtocol : pdo->DevProtocol;
            if (pdo->Common.Fdo->BootUsbStorage && cls == 0x08u && pro == 0x50u) {
                pos = W98AppendWStr(tmp, pos, 240, L"LPUSBSTOR\\BOT");
                tmp[pos++] = L'\0';
            }
        }
#endif
        tmp[pos++] = L'\0';
        bytes = pos * sizeof(WCHAR);
        break;

    case BusQueryCompatibleIDs: {
        UCHAR cls = (pdo->IsComposite || pdo->DevClass == 0) ? pdo->IfClass : pdo->DevClass;
        UCHAR sub = (pdo->IsComposite || pdo->DevClass == 0) ? pdo->IfSubClass : pdo->DevSubClass;
        UCHAR pro = (pdo->IsComposite || pdo->DevClass == 0) ? pdo->IfProtocol : pdo->DevProtocol;

#ifdef WIN2K
        if (pdo->Common.Fdo->BootUsbStorage && cls == 0x08u && pro == 0x50u) {
            pos = W98AppendWStr(tmp, pos, 240, L"LPUSBSTOR\\BOT");
            tmp[pos++] = L'\0';
            tmp[pos++] = L'\0';
            bytes = pos * sizeof(WCHAR);
            break;
        }
#endif

        pos = W98AppendWStr(tmp, pos, 240, L"USB\\Class_");
        pos = W98AppendHex(tmp, pos, 240, cls, 2);
        pos = W98AppendWStr(tmp, pos, 240, L"&SubClass_");
        pos = W98AppendHex(tmp, pos, 240, sub, 2);
        pos = W98AppendWStr(tmp, pos, 240, L"&Prot_");
        pos = W98AppendHex(tmp, pos, 240, pro, 2);
        tmp[pos++] = L'\0';

        pos = W98AppendWStr(tmp, pos, 240, L"USB\\Class_");
        pos = W98AppendHex(tmp, pos, 240, cls, 2);
        pos = W98AppendWStr(tmp, pos, 240, L"&SubClass_");
        pos = W98AppendHex(tmp, pos, 240, sub, 2);
        tmp[pos++] = L'\0';

        pos = W98AppendWStr(tmp, pos, 240, L"USB\\Class_");
        pos = W98AppendHex(tmp, pos, 240, cls, 2);
        tmp[pos++] = L'\0';
        tmp[pos++] = L'\0';
        bytes = pos * sizeof(WCHAR);
        break;
    }

    case BusQueryInstanceID: {
        UCHAR t;
        pos = W98AppendWStr(tmp, pos, 240, L"P");
        pos = W98AppendHex(tmp, pos, 240, pdo->PortPath[0], 2);
        for (t = 1; t <= pdo->Tier && t <= XHCI_MAX_HUB_TIERS; t++) {
            pos = W98AppendWStr(tmp, pos, 240, L"_");
            pos = W98AppendHex(tmp, pos, 240, pdo->PortPath[t], 2);
        }
        if (pdo->IsComposite) {
            pos = W98AppendWStr(tmp, pos, 240, L"_MI");
            pos = W98AppendHex(tmp, pos, 240, pdo->InterfaceNumber, 2);
        }
        bytes = (pos + 1u) * sizeof(WCHAR);
        break;
    }

    default:
        return NULL;
    }

    out = W98AllocPaged(bytes);
    if (out) RtlCopyMemory(out, tmp, bytes);
    return out;
}

static VOID XhciAbortPdoPipes(PXHCI_PDO_EXT pdo) {
    PXHCI_FDO_EXT fdo = pdo->Common.Fdo;
    KIRQL oldIrql;
    ULONG i;

    KeAcquireSpinLock(&fdo->Lock, &oldIrql);
    {
        xhci_device_t *dev = xhci_get_device(&fdo->Hc, pdo->SlotId);
        BOOLEAN validDev = (dev && dev->in_use && dev->dev_gen == pdo->DevGen) ? TRUE : FALSE;
        for (i = 0; i < XHCI_MAX_EPS; i++) {
            if (pdo->Pipes[i].Active) {
                if (validDev) {
                    xhci_stop_endpoint(&fdo->Hc, pdo->SlotId, pdo->Pipes[i].Dci);
                }
                pdo->Pipes[i].Active = FALSE;
            }
        }
    }
    KeReleaseSpinLock(&fdo->Lock, oldIrql);
    XhciDrainCompletedIrps(fdo);
}

static NTSTATUS XhciPdoPnp(PDEVICE_OBJECT Pdo, PIRP Irp) {
    PXHCI_PDO_EXT pdo = (PXHCI_PDO_EXT)Pdo->DeviceExtension;
    PXHCI_FDO_EXT fdo = pdo->Common.Fdo;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        pdo->Started = TRUE;
        return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);

    case IRP_MN_STOP_DEVICE:
        pdo->Started = FALSE;
        XhciAbortPdoPipes(pdo);
        return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);

    case IRP_MN_REMOVE_DEVICE:
        pdo->Started = FALSE;
        XhciAbortPdoPipes(pdo);
        if (!pdo->Present) {
            /* Drain any queued pipe-reset work items targeting this PDO before IoDeleteDevice */
            KeWaitForSingleObject(&fdo->PipeResetDoneEvent, Executive, KernelMode, FALSE, NULL);
            /* Device is physically gone; destroy PDO now */
            KeWaitForSingleObject(&fdo->EnumMutex, Executive, KernelMode, FALSE, NULL);
            XhciRemovePdoFromArray(fdo, Pdo);
            KeReleaseMutex(&fdo->EnumMutex, FALSE);
            if (pdo->SynthCfgDesc) {
                W98Free(pdo->SynthCfgDesc);
                pdo->SynthCfgDesc = NULL;
            }
            W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
            IoDeleteDevice(Pdo);
            return STATUS_SUCCESS;
        }
        return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);

    case IRP_MN_SURPRISE_REMOVAL:
        pdo->Started = FALSE;
        XhciAbortPdoPipes(pdo);
        return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);

    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);

    case IRP_MN_QUERY_ID: {
        PVOID buf = XhciBuildQueryId(pdo, sp->Parameters.QueryId.IdType);
        if (!buf) {
            return W98CompleteIrp(Irp, Irp->IoStatus.Status, Irp->IoStatus.Information);
        }
        return W98CompleteIrp(Irp, STATUS_SUCCESS, (ULONG_PTR)buf);
    }

    case IRP_MN_QUERY_CAPABILITIES: {
        PDEVICE_CAPABILITIES caps = sp->Parameters.DeviceCapabilities.Capabilities;
        if (caps) {
            caps->Removable         = TRUE;
            caps->UniqueID          = TRUE;
            caps->SilentInstall     = pdo->IsHub ? TRUE : FALSE;
            caps->RawDeviceOK       = pdo->IsHub ? TRUE : FALSE;
            caps->SurpriseRemovalOK = TRUE;
            caps->Address           = pdo->PortPath[pdo->Tier];
            caps->UINumber          = pdo->PortPath[0];
            caps->SystemWake        = PowerSystemUnspecified;
            caps->DeviceWake        = PowerDeviceUnspecified;
            caps->DeviceState[PowerSystemWorking]    = PowerDeviceD0;
            caps->DeviceState[PowerSystemSleeping1]  = PowerDeviceD3;
            caps->DeviceState[PowerSystemSleeping2]  = PowerDeviceD3;
            caps->DeviceState[PowerSystemSleeping3]  = PowerDeviceD3;
            caps->DeviceState[PowerSystemHibernate]  = PowerDeviceD3;
            caps->DeviceState[PowerSystemShutdown]   = PowerDeviceD3;
        }
        return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
    }

    case IRP_MN_QUERY_BUS_INFORMATION: {
        static const GUID kUsbBusGuid =
            { 0x9D7DEBBC, 0xC85D, 0x11D1, { 0x9E, 0xB4, 0x00, 0x60, 0x08, 0xC3, 0xA1, 0x9A } };
        PPNP_BUS_INFORMATION bi = (PPNP_BUS_INFORMATION)W98AllocPaged(sizeof(PNP_BUS_INFORMATION));
        if (!bi) return W98CompleteIrp(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
        bi->BusTypeGuid   = kUsbBusGuid;
        bi->LegacyBusType = PNPBus;
        bi->BusNumber     = 0;
        return W98CompleteIrp(Irp, STATUS_SUCCESS, (ULONG_PTR)bi);
    }

    case IRP_MN_QUERY_DEVICE_TEXT: {
        const WCHAR *txt = NULL;
        WCHAR locBuf[64];
        ULONG bytes;
        PVOID out;

        if (sp->Parameters.QueryDeviceText.DeviceTextType == DeviceTextDescription) {
            UCHAR cls = (pdo->IsComposite || pdo->DevClass == 0) ? pdo->IfClass : pdo->DevClass;
            if (pdo->IsHub)       txt = L"USB Hub (xHCI)";
            else if (cls == 0x03) txt = L"USB Human Interface Device";
            else if (cls == 0x08) txt = L"USB Mass Storage Device";
            else if (cls == 0x02) txt = L"USB Communications Device";
            else                  txt = L"USB Device";
        } else if (sp->Parameters.QueryDeviceText.DeviceTextType == DeviceTextLocationInformation) {
            ULONG pos = 0;
            pos = W98AppendWStr(locBuf, pos, 60, L"Port_#");
            pos = W98AppendHex(locBuf, pos, 60, pdo->PortPath[pdo->Tier], 4);
            pos = W98AppendWStr(locBuf, pos, 60, L".Root_#");
            pos = W98AppendHex(locBuf, pos, 60, pdo->PortPath[0], 4);
            txt = locBuf;
        }
        if (!txt) {
            return W98CompleteIrp(Irp, Irp->IoStatus.Status, Irp->IoStatus.Information);
        }
        bytes = 0;
        while (txt[bytes]) bytes++;
        bytes = (bytes + 1u) * sizeof(WCHAR);
        out = W98AllocPaged(bytes);
        if (!out) return W98CompleteIrp(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
        RtlCopyMemory(out, txt, bytes);
        return W98CompleteIrp(Irp, STATUS_SUCCESS, (ULONG_PTR)out);
    }

    case IRP_MN_QUERY_DEVICE_RELATIONS:
        if (sp->Parameters.QueryDeviceRelations.Type == TargetDeviceRelation) {
            PDEVICE_RELATIONS rel = (PDEVICE_RELATIONS)W98AllocPaged(sizeof(DEVICE_RELATIONS));
            if (!rel) return W98CompleteIrp(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
            rel->Count = 1;
            rel->Objects[0] = Pdo;
            ObReferenceObject(Pdo);
            return W98CompleteIrp(Irp, STATUS_SUCCESS, (ULONG_PTR)rel);
        }
        return W98CompleteIrp(Irp, Irp->IoStatus.Status, Irp->IoStatus.Information);

#ifdef WIN2K
    case IRP_MN_DEVICE_USAGE_NOTIFICATION:
        if (sp->Parameters.UsageNotification.InPath) {
            Pdo->Flags &= ~DO_POWER_PAGABLE;
            if (fdo && fdo->Self) {
                fdo->Self->Flags &= ~DO_POWER_PAGABLE;
            }
        }
        return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
#endif

    default:
        return W98CompleteIrp(Irp, Irp->IoStatus.Status, Irp->IoStatus.Information);
    }
}

/* ---- FDO Start, Cleanup, PnP & IOCTLs ----------------------------------- */

#ifdef WIN2K
static WCHAR g_XhciServiceRegPath[128];

static BOOLEAN XhciReadServiceDword(const WCHAR *valueName, ULONG *outVal) {
    static const WCHAR paramsSuffix[] = L"\\Parameters";
    WCHAR pathBuf[160];
    UNICODE_STRING keyPath, name;
    OBJECT_ATTRIBUTES oa;
    HANDLE h = NULL;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION kv = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG resultLen = 0;
    ULONG pos = 0, val = 0, i;
    BOOLEAN found = FALSE;

    if (!g_XhciServiceRegPath[0] || !valueName) {
        return FALSE;
    }
    pos = W98AppendWStr(pathBuf, pos, 158, g_XhciServiceRegPath);
    pos = W98AppendWStr(pathBuf, pos, 158, paramsSuffix);
    RtlInitUnicodeString(&keyPath, pathBuf);
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_READ, &oa))) {
        return FALSE;
    }
    RtlInitUnicodeString(&name, valueName);
    if (NT_SUCCESS(ZwQueryValueKey(h, &name, KeyValuePartialInformation, buf, sizeof(buf), &resultLen))) {
        for (i = 0; i < kv->DataLength && i < sizeof(ULONG); i++) {
            val |= ((ULONG)kv->Data[i]) << (i * 8u);
        }
        if (outVal) *outVal = val;
        found = TRUE;
    }
    ZwClose(h);
    return found;
}
#endif

static BOOLEAN XhciReadTakeoverFlag(PDEVICE_OBJECT Pdo) {
    HANDLE h;
    UNICODE_STRING name;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION kv = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG resultLen = 0;
    BOOLEAN enabled = FALSE; /* Default OFF (passive/USB-boot safe) if key missing */

    if (Pdo && NT_SUCCESS(IoOpenDeviceRegistryKey(Pdo, PLUGPLAY_REGKEY_DRIVER, KEY_READ, &h))) {
        RtlInitUnicodeString(&name, L"EnableXhciTakeover");
        if (NT_SUCCESS(ZwQueryValueKey(h, &name, KeyValuePartialInformation, buf, sizeof(buf), &resultLen))) {
            ULONG i;
            enabled = FALSE;
            for (i = 0; i < kv->DataLength && i < sizeof(ULONG); i++) {
                if (kv->Data[i]) enabled = TRUE;
            }
            ZwClose(h);
            return enabled;
        }
        ZwClose(h);
    }
#ifdef WIN2K
    {
        ULONG val = 0;
        if (XhciReadServiceDword(L"EnableXhciTakeover", &val)) {
            return val ? TRUE : FALSE;
        }
    }
#endif
    return enabled;
}

#ifdef WIN2K
static BOOLEAN XhciReadBootUsbStorageFlag(PDEVICE_OBJECT Pdo) {
    HANDLE h;
    UNICODE_STRING name;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION kv = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG resultLen = 0;
    ULONG val = 0;

    if (Pdo && NT_SUCCESS(IoOpenDeviceRegistryKey(Pdo, PLUGPLAY_REGKEY_DRIVER, KEY_READ, &h))) {
        RtlInitUnicodeString(&name, L"BootUsbStorage");
        if (NT_SUCCESS(ZwQueryValueKey(h, &name, KeyValuePartialInformation, buf, sizeof(buf), &resultLen))) {
            ULONG i;
            BOOLEAN enabled = FALSE;
            for (i = 0; i < kv->DataLength && i < sizeof(ULONG); i++) {
                if (kv->Data[i]) enabled = TRUE;
            }
            ZwClose(h);
            return enabled;
        }
        ZwClose(h);
    }
    if (XhciReadServiceDword(L"BootUsbStorage", &val)) {
        return val ? TRUE : FALSE;
    }
    return FALSE;
}
#endif

static NTSTATUS XhciStartDevice(PXHCI_FDO_EXT ext, PIRP Irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PCM_RESOURCE_LIST resList = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
    NTSTATUS status = W98ForwardIrpSynchronous(ext->LowerDevice, Irp);
    ULONG irqVec = 0, irqLvl = 0, irqAff = 1;
    KINTERRUPT_MODE irqMode = LevelSensitive;
    BOOLEAN hasIrq = FALSE;
    int rc;

    if (!NT_SUCCESS(status)) return status;

    if (resList && resList->Count > 0) {
        PCM_PARTIAL_RESOURCE_LIST partial = &resList->List[0].PartialResourceList;
        ULONG i;
        for (i = 0; i < partial->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &partial->PartialDescriptors[i];
            if (d->Type == CmResourceTypeMemory && !ext->MmioBase) {
                ext->MmioLength = d->u.Memory.Length;
                ext->MmioBase = (PUCHAR)MmMapIoSpace(d->u.Memory.Start, ext->MmioLength, MmNonCached);
            } else if (d->Type == CmResourceTypeInterrupt && !hasIrq) {
                irqVec  = d->u.Interrupt.Vector;
                irqLvl  = d->u.Interrupt.Level;
                irqAff  = d->u.Interrupt.Affinity;
                irqMode = (d->Flags & CM_RESOURCE_INTERRUPT_LATCHED) ? Latched : LevelSensitive;
                hasIrq  = TRUE;
            }
        }
    }
    if (!ext->MmioBase) return STATUS_INSUFFICIENT_RESOURCES;

    ext->Takeover = XhciReadTakeoverFlag(ext->Pdo);
#ifdef WIN2K
    ext->BootUsbStorage = XhciReadBootUsbStorageFlag(ext->Pdo);
#endif
    if (!ext->Takeover) {
        /* Passive monitor mode: read-only capability registers, BIOS retains ownership */
        ULONG capBase = w98_read32(ext->MmioBase, 0x00);
        ULONG hcs1    = w98_read32(ext->MmioBase, 0x04);
        ext->PassiveVersion  = (USHORT)(capBase >> 16);
        ext->PassiveMaxSlots = (UCHAR)(hcs1 & 0xFFu);
        ext->PassiveMaxPorts = (UCHAR)((hcs1 >> 24) & 0xFFu);
        ext->PassiveOpBase   = ext->MmioBase + (capBase & 0xFFu);
        ext->Started = TRUE;
        return STATUS_SUCCESS;
    }

    ext->Stopping = FALSE;

    /* Ensure PCI Memory Space + Bus Master + INTx enabled and MSI/MSI-X disabled */
    W98PciEnableAndDisableMsi(ext->Pdo);

    /* Phase 1: Initialize xHCI hardware (BIOS handoff, HCRST, rings, scratchpads) */
    rc = xhci_init(&ext->Hc, ext->MmioBase, ext->MmioLength);
    if (rc != XHCI_OK) {
        XhciCleanup(ext, FALSE);
        return STATUS_UNSUCCESSFUL;
    }
    xhci_set_yield_cb(&ext->Hc, XhciWin98Yield, ext);
    xhci_set_dma_lock_cb(&ext->Hc, XhciDropLockForDma, XhciReacquireLockAfterDma, ext);

    /* Phase 2: Connect ISR before starting controller interrupts */
    if (hasIrq) {
        status = IoConnectInterrupt(&ext->InterruptObj, XhciIsr, ext, NULL, irqVec,
                                    (KIRQL)irqLvl, (KIRQL)irqLvl, irqMode, TRUE, irqAff, FALSE);
        if (!NT_SUCCESS(status)) {
            ext->InterruptObj = NULL;
            hasIrq = FALSE;
        }
    }

    /* Phase 3: Start xHCI controller */
    ext->PollingMode = hasIrq ? FALSE : TRUE;
    rc = xhci_start(&ext->Hc, hasIrq ? 1 : 0);
    if (rc != XHCI_OK) {
        XhciCleanup(ext, FALSE);
        return STATUS_UNSUCCESSFUL;
    }

    ext->Started = TRUE;

    /* Phase 4: Enumerate all attached devices (root + external hubs up to 5 tiers) */
    KeWaitForSingleObject(&ext->EnumMutex, Executive, KernelMode, FALSE, NULL);
    XhciAcquireSyncCoreLock(ext);
    xhci_enumerate_all(&ext->Hc);
#ifdef WIN2K
    if (ext->BootUsbStorage) {
        /* Wait up to 5 s for slow-training USB 3.x SSD bridges (e.g. 174c:55aa) after HCRST */
        ULONG iter;
        for (iter = 0; iter < 50u; iter++) {
            BOOLEAN foundBot = FALSE;
            uint8_t s;
            for (s = 1; s <= ext->Hc.max_slots && !foundBot; s++) {
                xhci_device_t *dev = ext->Hc.devs[s];
                UCHAR numIf = 1, mi;
                if (!dev || !dev->in_use || dev->is_hub) continue;
                if (dev->dev_desc.bDeviceClass == 0 && dev->cfg_desc &&
                    dev->cfg_desc_len >= sizeof(usb_cfg_desc_t)) {
                    const usb_cfg_desc_t *cd = (const usb_cfg_desc_t *)dev->cfg_desc;
                    if (cd->bNumInterfaces > 1) numIf = cd->bNumInterfaces;
                }
                for (mi = 0; mi < numIf; mi++) {
                    UCHAR cls = 0, sub = 0, pro = 0;
                    XhciFindIfaceInfo(dev, mi, &cls, &sub, &pro);
                    if (cls == 0x08u && pro == 0x50u) {
                        foundBot = TRUE;
                        break;
                    }
                }
            }
            if (foundBot) {
                /* Brief 200 ms settle so sibling USB devices finish enumerating too */
                XhciWin98Yield(ext, 200000u);
                xhci_poll_ports(&ext->Hc);
                break;
            }
            XhciWin98Yield(ext, 100000u);
            xhci_poll_ports(&ext->Hc);
        }
    }
#endif
    XhciReleaseSyncCoreLock(ext);
    XhciSyncPdoList(ext);
    KeReleaseMutex(&ext->EnumMutex, FALSE);

    /* Phase 5: Start periodic hot-plug polling timer (and event poll fallback if no IRQ) */
    {
        LARGE_INTEGER due;
        due.QuadPart = -((LONGLONG)XHCI_HOTPLUG_PERIOD_MS * 10000LL);
        KeSetTimerEx(&ext->HotplugTimer, due, XHCI_HOTPLUG_PERIOD_MS, &ext->HotplugDpc);
    }
    if (ext->PollingMode) {
        LARGE_INTEGER pollDue;
        pollDue.QuadPart = -((LONGLONG)XHCI_POLL_PERIOD_MS * 10000LL);
        KeSetTimerEx(&ext->PollTimer, pollDue, XHCI_POLL_PERIOD_MS, &ext->PollDpc);
    }

    return STATUS_SUCCESS;
}

#ifdef WIN2K
static BOOLEAN NTAPI XhciSyncStopHw(PVOID Ctx) {
    PXHCI_FDO_EXT ext = (PXHCI_FDO_EXT)Ctx;
    if (ext->Hc.running) {
        xhci_stop(&ext->Hc);
    }
    return TRUE;
}
#endif

static VOID XhciCleanup(PXHCI_FDO_EXT ext, BOOLEAN isRemove) {
    ULONG i;
    KIRQL oldIrql;

    KeAcquireSpinLock(&ext->Lock, &oldIrql);
    ext->Stopping = TRUE;
    ext->Started  = FALSE;
    KeReleaseSpinLock(&ext->Lock, oldIrql);

    if (ext->Takeover) {
        KeCancelTimer(&ext->HotplugTimer);
        KeRemoveQueueDpc(&ext->HotplugDpc);
        KeCancelTimer(&ext->PollTimer);
        KeRemoveQueueDpc(&ext->PollDpc);
        ext->PollingMode = FALSE;

        /* Wait for any queued hot-plug / pipe-reset work items to finish completely */
        KeWaitForSingleObject(&ext->HotplugIdleEvent, Executive, KernelMode, FALSE, NULL);
        KeWaitForSingleObject(&ext->PipeResetDoneEvent, Executive, KernelMode, FALSE, NULL);

        /* Wait for any active enumeration / PnP core caller to exit */
        KeWaitForSingleObject(&ext->EnumMutex, Executive, KernelMode, FALSE, NULL);
        if (ext->Hc.running) {
#ifdef WIN2K
            if (ext->InterruptObj) {
                KeSynchronizeExecution(ext->InterruptObj, XhciSyncStopHw, ext);
            } else {
                KeAcquireSpinLock(&ext->Lock, &oldIrql);
                xhci_stop(&ext->Hc);
                KeReleaseSpinLock(&ext->Lock, oldIrql);
            }
#else
            KeAcquireSpinLock(&ext->Lock, &oldIrql);
            xhci_stop(&ext->Hc);
            KeReleaseSpinLock(&ext->Lock, oldIrql);
#endif
        }
        if (ext->InterruptObj) {
            IoDisconnectInterrupt(ext->InterruptObj);
            ext->InterruptObj = NULL;
        }
        KeRemoveQueueDpc(&ext->EvtDpc);
        KeWaitForSingleObject(&ext->DpcIdleEvent, Executive, KernelMode, FALSE, NULL);

        if (ext->Hc.initialized) {
            /* Interrupts, timers, and DPCs are all stopped; call at PASSIVE_LEVEL without Lock */
            xhci_destroy(&ext->Hc);
        }
        XhciDrainCompletedIrps(ext);

        for (i = 0; i < ext->NumPdos; i++) {
            if (ext->Pdos[i]) {
                PXHCI_PDO_EXT pe = (PXHCI_PDO_EXT)ext->Pdos[i]->DeviceExtension;
                pe->Present = FALSE;
                pe->Started = FALSE;
                if (isRemove) {
                    if (pe->SynthCfgDesc) {
                        W98Free(pe->SynthCfgDesc);
                        pe->SynthCfgDesc = NULL;
                    }
                    IoDeleteDevice(ext->Pdos[i]);
                    ext->Pdos[i] = NULL;
                }
            }
        }
        if (isRemove) {
            ext->NumPdos = 0;
        }
        KeReleaseMutex(&ext->EnumMutex, FALSE);
    }

    if (ext->MmioBase) {
        MmUnmapIoSpace(ext->MmioBase, ext->MmioLength);
        ext->MmioBase      = NULL;
        ext->PassiveOpBase = NULL;
    }
}

static NTSTATUS NTAPI XhciCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI XhciDeviceControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PXHCI_COMMON_EXT common = (PXHCI_COMMON_EXT)DevObj->DeviceExtension;
    PXHCI_FDO_EXT ext;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (common->IsPdo) return W98CompleteIrp(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    ext = (PXHCI_FDO_EXT)DevObj->DeviceExtension;
    if (!ext->Started || !ext->MmioBase) return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);

    if (code == IOCTL_XHCI_INFO &&
        sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(XHCI_INFO_RESP)) {
        PXHCI_INFO_RESP r = (PXHCI_INFO_RESP)Irp->AssociatedIrp.SystemBuffer;
        if (ext->Takeover && ext->Hc.op_base) {
            r->HciVersion      = ext->Hc.hci_version;
            r->MaxSlots        = ext->Hc.max_slots;
            r->MaxPorts        = ext->Hc.max_ports;
            r->UsbCmd          = osal_r32(ext->Hc.op_base, 0x00);
            r->UsbSts          = osal_r32(ext->Hc.op_base, 0x04);
            r->EventsProcessed = ext->Hc.events_processed;
        } else {
            r->HciVersion      = ext->PassiveVersion;
            r->MaxSlots        = ext->PassiveMaxSlots;
            r->MaxPorts        = ext->PassiveMaxPorts;
            r->UsbCmd          = ext->PassiveOpBase ? w98_read32(ext->PassiveOpBase, 0x00) : 0;
            r->UsbSts          = ext->PassiveOpBase ? w98_read32(ext->PassiveOpBase, 0x04) : 0;
            r->EventsProcessed = 0;
        }
        status = STATUS_SUCCESS;
        info   = sizeof(XHCI_INFO_RESP);
    } else if (code == IOCTL_XHCI_PORT_STATUS &&
               sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(XHCI_PORT_REQ) &&
               sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(XHCI_PORT_REQ)) {
        PXHCI_PORT_REQ pr = (PXHCI_PORT_REQ)Irp->AssociatedIrp.SystemBuffer;
        UCHAR maxPorts = ext->Takeover ? ext->Hc.max_ports : ext->PassiveMaxPorts;
        if (pr->PortIndex < maxPorts) {
            pr->PortSc = ext->Takeover
                         ? xhci_read_portsc(&ext->Hc, (uint8_t)pr->PortIndex)
                         : w98_read32(ext->PassiveOpBase, 0x400u + pr->PortIndex * 0x10u);
            status = STATUS_SUCCESS;
            info   = sizeof(XHCI_PORT_REQ);
        } else {
            status = STATUS_INVALID_PARAMETER;
        }
    }

    return W98CompleteIrp(Irp, status, info);
}

static NTSTATUS NTAPI XhciPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PXHCI_COMMON_EXT common = (PXHCI_COMMON_EXT)DevObj->DeviceExtension;
    PXHCI_FDO_EXT ext;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    if (common->IsPdo) return XhciPdoPnp(DevObj, Irp);
    ext = (PXHCI_FDO_EXT)DevObj->DeviceExtension;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        return W98CompleteIrp(Irp, XhciStartDevice(ext, Irp), 0);

    case IRP_MN_QUERY_DEVICE_RELATIONS:
        if (sp->Parameters.QueryDeviceRelations.Type == BusRelations && ext->Takeover) {
            ULONG i, count = 0;
            PDEVICE_RELATIONS rel;

            KeWaitForSingleObject(&ext->EnumMutex, Executive, KernelMode, FALSE, NULL);
            for (i = 0; i < ext->NumPdos; i++) {
                if (ext->Pdos[i] && ((PXHCI_PDO_EXT)ext->Pdos[i]->DeviceExtension)->Present) {
                    count++;
                }
            }
            rel = (PDEVICE_RELATIONS)W98AllocPaged(
                FIELD_OFFSET(DEVICE_RELATIONS, Objects) +
                (count ? count : 1u) * sizeof(PDEVICE_OBJECT));
            if (!rel) {
                KeReleaseMutex(&ext->EnumMutex, FALSE);
                return W98CompleteIrp(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
            }
            rel->Count = 0;
            for (i = 0; i < ext->NumPdos; i++) {
                if (ext->Pdos[i] && ((PXHCI_PDO_EXT)ext->Pdos[i]->DeviceExtension)->Present) {
                    rel->Objects[rel->Count++] = ext->Pdos[i];
                    ObReferenceObject(ext->Pdos[i]);
                }
            }
            KeReleaseMutex(&ext->EnumMutex, FALSE);

            Irp->IoStatus.Information = (ULONG_PTR)rel;
            Irp->IoStatus.Status      = STATUS_SUCCESS;
        }
        return W98PassDownIrp(ext->LowerDevice, Irp);

    case IRP_MN_STOP_DEVICE:
        XhciCleanup(ext, FALSE);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);

    case IRP_MN_SURPRISE_REMOVAL:
        XhciCleanup(ext, FALSE);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);

    case IRP_MN_REMOVE_DEVICE:
        XhciCleanup(ext, TRUE);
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

#ifdef WIN2K
    case IRP_MN_DEVICE_USAGE_NOTIFICATION:
        if (sp->Parameters.UsageNotification.InPath) {
            DevObj->Flags &= ~DO_POWER_PAGABLE;
        }
        return W98PassDownIrp(ext->LowerDevice, Irp);
#endif

    default:
        return W98PassDownIrp(ext->LowerDevice, Irp);
    }
}

static NTSTATUS NTAPI XhciPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PXHCI_COMMON_EXT common = (PXHCI_COMMON_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    if (common->IsPdo) {
        NTSTATUS st = STATUS_SUCCESS;
        if (sp->MinorFunction == IRP_MN_WAIT_WAKE || sp->MinorFunction == IRP_MN_POWER_SEQUENCE) {
            st = STATUS_NOT_SUPPORTED;
        } else if (sp->MinorFunction == IRP_MN_SET_POWER) {
            PoSetPowerState(DevObj, sp->Parameters.Power.Type, sp->Parameters.Power.State);
        }
        PoStartNextPowerIrp(Irp);
        return W98CompleteIrp(Irp, st, 0);
    }
    if (sp->MinorFunction == IRP_MN_SET_POWER &&
        ((sp->Parameters.Power.Type == DevicePowerState &&
          sp->Parameters.Power.State.DeviceState == PowerDeviceD3) ||
         (sp->Parameters.Power.Type == SystemPowerState &&
          sp->Parameters.Power.State.SystemState >= PowerSystemHibernate))) {
        PXHCI_FDO_EXT ext = (PXHCI_FDO_EXT)DevObj->DeviceExtension;
        if (ext->Takeover && ext->Hc.running) {
            KIRQL oldIrql;
#ifdef WIN2K
            if (ext->InterruptObj) {
                KeSynchronizeExecution(ext->InterruptObj, XhciSyncStopHw, ext);
            } else {
                KeAcquireSpinLock(&ext->Lock, &oldIrql);
                xhci_stop(&ext->Hc);
                KeReleaseSpinLock(&ext->Lock, oldIrql);
            }
#else
            KeAcquireSpinLock(&ext->Lock, &oldIrql);
            xhci_stop(&ext->Hc);
            KeReleaseSpinLock(&ext->Lock, oldIrql);
#endif
        }
    }
    return W98DefaultPower(((PXHCI_FDO_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI XhciSystemControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PXHCI_COMMON_EXT common = (PXHCI_COMMON_EXT)DevObj->DeviceExtension;
    if (common->IsPdo) {
        return W98CompleteIrp(Irp, Irp->IoStatus.Status, Irp->IoStatus.Information);
    }
    return W98PassDownIrp(((PXHCI_FDO_EXT)DevObj->DeviceExtension)->LowerDevice, Irp);
}

static NTSTATUS NTAPI XhciAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo) {
    UNICODE_STRING devName, symLink;
    PDEVICE_OBJECT fdo = NULL;
    PXHCI_FDO_EXT ext;
    NTSTATUS status;

    RtlInitUnicodeString(&devName, L"\\Device\\LPXHCI0");
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\LPXHCI0");
    status = IoCreateDevice(DriverObject, sizeof(XHCI_FDO_EXT), &devName,
                            FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
    if (!NT_SUCCESS(status)) return status;

    ext = (PXHCI_FDO_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(XHCI_FDO_EXT));
    ext->Common.IsPdo = FALSE;
    ext->Common.Fdo   = ext;
    ext->Self         = fdo;
    ext->Pdo          = Pdo;
    ext->SymLink      = symLink;

    KeInitializeSpinLock(&ext->Lock);
    KeInitializeMutex(&ext->EnumMutex, 0);
    KeInitializeEvent(&ext->WakeEvent, NotificationEvent, FALSE);
    InitializeListHead(&ext->DoneIrpList);

    KeInitializeDpc(&ext->EvtDpc, XhciEvtDpc, ext);
    KeInitializeTimer(&ext->PollTimer);
    KeInitializeDpc(&ext->PollDpc, XhciEvtDpc, ext);
    KeInitializeTimer(&ext->HotplugTimer);
    KeInitializeDpc(&ext->HotplugDpc, XhciHotplugTimerDpc, ext);
    ExInitializeWorkItem(&ext->HotplugWork, XhciHotplugWorkRoutine, ext);
    KeInitializeEvent(&ext->HotplugIdleEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&ext->PipeResetDoneEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&ext->DpcIdleEvent, NotificationEvent, TRUE);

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

static VOID NTAPI XhciUnload(PDRIVER_OBJECT DriverObject) {
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
#ifdef WIN2K
    if (RegistryPath && RegistryPath->Buffer && RegistryPath->Length > 0) {
        ULONG chars = RegistryPath->Length / sizeof(WCHAR);
        ULONG i;
        if (chars > 127u) chars = 127u;
        for (i = 0; i < chars; i++) {
            g_XhciServiceRegPath[i] = RegistryPath->Buffer[i];
        }
        g_XhciServiceRegPath[chars] = L'\0';
    }
#else
    UNREFERENCED_PARAMETER(RegistryPath);
#endif
    DriverObject->DriverExtension->AddDevice = XhciAddDevice;
    DriverObject->DriverUnload = XhciUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = XhciCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = XhciCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = XhciDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = XhciInternalIoctl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = XhciPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = XhciPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = XhciSystemControl;
    return STATUS_SUCCESS;
}
