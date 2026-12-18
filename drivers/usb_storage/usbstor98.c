/*
 * usbstor98.c - Windows 98 / 98SE WDM USB Mass Storage Bulk-Only Transport Driver
 *
 * Hardware:
 *   - USB\VID_090C&PID_1000 (Samsung Flash Drive FIT, BOT)
 *   - USB\VID_05E3&PID_0761 (Genesys Logic USB Storage / Card Reader, BOT)
 *   - USB\Class_08&SubClass_06&Prot_50 (Generic USB Mass Storage BOT)
 *
 * Architecture:
 *   - Built on top of common/hwcore/usb_bot.c + common/hwcore/osal_win98.c
 *   - Binds to USB device PDOs created by xhci98.sys (or stock Win98 USBD)
 *   - Supports multiple simultaneous devices and up to 8 LUNs per device
 *   - Serializes all BOT transactions per USB device via a non-blocking
 *     FIFO queue + PASSIVE_LEVEL system worker item (ExQueueWorkItem)
 *   - Bridges directly to our native Windows 98 IOS Port Driver (usbmsc98.pdr)
 *     via VMM Get_DDB(0, "USBMSC98") -> DDB_Reference_Data -> USBMSC_BRIDGE_TABLE,
 *     exposing real Windows 98 drive letters (FAT16/FAT32 read & write) without
 *     requiring Windows ME's NTMAP.SYS / NTMAPHLP.PDR.
 *   - Handles PnP start/stop/remove/surprise-removal and Power IRPs cleanly.
 */

#include "../../common/win98_wdm.h"
#include "../../common/hwcore/usb_bot.h"
#include "usbmsc_bridge.h"

#include <usbdi.h>
#include <usbdlib.h>
#include "../../common/win98_usbd_helper.h"

#ifndef IRP_MN_SURPRISE_REMOVAL
#define IRP_MN_SURPRISE_REMOVAL 0x17
#endif

#ifndef USBD_STATUS_BABBLE_DETECTED
#define USBD_STATUS_BABBLE_DETECTED ((USBD_STATUS)0xC0000012)
#endif

#ifndef USBD_STATUS_BUFFER_OVERRUN
#define USBD_STATUS_BUFFER_OVERRUN  ((USBD_STATUS)0xC000000C)
#endif

#define USBSTOR_MAX_LUNS        8u

/* Diagnostic user-mode IOCTLs (preserved for compatibility) */
#define IOCTL_USBSTOR_SCSI_CMD  CTL_CODE(FILE_DEVICE_MASS_STORAGE, 0x860, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_USBSTOR_CAPACITY  CTL_CODE(FILE_DEVICE_MASS_STORAGE, 0x861, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _USBSTOR_SCSI_REQ {
    UCHAR  CdbLen;
    UCHAR  DataIn;
    UCHAR  Lun;
    UCHAR  Reserved;
    ULONG  DataLen;
    UCHAR  Cdb[16];
    UCHAR  Data[512];
} USBSTOR_SCSI_REQ, *PUSBSTOR_SCSI_REQ;

typedef struct _USBSTOR_CAP {
    ULONG LastLba;
    ULONG BlockSize;
} USBSTOR_CAP, *PUSBSTOR_CAP;

struct _USBSTOR_DEV_EXT;

typedef struct _USBSTOR_LUN_CTX {
    struct _USBSTOR_DEV_EXT *DevExt;
    UCHAR                    Lun;
    BOOLEAN                  Registered;
    INT                      PdrSlot;
    usb_bot_lun_info_t       Info;
} USBSTOR_LUN_CTX, *PUSBSTOR_LUN_CTX;

typedef struct _USBSTOR_IO_NODE {
    LIST_ENTRY       Link;
    PUSBSTOR_LUN_CTX LunCtx;
    USBMSC_IO_REQ    Req;
} USBSTOR_IO_NODE, *PUSBSTOR_IO_NODE;

typedef struct _USBSTOR_DEV_EXT {
    PDEVICE_OBJECT      Self;
    PDEVICE_OBJECT      Pdo;
    PDEVICE_OBJECT      LowerDevice;

    USBD_PIPE_HANDLE    BulkInPipe;
    USBD_PIPE_HANDLE    BulkOutPipe;
    UCHAR               InterfaceNumber;
    UCHAR               InterfaceSubClass;
    UCHAR               MaxLun;
    BOOLEAN             Started;
    BOOLEAN             Removed;
    BOOLEAN             SurpriseRemoved;
    BOOLEAN             PoweredDown;
    BOOLEAN             RemoveRefReleased;

    LONG                IoCount;
    KEVENT              RemoveEvent;

    usb_bot_dev_t       Bot;
    USBSTOR_LUN_CTX     Luns[USBSTOR_MAX_LUNS];

    /* Per-device request serialization */
    KSPIN_LOCK          QueueLock;
    LIST_ENTRY          IoQueue;
    PIRP                ActiveIrp;
    WORK_QUEUE_ITEM     WorkItem;
    BOOLEAN             WorkerScheduled;
    KEVENT              WorkerIdleEvent;
    KMUTEX              BotMutex;

    USBMSC_BRIDGE_TABLE *Bridge;
    ULONG               DiagLoadErr;
    ULONG               DiagDdb;

    UNICODE_STRING      SymLink;
    WCHAR               DevNameBuf[32];
    WCHAR               SymLinkBuf[32];
} USBSTOR_DEV_EXT, *PUSBSTOR_DEV_EXT;

static LONG g_UsbStorInstance = -1;

/* ---- VMM Get_DDB Rendezvous to usbmsc98.pdr ---------------------------- */

#pragma pack(push, 1)
typedef struct _WIN98_DDB_HDR {
    ULONG  Next;
    USHORT SdkVersion;
    USHORT ReqDeviceNumber;
    UCHAR  MajorVersion;
    UCHAR  MinorVersion;
    USHORT Flags;
    CHAR   Name[8];
    ULONG  InitOrder;
    ULONG  ControlProc;
    ULONG  V86ApiProc;
    ULONG  PmApiProc;
    ULONG  V86ApiCsIp;
    ULONG  PmApiCsIp;
    ULONG  ReferenceData;
} WIN98_DDB_HDR;
#pragma pack(pop)

typedef ULONG (__cdecl *PFN_VMM_GET_DDB_THUNK)(const CHAR *name8);
typedef ULONG (__cdecl *PFN_VXDLDR_LOAD_THUNK)(const CHAR *path, ULONG *outErr);

static PVOID g_GetDdbThunkMem = NULL;
static PVOID g_LoadVxdThunkMem = NULL;

/*
 * Allocates writable NonPagedPool stubs invoking VMM_Get_DDB (0x00010146) and
 * VXDLDR_LoadDevice (0x00270001). Putting the INT 20h VxDCalls inside
 * NonPagedPool ensures VMM can safely patch the 6-byte dynamic links in place
 * without touching PE32 .text pages.
 */
static VOID StorInitVmmThunks(VOID) {
    static const UCHAR getDdbCode[17] = {
        0x57,                         /* push edi                  */
        0x8B, 0x7C, 0x24, 0x08,       /* mov  edi, [esp+8]         */
        0x31, 0xC0,                   /* xor  eax, eax (by name)   */
        0xCD, 0x20,                   /* int  20h (VMMCall)        */
        0x46, 0x01, 0x01, 0x00,       /* dd   00010146h (Get_DDB)  */
        0x89, 0xC8,                   /* mov  eax, ecx             */
        0x5F,                         /* pop  edi                  */
        0xC3                          /* ret                       */
    };
    static const UCHAR loadVxdCode[41] = {
        0x52,                               /* push edx                       */
        0x51,                               /* push ecx                       */
        0x8B, 0x54, 0x24, 0x0C,             /* mov  edx, [esp+12] (path)      */
        0x31, 0xC0,                         /* xor  eax, eax                  */
        0x40,                               /* inc  eax (VXDLDR_INIT_DEVICE)  */
        0xCD, 0x20,                         /* int  20h (VxDCall)             */
        0x01, 0x00, 0x27, 0x00,             /* dd   00270001h (LoadDevice)    */
        0x72, 0x0D,                         /* jc   short fail (+13 bytes)    */
        0x8B, 0x4C, 0x24, 0x10,             /* mov  ecx, [esp+16] (outErr)    */
        0xC7, 0x01, 0x00, 0x00, 0x00, 0x00, /* mov  dword ptr [ecx], 0        */
        0x59,                               /* pop  ecx                       */
        0x5A,                               /* pop  edx                       */
        0xC3,                               /* ret (EAX = DDB)                */
        0x8B, 0x4C, 0x24, 0x10,             /* mov  ecx, [esp+16] (outErr)    */
        0x89, 0x01,                         /* mov  [ecx], eax                */
        0x31, 0xC0,                         /* xor  eax, eax                  */
        0x59,                               /* pop  ecx                       */
        0x5A,                               /* pop  edx                       */
        0xC3                                /* ret                            */
    };

    if (!g_GetDdbThunkMem) {
        PUCHAR buf = (PUCHAR)W98AllocNonPaged(32);
        if (buf) {
            RtlMoveMemory(buf, getDdbCode, sizeof(getDdbCode));
            g_GetDdbThunkMem = buf;
        }
    }
    if (!g_LoadVxdThunkMem) {
        PUCHAR buf = (PUCHAR)W98AllocNonPaged(64);
        if (buf) {
            RtlMoveMemory(buf, loadVxdCode, sizeof(loadVxdCode));
            g_LoadVxdThunkMem = buf;
        }
    }
}

static VOID StorFreeVmmThunks(VOID) {
    if (g_GetDdbThunkMem) {
        W98Free(g_GetDdbThunkMem);
        g_GetDdbThunkMem = NULL;
    }
    if (g_LoadVxdThunkMem) {
        W98Free(g_LoadVxdThunkMem);
        g_LoadVxdThunkMem = NULL;
    }
}

static USBMSC_BRIDGE_TABLE *StorFindPdrBridge(PUSBSTOR_DEV_EXT ext) {
    static const CHAR pdrName[8] = { 'U','S','B','M','S','C','9','8' };
    static const CHAR pdrRelPath[] = "IOSUBSYS\\USBMSC98.PDR";
    static const CHAR pdrAbsPath[] = "C:\\WINDOWS\\SYSTEM\\IOSUBSYS\\USBMSC98.PDR";
    PFN_VMM_GET_DDB_THUNK getDdb;
    PFN_VXDLDR_LOAD_THUNK loadVxd;
    WIN98_DDB_HDR *ddb;
    const UCHAR *drp;
    ULONG bridgeAddr;
    USBMSC_BRIDGE_TABLE *tbl;
    ULONG addr;
    ULONG loadErr = 0;

    StorInitVmmThunks();
    if (!g_GetDdbThunkMem) {
        return NULL;
    }

    getDdb = (PFN_VMM_GET_DDB_THUNK)g_GetDdbThunkMem;
    addr = getDdb(pdrName);
    if (!addr && g_LoadVxdThunkMem) {
        loadVxd = (PFN_VXDLDR_LOAD_THUNK)g_LoadVxdThunkMem;
        addr = loadVxd(pdrRelPath, &loadErr);
        if (!addr) {
            addr = loadVxd(pdrAbsPath, &loadErr);
        }
        if (!addr) {
            addr = getDdb(pdrName);
        }
    }
    if (ext) {
        ext->DiagLoadErr = loadErr;
        ext->DiagDdb = addr;
    }
    if (!addr) {
        return NULL;
    }

    ddb = (WIN98_DDB_HDR *)(ULONG_PTR)addr;
    if (memcmp(ddb->Name, pdrName, 8) != 0) {
        return NULL;
    }
    if (!ddb->ReferenceData) {
        return NULL;
    }

    drp = (const UCHAR *)(ULONG_PTR)ddb->ReferenceData;
    if (memcmp(drp, pdrName, 8) != 0) {
        return NULL;
    }
    bridgeAddr = *(const ULONG *)(drp + 0x2E);
    if (!bridgeAddr) {
        return NULL;
    }

    tbl = (USBMSC_BRIDGE_TABLE *)(ULONG_PTR)bridgeAddr;
    if (tbl->magic != USBMSC_BRIDGE_MAGIC ||
        tbl->version != USBMSC_BRIDGE_VERSION ||
        tbl->size < sizeof(USBMSC_BRIDGE_TABLE) ||
        !tbl->pdr_register_lun ||
        !tbl->pdr_unregister_lun ||
        !tbl->pdr_complete_io) {
        return NULL;
    }
    return tbl;
}

/* ---- WDM URB Submission & BOT Transport Callbacks ---------------------- */

#define USBSTOR_BULK_TIMEOUT_MS 10000u
#define USBSTOR_CTRL_TIMEOUT_MS 5000u

static NTSTATUS StorSubmitUrb(PUSBSTOR_DEV_EXT ext, PURB urb, ULONG timeoutMs) {
    KEVENT event;
    PIRP irp;
    PIO_STACK_LOCATION sp;
    KIRQL oldIrql;
    NTSTATUS status;

    if (!ext || !ext->LowerDevice || ext->Removed || ext->SurpriseRemoved) {
        return STATUS_DEVICE_REMOVED;
    }

    KeInitializeEvent(&event, NotificationEvent, FALSE);
    irp = IoAllocateIrp(ext->LowerDevice->StackSize, FALSE);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;

    sp = IoGetNextIrpStackLocation(irp);
    sp->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    sp->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    sp->Parameters.Others.Argument1 = urb;
    IoSetCompletionRoutine(irp, W98SyncCompletion, &event, TRUE, TRUE, TRUE);

    KeAcquireSpinLock(&ext->QueueLock, &oldIrql);
    if (ext->Removed || ext->SurpriseRemoved) {
        KeReleaseSpinLock(&ext->QueueLock, oldIrql);
        IoFreeIrp(irp);
        return STATUS_DEVICE_REMOVED;
    }
    ext->ActiveIrp = irp;
    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    status = IoCallDriver(ext->LowerDevice, irp);
    if (status == STATUS_PENDING) {
        LARGE_INTEGER due;
        NTSTATUS waitSt;
        due.QuadPart = -((LONGLONG)timeoutMs * 10000LL);
        waitSt = KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, &due);
        if (waitSt == STATUS_TIMEOUT) {
            IoCancelIrp(irp);
            KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
            status = STATUS_IO_TIMEOUT;
        } else {
            status = irp->IoStatus.Status;
        }
    }

    KeAcquireSpinLock(&ext->QueueLock, &oldIrql);
    ext->ActiveIrp = NULL;
    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    IoFreeIrp(irp);
    return status;
}

static int StorMapUrbResult(NTSTATUS status, USBD_STATUS urbStatus,
                            uint32_t requested, uint32_t actual) {
    if (urbStatus == USBD_STATUS_STALL_PID) {
        return USB_BOT_XFER_STALLED;
    }
    if (urbStatus == USBD_STATUS_BABBLE_DETECTED ||
        urbStatus == USBD_STATUS_BUFFER_OVERRUN) {
        return USB_BOT_XFER_OVERFLOW;
    }
    if (NT_SUCCESS(status) && USBD_SUCCESS(urbStatus)) {
        if (actual < requested) {
            return USB_BOT_XFER_SHORT;
        }
        return USB_BOT_XFER_OK;
    }
    if (status == STATUS_DEVICE_DATA_ERROR && urbStatus != 0) {
        /* Some Win98 HCDs report STALL via STATUS_DEVICE_DATA_ERROR */
        if ((urbStatus & 0x0FFFFFFFu) == 0x00000004u) {
            return USB_BOT_XFER_STALLED;
        }
    }
    return USB_BOT_XFER_ERROR;
}

static int WdmBotBulkOut(void *ctx, const void *buf, uint32_t len, uint32_t *actual) {
    PUSBSTOR_DEV_EXT ext = (PUSBSTOR_DEV_EXT)ctx;
    struct _URB_BULK_OR_INTERRUPT_TRANSFER urb;
    NTSTATUS status;

    if (actual) *actual = 0;
    RtlZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER;
    urb.PipeHandle = ext->BulkOutPipe;
    urb.TransferFlags = USBD_TRANSFER_DIRECTION_OUT;
    urb.TransferBufferLength = len;
    urb.TransferBuffer = (PVOID)buf;

    status = StorSubmitUrb(ext, (PURB)&urb, USBSTOR_BULK_TIMEOUT_MS);
    if (actual) *actual = urb.TransferBufferLength;
    return StorMapUrbResult(status, urb.Hdr.Status, len, urb.TransferBufferLength);
}

static int WdmBotBulkIn(void *ctx, void *buf, uint32_t len, uint32_t *actual) {
    PUSBSTOR_DEV_EXT ext = (PUSBSTOR_DEV_EXT)ctx;
    struct _URB_BULK_OR_INTERRUPT_TRANSFER urb;
    NTSTATUS status;

    if (actual) *actual = 0;
    RtlZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER;
    urb.PipeHandle = ext->BulkInPipe;
    urb.TransferFlags = USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK;
    urb.TransferBufferLength = len;
    urb.TransferBuffer = buf;

    status = StorSubmitUrb(ext, (PURB)&urb, USBSTOR_BULK_TIMEOUT_MS);
    if (actual) *actual = urb.TransferBufferLength;
    return StorMapUrbResult(status, urb.Hdr.Status, len, urb.TransferBufferLength);
}

static int WdmBotControl(void *ctx, uint8_t req_type, uint8_t req,
                         uint16_t value, uint16_t index,
                         void *data, uint16_t len, uint32_t *actual) {
    PUSBSTOR_DEV_EXT ext = (PUSBSTOR_DEV_EXT)ctx;
    struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST urb;
    NTSTATUS status;

    if (actual) *actual = 0;
    RtlZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_CLASS_INTERFACE;
    urb.TransferFlags = (req_type & 0x80u)
                        ? (USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK)
                        : USBD_TRANSFER_DIRECTION_OUT;
    urb.TransferBufferLength = len;
    urb.TransferBuffer = data;
    urb.Request = req;
    urb.Value = value;
    urb.Index = index;

    status = StorSubmitUrb(ext, (PURB)&urb, USBSTOR_CTRL_TIMEOUT_MS);
    if (actual) *actual = urb.TransferBufferLength;
    return StorMapUrbResult(status, urb.Hdr.Status, len, urb.TransferBufferLength);
}

static int WdmBotClearHalt(void *ctx, int is_bulk_in) {
    PUSBSTOR_DEV_EXT ext = (PUSBSTOR_DEV_EXT)ctx;
    struct _URB_PIPE_REQUEST urb;
    NTSTATUS status;

    RtlZeroMemory(&urb, sizeof(urb));
    urb.Hdr.Length = sizeof(urb);
    urb.Hdr.Function = URB_FUNCTION_RESET_PIPE;
    urb.PipeHandle = is_bulk_in ? ext->BulkInPipe : ext->BulkOutPipe;

    status = StorSubmitUrb(ext, (PURB)&urb, USBSTOR_CTRL_TIMEOUT_MS);
    return (NT_SUCCESS(status) && USBD_SUCCESS(urb.Hdr.Status))
           ? USB_BOT_XFER_OK : USB_BOT_XFER_ERROR;
}

static const usb_bot_ops_t g_WdmBotOps = {
    WdmBotBulkOut,
    WdmBotBulkIn,
    WdmBotControl,
    WdmBotClearHalt
};

/* ---- BOT Result -> Windows 98 IOS IORS_* Status Mapping ---------------- */

static uint16_t StorMapBotToIosStatus(int rc, const usb_bot_result_t *res) {
    if (rc == USB_BOT_OK) {
        return USBMSC_IORS_SUCCESS;
    }
    if (rc == USB_BOT_CMD_FAILED && res && res->sense_valid) {
        switch (res->sense_key) {
        case SCSI_SENSE_NOT_READY:
            if (res->asc == SCSI_ASC_MEDIUM_NOT_PRESENT) {
                return USBMSC_IORS_NO_MEDIA;
            }
            return USBMSC_IORS_NOT_READY;
        case SCSI_SENSE_UNIT_ATTENTION:
            if (res->asc == SCSI_ASC_MEDIUM_CHANGED) {
                return USBMSC_IORS_UNCERTAIN_MEDIA;
            }
            return USBMSC_IORS_UNCERTAIN_MEDIA;
        case SCSI_SENSE_DATA_PROTECT:
            return USBMSC_IORS_WRITE_PROTECT;
        case SCSI_SENSE_MEDIUM_ERROR:
            return USBMSC_IORS_MEDIA_ERROR;
        case SCSI_SENSE_ILLEGAL_REQUEST:
            return USBMSC_IORS_INVALID_SECTOR;
        default:
            return USBMSC_IORS_DEVICE_ERROR;
        }
    }
    return USBMSC_IORS_DEVICE_ERROR;
}

/* ---- Serialized Async Worker for IOS Bridge Requests ------------------- */

static uint16_t StorExecuteBridgeReq(PUSBSTOR_DEV_EXT ext, PUSBSTOR_LUN_CTX lctx,
                                     const USBMSC_IO_REQ *req) {
    usb_bot_result_t res;
    uint32_t blk_sz = lctx->Info.block_size ? lctx->Info.block_size : 512u;
    uint32_t cur_lba;
    uint32_t i;
    int rc = USB_BOT_OK;

    if (!ext->Started || ext->Removed || ext->SurpriseRemoved || ext->PoweredDown) {
        return USBMSC_IORS_NO_MEDIA;
    }

    switch (req->op) {
    case USBMSC_OP_READ:
    case USBMSC_OP_WRITE:
        cur_lba = req->lba;
        for (i = 0; i < req->sg_count && i < USBMSC_MAX_SG; i++) {
            uint32_t seg_secs = req->sg[i].sectors;
            void *seg_buf = req->sg[i].buf;
            if (seg_secs == 0 || !seg_buf) continue;

            if (req->op == USBMSC_OP_READ) {
                rc = usb_bot_read10(&ext->Bot, lctx->Lun, cur_lba, seg_secs,
                                    blk_sz, seg_buf, &res);
            } else {
                rc = usb_bot_write10(&ext->Bot, lctx->Lun, cur_lba, seg_secs,
                                     blk_sz, seg_buf, &res);
            }
            if (rc != USB_BOT_OK) {
                return StorMapBotToIosStatus(rc, &res);
            }
            if (res.residue > 0) {
                return USBMSC_IORS_DEVICE_ERROR;
            }
            cur_lba += seg_secs;
        }
        return USBMSC_IORS_SUCCESS;

    case USBMSC_OP_VERIFY:
    case USBMSC_OP_MEDIA_CHECK: {
        uint8_t was_ready = lctx->Info.media_ready;
        rc = usb_bot_test_unit_ready(&ext->Bot, lctx->Lun, &res);
        if (rc == USB_BOT_OK) {
            if (!was_ready) {
                uint32_t last_lba = 0, bsz = 512u;
                int wp = 0;
                uint8_t ms_buf[8];
                lctx->Info.media_ready = 1;
                if (usb_bot_read_capacity10(&ext->Bot, lctx->Lun, &last_lba, &bsz, &res) == USB_BOT_OK && bsz > 0) {
                    lctx->Info.last_lba = last_lba;
                    lctx->Info.total_sectors = (last_lba == 0xFFFFFFFFu)
                                               ? 0xFFFFFFFFu : (last_lba + 1u);
                    lctx->Info.block_size = bsz;
                }
                if (usb_bot_mode_sense6(&ext->Bot, lctx->Lun, 0x3Fu,
                                        ms_buf, sizeof(ms_buf), &wp, &res) == USB_BOT_OK) {
                    lctx->Info.write_protect = wp ? 1u : 0u;
                }
                if (ext->Bridge && ext->Bridge->pdr_update_media && lctx->Registered) {
                    ext->Bridge->pdr_update_media(lctx->PdrSlot,
                                                  lctx->Info.total_sectors,
                                                  lctx->Info.block_size,
                                                  1,
                                                  lctx->Info.write_protect);
                }
                return USBMSC_IORS_UNCERTAIN_MEDIA;
            }
            lctx->Info.media_ready = 1;
            return USBMSC_IORS_SUCCESS;
        }
        if (res.sense_valid && res.sense_key == SCSI_SENSE_NOT_READY &&
            res.asc == SCSI_ASC_MEDIUM_NOT_PRESENT) {
            lctx->Info.media_ready = 0;
            if (was_ready && ext->Bridge && ext->Bridge->pdr_update_media && lctx->Registered) {
                ext->Bridge->pdr_update_media(lctx->PdrSlot,
                                              lctx->Info.total_sectors,
                                              lctx->Info.block_size,
                                              0,
                                              lctx->Info.write_protect);
            }
        }
        return StorMapBotToIosStatus(rc, &res);
    }

    case USBMSC_OP_LOCK_MEDIA:
        (void)usb_bot_prevent_allow(&ext->Bot, lctx->Lun, 1, &res);
        return USBMSC_IORS_SUCCESS;

    case USBMSC_OP_UNLOCK_MEDIA:
        (void)usb_bot_prevent_allow(&ext->Bot, lctx->Lun, 0, &res);
        return USBMSC_IORS_SUCCESS;

    case USBMSC_OP_EJECT_MEDIA: {
        usb_bot_cmd_t eject_cmd;
        (void)usb_bot_prevent_allow(&ext->Bot, lctx->Lun, 0, &res);
        RtlZeroMemory(&eject_cmd, sizeof(eject_cmd));
        eject_cmd.lun = lctx->Lun;
        eject_cmd.cdb_len = 6;
        eject_cmd.dir = USB_BOT_DIR_NONE;
        eject_cmd.cdb[0] = SCSI_OP_START_STOP_UNIT;
        eject_cmd.cdb[4] = 0x02; /* LoEj=1, Start=0 */
        (void)usb_bot_exec_scsi(&ext->Bot, &eject_cmd, &res, 0);
        return USBMSC_IORS_SUCCESS;
    }

    case USBMSC_OP_COMPUTE_GEOM: {
        uint32_t last_lba = 0, bsz = 512u;
        int wp = 0;
        uint8_t ms_buf[8];
        rc = usb_bot_read_capacity10(&ext->Bot, lctx->Lun, &last_lba, &bsz, &res);
        if (rc == USB_BOT_OK && bsz > 0) {
            lctx->Info.last_lba = last_lba;
            lctx->Info.total_sectors = (last_lba == 0xFFFFFFFFu)
                                       ? 0xFFFFFFFFu : (last_lba + 1u);
            lctx->Info.block_size = bsz;
            lctx->Info.media_ready = 1;
            if (usb_bot_mode_sense6(&ext->Bot, lctx->Lun, 0x3Fu,
                                    ms_buf, sizeof(ms_buf), &wp, &res) == USB_BOT_OK) {
                lctx->Info.write_protect = wp ? 1u : 0u;
            }
            if (ext->Bridge && ext->Bridge->pdr_update_media && lctx->Registered) {
                ext->Bridge->pdr_update_media(lctx->PdrSlot,
                                              lctx->Info.total_sectors,
                                              lctx->Info.block_size,
                                              1,
                                              lctx->Info.write_protect);
            }
            return USBMSC_IORS_SUCCESS;
        }
        return StorMapBotToIosStatus(rc, &res);
    }

    case USBMSC_OP_FLUSH: {
        usb_bot_cmd_t sync_cmd;
        if (!lctx->Info.media_ready) {
            return USBMSC_IORS_SUCCESS;
        }
        RtlZeroMemory(&sync_cmd, sizeof(sync_cmd));
        sync_cmd.lun = lctx->Lun;
        sync_cmd.cdb_len = 10;
        sync_cmd.dir = USB_BOT_DIR_NONE;
        sync_cmd.cdb[0] = SCSI_OP_SYNCHRONIZE_CACHE;
        rc = usb_bot_exec_scsi(&ext->Bot, &sync_cmd, &res, 1);
        if (rc == USB_BOT_OK) {
            return USBMSC_IORS_SUCCESS;
        }
        if (res.sense_valid && res.sense_key == SCSI_SENSE_ILLEGAL_REQUEST) {
            return USBMSC_IORS_SUCCESS;
        }
        return StorMapBotToIosStatus(rc, &res);
    }

    default:
        return USBMSC_IORS_INVALID_COMMAND;
    }
}

static VOID NTAPI StorWorkerRoutine(PVOID Context) {
    PUSBSTOR_DEV_EXT ext = (PUSBSTOR_DEV_EXT)Context;
    KIRQL oldIrql;

    for (;;) {
        PLIST_ENTRY entry = NULL;
        PUSBSTOR_IO_NODE node;
        uint16_t ios_status;

        KeAcquireSpinLock(&ext->QueueLock, &oldIrql);
        if (!IsListEmpty(&ext->IoQueue)) {
            entry = RemoveHeadList(&ext->IoQueue);
        } else {
            ext->WorkerScheduled = FALSE;
            KeSetEvent(&ext->WorkerIdleEvent, IO_NO_INCREMENT, FALSE);
            KeReleaseSpinLock(&ext->QueueLock, oldIrql);
            break;
        }
        KeReleaseSpinLock(&ext->QueueLock, oldIrql);

        node = CONTAINING_RECORD(entry, USBSTOR_IO_NODE, Link);

        KeWaitForSingleObject(&ext->BotMutex, Executive, KernelMode, FALSE, NULL);
        ios_status = StorExecuteBridgeReq(ext, node->LunCtx, &node->Req);
        KeReleaseMutex(&ext->BotMutex, FALSE);

        if (ext->Bridge && ext->Bridge->pdr_complete_io) {
            ext->Bridge->pdr_complete_io(node->Req.iop, ios_status);
        }
        W98Free(node);
    }
}

/* Non-blocking bridge callback invoked by usbmsc98.pdr from IOS calldown */
static int __cdecl StorBridgeSubmitIo(void *wdm_ctx, const USBMSC_IO_REQ *req) {
    PUSBSTOR_LUN_CTX lctx = (PUSBSTOR_LUN_CTX)wdm_ctx;
    PUSBSTOR_DEV_EXT ext;
    PUSBSTOR_IO_NODE node;
    KIRQL oldIrql;
    BOOLEAN needSchedule = FALSE;

    if (!lctx || !req || !lctx->DevExt) {
        return -1;
    }
    ext = lctx->DevExt;

    if (!ext->Started || ext->Removed || ext->SurpriseRemoved || ext->PoweredDown) {
        return -1;
    }

    node = (PUSBSTOR_IO_NODE)W98AllocNonPaged(sizeof(USBSTOR_IO_NODE));
    if (!node) {
        return -1;
    }

    node->LunCtx = lctx;
    RtlMoveMemory(&node->Req, req, sizeof(USBMSC_IO_REQ));

    KeAcquireSpinLock(&ext->QueueLock, &oldIrql);
    if (!ext->Started || ext->Removed || ext->SurpriseRemoved) {
        KeReleaseSpinLock(&ext->QueueLock, oldIrql);
        W98Free(node);
        return -1;
    }
    InsertTailList(&ext->IoQueue, &node->Link);
    if (!ext->WorkerScheduled) {
        ext->WorkerScheduled = TRUE;
        KeClearEvent(&ext->WorkerIdleEvent);
        needSchedule = TRUE;
    }
    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    if (needSchedule) {
        ExInitializeWorkItem(&ext->WorkItem, StorWorkerRoutine, ext);
        ExQueueWorkItem(&ext->WorkItem, DelayedWorkQueue);
    }
    return 0;
}

/* ---- USB Configuration & Multi-LUN Discovery --------------------------- */

static NTSTATUS StorSelectConfig(PUSBSTOR_DEV_EXT ext) {
    struct _URB_CONTROL_DESCRIPTOR_REQUEST descUrb;
    USB_CONFIGURATION_DESCRIPTOR cfgHdr;
    PUSB_CONFIGURATION_DESCRIPTOR fullCfg;
    PUSB_INTERFACE_DESCRIPTOR ifDesc;
    USBD_INTERFACE_LIST_ENTRY ifList[2];
    PURB selUrb;
    NTSTATUS status;
    ULONG i;

    RtlZeroMemory(&cfgHdr, sizeof(cfgHdr));
    RtlZeroMemory(&descUrb, sizeof(descUrb));
    descUrb.Hdr.Length = sizeof(descUrb);
    descUrb.Hdr.Function = URB_FUNCTION_GET_DESCRIPTOR_FROM_DEVICE;
    descUrb.TransferBufferLength = sizeof(cfgHdr);
    descUrb.TransferBuffer = &cfgHdr;
    descUrb.DescriptorType = USB_CONFIGURATION_DESCRIPTOR_TYPE;

    status = StorSubmitUrb(ext, (PURB)&descUrb, USBSTOR_CTRL_TIMEOUT_MS);
    if (!NT_SUCCESS(status) || cfgHdr.wTotalLength < sizeof(cfgHdr)) {
        return NT_SUCCESS(status) ? STATUS_DEVICE_DATA_ERROR : status;
    }

    fullCfg = (PUSB_CONFIGURATION_DESCRIPTOR)W98AllocNonPaged(cfgHdr.wTotalLength);
    if (!fullCfg) return STATUS_INSUFFICIENT_RESOURCES;

    descUrb.TransferBufferLength = cfgHdr.wTotalLength;
    descUrb.TransferBuffer = fullCfg;
    status = StorSubmitUrb(ext, (PURB)&descUrb, USBSTOR_CTRL_TIMEOUT_MS);
    if (!NT_SUCCESS(status)) {
        W98Free(fullCfg);
        return status;
    }

    /* Class 0x08 = Mass Storage, Protocol 0x50 = Bulk-Only Transport */
    ifDesc = W98UsbdParseConfigurationDescriptorEx(fullCfg, fullCfg, -1, -1,
                                                 USB_CLASS_MASS_STORAGE, -1,
                                                 USB_PR_BULK);
    if (!ifDesc) {
        ifDesc = W98UsbdParseConfigurationDescriptorEx(fullCfg, fullCfg, -1, -1,
                                                     -1, -1, -1);
    }
    if (!ifDesc) {
        W98Free(fullCfg);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    ext->InterfaceNumber = ifDesc->bInterfaceNumber;
    ext->InterfaceSubClass = ifDesc->bInterfaceSubClass;

    RtlZeroMemory(ifList, sizeof(ifList));
    ifList[0].InterfaceDescriptor = ifDesc;
    selUrb = W98UsbdCreateConfigurationRequestEx(fullCfg, ifList);
    if (!selUrb) {
        W98Free(fullCfg);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = StorSubmitUrb(ext, selUrb, USBSTOR_CTRL_TIMEOUT_MS);
    if (NT_SUCCESS(status) && ifList[0].Interface) {
        PUSBD_INTERFACE_INFORMATION info = ifList[0].Interface;
        for (i = 0; i < info->NumberOfPipes; i++) {
            PUSBD_PIPE_INFORMATION p = &info->Pipes[i];
            if (p->PipeType == UsbdPipeTypeBulk) {
                if (USB_ENDPOINT_DIRECTION_IN(p->EndpointAddress)) {
                    ext->BulkInPipe = p->PipeHandle;
                } else {
                    ext->BulkOutPipe = p->PipeHandle;
                }
            }
        }
    }

    W98Free(selUrb);
    W98Free(fullCfg);
    return (ext->BulkInPipe && ext->BulkOutPipe)
           ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static VOID StorProbeAndRegisterLuns(PUSBSTOR_DEV_EXT ext) {
    uint8_t max_lun = 0;
    uint8_t lun;
    uint8_t *sec0;

    usb_bot_init(&ext->Bot, &g_WdmBotOps, ext,
                 ext->InterfaceNumber, ext->InterfaceSubClass);

    (void)usb_bot_get_max_lun(&ext->Bot, &max_lun);
    if (max_lun >= USBSTOR_MAX_LUNS) {
        max_lun = (uint8_t)(USBSTOR_MAX_LUNS - 1u);
    }
    ext->MaxLun = max_lun;

    ext->Bridge = StorFindPdrBridge(ext);
    sec0 = (uint8_t *)W98AllocNonPaged(512);

    for (lun = 0; lun <= ext->MaxLun; lun++) {
        PUSBSTOR_LUN_CTX lctx = &ext->Luns[lun];
        usb_bot_result_t res;
        usb_bot_partition_t parts[USB_BOT_MAX_PARTITIONS];
        int nparts = 0;

        RtlZeroMemory(lctx, sizeof(*lctx));
        lctx->DevExt = ext;
        lctx->Lun = lun;
        lctx->PdrSlot = -1;

        if (usb_bot_probe_lun(&ext->Bot, lun, &lctx->Info) != USB_BOT_OK) {
            continue;
        }
        if (!lctx->Info.present || !lctx->Info.media_ready || lctx->Info.total_sectors == 0) {
            continue;
        }

        if (sec0 && lctx->Info.block_size == 512u) {
            RtlZeroMemory(sec0, 512);
            if (usb_bot_read10(&ext->Bot, lun, 0, 1, 512u, sec0, &res) == USB_BOT_OK) {
                nparts = usb_bot_parse_partitions(sec0, lctx->Info.total_sectors, parts);
            }
        }

        if (ext->Bridge && ext->Bridge->pdr_register_lun) {
            USBMSC_LUN_DESC desc;
            int p, slot;

            RtlZeroMemory(&desc, sizeof(desc));
            desc.wdm_ctx       = lctx;
            desc.wdm_submit_io = StorBridgeSubmitIo;
            desc.total_sectors = lctx->Info.total_sectors;
            desc.block_size    = lctx->Info.block_size;
            desc.lun           = lun;
            desc.removable     = lctx->Info.removable;
            desc.write_protect = lctx->Info.write_protect;
            RtlMoveMemory(desc.vendor,  lctx->Info.inq.vendor,  8);
            RtlMoveMemory(desc.product, lctx->Info.inq.product, 16);
            RtlMoveMemory(desc.rev,     lctx->Info.inq.rev,     4);

            if (nparts > 0) {
                if (nparts > (int)USBMSC_MAX_PARTS) nparts = (int)USBMSC_MAX_PARTS;
                desc.num_parts = (uint8_t)nparts;
                for (p = 0; p < nparts; p++) {
                    desc.parts[p].start_lba      = parts[p].start_lba;
                    desc.parts[p].sector_count   = parts[p].sector_count;
                    desc.parts[p].part_type      = parts[p].part_type;
                    desc.parts[p].bootable       = parts[p].bootable;
                    desc.parts[p].is_superfloppy = parts[p].is_superfloppy;
                }
            }

            slot = ext->Bridge->pdr_register_lun(&desc);
            if (slot >= 0) {
                lctx->PdrSlot = slot;
                lctx->Registered = TRUE;
            }
        }
    }

    if (sec0) {
        W98Free(sec0);
    }
}

static BOOLEAN StorAcquireIoRef(PUSBSTOR_DEV_EXT ext) {
    InterlockedIncrement(&ext->IoCount);
    if (!ext->Started || ext->Removed || ext->SurpriseRemoved) {
        if (InterlockedDecrement(&ext->IoCount) == 0) {
            KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
        }
        return FALSE;
    }
    return TRUE;
}

static VOID StorReleaseIoRef(PUSBSTOR_DEV_EXT ext) {
    if (InterlockedDecrement(&ext->IoCount) == 0) {
        KeSetEvent(&ext->RemoveEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID StorTeardownLunsAndQueue(PUSBSTOR_DEV_EXT ext) {
    KIRQL oldIrql;
    PIRP active;
    ULONG lun;

    /* 1) Unregister LUNs FIRST so PDR marks them UNMOUNTING and stops new IOPs */
    for (lun = 0; lun < USBSTOR_MAX_LUNS; lun++) {
        if (ext->Luns[lun].Registered && ext->Luns[lun].PdrSlot >= 0) {
            if (ext->Bridge && ext->Bridge->pdr_unregister_lun) {
                ext->Bridge->pdr_unregister_lun(ext->Luns[lun].PdrSlot);
            }
            ext->Luns[lun].Registered = FALSE;
            ext->Luns[lun].PdrSlot = -1;
        }
    }

    /* 2) Reject new bridge/IOCTL I/O and cancel any in-flight URB immediately */
    KeAcquireSpinLock(&ext->QueueLock, &oldIrql);
    ext->Started = FALSE;
    ext->Removed = TRUE;
    active = ext->ActiveIrp;
    if (active) {
        IoCancelIrp(active);
    }
    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    /* 3) Drain all in-flight BOT transfers and complete their IOPs */
    KeWaitForSingleObject(&ext->WorkerIdleEvent, Executive, KernelMode, FALSE, NULL);
}

/* ---- WDM Dispatch Routines --------------------------------------------- */

static NTSTATUS NTAPI StorCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    return W98CompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI StorDeviceControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PUSBSTOR_DEV_EXT ext = (PUSBSTOR_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (!StorAcquireIoRef(ext)) {
        return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);
    }

    if (code == IOCTL_USBSTOR_CAPACITY &&
        sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(USBSTOR_CAP)) {
        PUSBSTOR_CAP cap = (PUSBSTOR_CAP)Irp->AssociatedIrp.SystemBuffer;
        uint32_t last_lba = 0, bsz = 512u;
        usb_bot_result_t res;
        int rc;

        KeWaitForSingleObject(&ext->BotMutex, Executive, KernelMode, FALSE, NULL);
        if (!ext->Started || ext->Removed || ext->SurpriseRemoved) {
            KeReleaseMutex(&ext->BotMutex, FALSE);
            StorReleaseIoRef(ext);
            return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);
        }
        rc = usb_bot_read_capacity10(&ext->Bot, 0, &last_lba, &bsz, &res);
        KeReleaseMutex(&ext->BotMutex, FALSE);

        if (rc == USB_BOT_OK) {
            ext->Luns[0].Info.last_lba = last_lba;
            ext->Luns[0].Info.block_size = bsz;
            cap->LastLba = last_lba;
            cap->BlockSize = bsz;
            status = STATUS_SUCCESS;
            info = sizeof(USBSTOR_CAP);
        } else {
            status = STATUS_IO_DEVICE_ERROR;
        }
    } else if (code == IOCTL_USBSTOR_SCSI_CMD &&
               sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(USBSTOR_SCSI_REQ) &&
               sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(USBSTOR_SCSI_REQ)) {
        PUSBSTOR_SCSI_REQ req = (PUSBSTOR_SCSI_REQ)Irp->AssociatedIrp.SystemBuffer;
        usb_bot_cmd_t cmd;
        usb_bot_result_t res;
        ULONG dlen = req->DataLen > sizeof(req->Data) ? sizeof(req->Data) : req->DataLen;
        int rc;

        RtlZeroMemory(&cmd, sizeof(cmd));
        cmd.lun = req->Lun & 0x0Fu;
        cmd.cdb_len = (req->CdbLen > 16u) ? 16u : req->CdbLen;
        cmd.dir = (dlen == 0) ? USB_BOT_DIR_NONE
                  : (req->DataIn ? USB_BOT_DIR_IN : USB_BOT_DIR_OUT);
        RtlMoveMemory(cmd.cdb, req->Cdb, cmd.cdb_len);
        cmd.data = dlen ? req->Data : NULL;
        cmd.data_len = dlen;

        KeWaitForSingleObject(&ext->BotMutex, Executive, KernelMode, FALSE, NULL);
        if (!ext->Started || ext->Removed || ext->SurpriseRemoved) {
            KeReleaseMutex(&ext->BotMutex, FALSE);
            StorReleaseIoRef(ext);
            return W98CompleteIrp(Irp, STATUS_DEVICE_NOT_READY, 0);
        }
        rc = usb_bot_exec_scsi(&ext->Bot, &cmd, &res, 1);
        KeReleaseMutex(&ext->BotMutex, FALSE);

        if (rc == USB_BOT_OK) {
            req->DataLen = res.transferred;
            status = STATUS_SUCCESS;
            info = sizeof(USBSTOR_SCSI_REQ);
        } else {
            status = STATUS_IO_DEVICE_ERROR;
        }
    }

    StorReleaseIoRef(ext);
    return W98CompleteIrp(Irp, status, info);
}

static NTSTATUS NTAPI StorPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PUSBSTOR_DEV_EXT ext = (PUSBSTOR_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        status = W98ForwardIrpSynchronous(ext->LowerDevice, Irp);
        if (NT_SUCCESS(status)) {
            ext->Removed = FALSE;
            ext->SurpriseRemoved = FALSE;
            status = StorSelectConfig(ext);
            if (NT_SUCCESS(status)) {
                ext->Started = TRUE;
                KeWaitForSingleObject(&ext->BotMutex, Executive, KernelMode, FALSE, NULL);
                StorProbeAndRegisterLuns(ext);
                KeReleaseMutex(&ext->BotMutex, FALSE);
            }
        }
        return W98CompleteIrp(Irp, status, 0);

    case IRP_MN_QUERY_CAPABILITIES:
        status = W98ForwardIrpSynchronous(ext->LowerDevice, Irp);
        if (NT_SUCCESS(status) && sp->Parameters.DeviceCapabilities.Capabilities) {
            sp->Parameters.DeviceCapabilities.Capabilities->Removable = TRUE;
            sp->Parameters.DeviceCapabilities.Capabilities->SurpriseRemovalOK = TRUE;
        }
        return W98CompleteIrp(Irp, status, 0);

    case IRP_MN_STOP_DEVICE:
        StorTeardownLunsAndQueue(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);

    case IRP_MN_SURPRISE_REMOVAL:
        ext->SurpriseRemoved = TRUE;
        StorTeardownLunsAndQueue(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        return W98PassDownIrp(ext->LowerDevice, Irp);

    case IRP_MN_REMOVE_DEVICE:
        StorTeardownLunsAndQueue(ext);
        if (!ext->RemoveRefReleased) {
            ext->RemoveRefReleased = TRUE;
            StorReleaseIoRef(ext);
        }
        KeWaitForSingleObject(&ext->RemoveEvent, Executive, KernelMode, FALSE, NULL);
        KeWaitForSingleObject(&ext->BotMutex, Executive, KernelMode, FALSE, NULL);
        KeReleaseMutex(&ext->BotMutex, FALSE);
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

static NTSTATUS NTAPI StorPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PUSBSTOR_DEV_EXT ext = (PUSBSTOR_DEV_EXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);

    if (sp->MinorFunction == IRP_MN_SET_POWER &&
        sp->Parameters.Power.Type == DevicePowerState) {
        DEVICE_POWER_STATE state = sp->Parameters.Power.State.DeviceState;
        ext->PoweredDown = (state != PowerDeviceD0) ? TRUE : FALSE;
        PoSetPowerState(DevObj, DevicePowerState, sp->Parameters.Power.State);
    }
    return W98DefaultPower(ext->LowerDevice, Irp);
}

static VOID StorFormatIndexedName(WCHAR *dst, const WCHAR *prefix, ULONG prefixLen, LONG inst) {
    ULONG i;
    for (i = 0; i < prefixLen; i++) dst[i] = prefix[i];
    if (inst >= 10) {
        dst[prefixLen++] = (WCHAR)(L'0' + ((inst / 10) % 10));
    }
    dst[prefixLen++] = (WCHAR)(L'0' + (inst % 10));
    dst[prefixLen] = 0;
}

static NTSTATUS NTAPI StorAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo) {
    static const WCHAR devPrefix[] = L"\\Device\\LPUSBSTOR";
    static const WCHAR symPrefix[] = L"\\DosDevices\\LPUSBSTOR";
    WCHAR devBuf[32], symBuf[32];
    UNICODE_STRING devName, symLink;
    PDEVICE_OBJECT fdo = NULL;
    PUSBSTOR_DEV_EXT ext;
    LONG inst;
    NTSTATUS status;

    inst = InterlockedIncrement(&g_UsbStorInstance);
    StorFormatIndexedName(devBuf, devPrefix, (sizeof(devPrefix) / sizeof(WCHAR)) - 1, inst);
    StorFormatIndexedName(symBuf, symPrefix, (sizeof(symPrefix) / sizeof(WCHAR)) - 1, inst);

    RtlInitUnicodeString(&devName, devBuf);
    status = IoCreateDevice(DriverObject, sizeof(USBSTOR_DEV_EXT), &devName,
                            FILE_DEVICE_MASS_STORAGE, 0, FALSE, &fdo);
    if (!NT_SUCCESS(status)) return status;

    ext = (PUSBSTOR_DEV_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(USBSTOR_DEV_EXT));
    RtlMoveMemory(ext->DevNameBuf, devBuf, sizeof(devBuf));
    RtlMoveMemory(ext->SymLinkBuf, symBuf, sizeof(symBuf));
    RtlInitUnicodeString(&devName, ext->DevNameBuf);
    RtlInitUnicodeString(&symLink, ext->SymLinkBuf);

    ext->Self = fdo;
    ext->Pdo = Pdo;
    ext->SymLink = symLink;

    KeInitializeSpinLock(&ext->QueueLock);
    InitializeListHead(&ext->IoQueue);
    ext->IoCount = 1;
    KeInitializeEvent(&ext->RemoveEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&ext->WorkerIdleEvent, NotificationEvent, TRUE);
    KeInitializeMutex(&ext->BotMutex, 0);

    ext->LowerDevice = IoAttachDeviceToDeviceStack(fdo, Pdo);
    if (!ext->LowerDevice) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }

    IoCreateSymbolicLink(&ext->SymLink, &devName);
    fdo->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID NTAPI StorUnload(PDRIVER_OBJECT DriverObject) {
    UNREFERENCED_PARAMETER(DriverObject);
    StorFreeVmmThunks();
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    StorInitVmmThunks();
    DriverObject->DriverExtension->AddDevice = StorAddDevice;
    DriverObject->DriverUnload = StorUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = StorCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = StorCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = StorDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = StorPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = StorPower;
    return STATUS_SUCCESS;
}
