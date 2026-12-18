/*
 * usbmsc98.c - Genuine Windows 98 / 98SE IOS Port Driver (usbmsc98.pdr)
 *
 * Deployed to: \WINDOWS\SYSTEM\IOSUBSYS\usbmsc98.pdr
 * Toolchain:   Open Watcom v2 (wcc386 + wasm + wlink format windows vxd dynamic)
 *
 * Role:
 *   Provides native Windows 98 IOS disk integration for USB Mass Storage devices
 *   managed by usbsto98.sys (WDM), WITHOUT requiring Windows ME's NTMAP.SYS /
 *   NTMAPHLP.PDR.
 *
 * Lifecycle:
 *   1. Loaded at boot by IOS from \WINDOWS\SYSTEM\IOSUBSYS\usbmsc98.pdr
 *      (or dynamically via VXDLDR).
 *   2. On SYS_DYNAMIC_DEVICE_INIT / DEVICE_INIT, calls IOS_Register(&g_UsbmscDrp)
 *      with DRP_MISC_PD and stays resident (DRP_REMAIN_RESIDENT).
 *   3. Exposes USBMSC98_DDB (DDB_Name = "USBMSC98") with DDB_Reference_Data
 *      pointing to g_UsbmscBridge (magic 'U98B', v1.0).
 *   4. usbsto98.sys discovers USBMSC98_DDB via VMM Get_DDB(0, "USBMSC98"),
 *      validates g_UsbmscBridge, and registers each ready USB LUN (with parsed
 *      MBR/superfloppy partitions).
 *   5. At Appy Time (via _SHELL_CallAtAppyTime with CAAFL_RING0), usbmsc98.pdr
 *      creates the physical DCB + per-partition logical volume DCBs via
 *      ISP_CREATE_DCB + ISP_INSERT_CALLDOWN and assigns real Win98 drive letters
 *      via ISP_DRIVE_LETTER_PICK / ISP_ASSOCIATE_DCB (triggering IFSMGR/VFAT mount & DBT_DEVICEARRIVAL).
 *   6. All IOS IORs (IOR_READ, IOR_WRITE, IOR_VERIFY, IOR_WRITEV, IOR_MEDIA_CHECK,
 *      IOR_LOCK_MEDIA, IOR_UNLOCK_MEDIA, IOR_EJECT_MEDIA, IOR_COMPUTE_GEOM,
 *      IOR_GEN_IOCTL, IOR_FLUSH_DRIVE) are dispatched asynchronously to
 *      usbsto98.sys's serialized PASSIVE_LEVEL BOT worker and completed via
 *      UsbmscCompleteIo().
 *   7. On surprise removal / unplug, usbmsc98.pdr immediately fails racing IORs
 *      with IORS_NO_MEDIA and destroys the logical & physical DCBs at Appy Time
 *      via ISP_DESTROY_DCB (broadcasting DBT_DEVICEREMOVECOMPLETE).
 */

#include "win98_ios.h"
#include "usbmsc_bridge.h"

/* Assembly thunks in usbmsc98_entry.asm */
extern void     __cdecl UsbmscControlThunk(void);
extern void     __cdecl VxdIosRegister(const void *drp);
extern uint32_t __cdecl VxdShellCallAtAppyTime(void *cb, uint32_t ref,
                                               uint32_t flags, uint32_t timeout);

/* Forward declarations */
void __cdecl UsbmscAer(IOS_AEP_HDR *aep);
void __cdecl UsbmscRequest(IOS_IOP *iop);
int  __cdecl UsbmscRegisterLun(const USBMSC_LUN_DESC *desc);
void __cdecl UsbmscUnregisterLun(int slot_id);
void __cdecl UsbmscCompleteIo(void *iop_ptr, uint16_t ios_status);
void __cdecl UsbmscUpdateMedia(int slot_id, uint32_t total_sectors,
                               uint32_t block_size, uint8_t media_present,
                               uint8_t write_protect);

/* ---- Minimal freestanding helpers (no Watcom CRT dependency) ----------- */

static void pdr_memset(void *dst, uint8_t val, uint32_t len) {
    uint8_t *p = (uint8_t *)dst;
    while (len--) *p++ = val;
}

static void pdr_memcpy(void *dst, const void *src, uint32_t len) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (len--) *d++ = *s++;
}

static uint32_t pdr_calc_cylinders(uint32_t sectors) {
    uint32_t cyls = sectors / (255u * 63u);
    return cyls ? cyls : 1u;
}

static uint8_t pdr_calc_blk_shift(uint32_t blk_size) {
    if (blk_size == 4096u) return 12u;
    if (blk_size == 2048u) return 11u;
    if (blk_size == 1024u) return 10u;
    return 9u;
}

/* ---- Global Bridge Table & VxD DDB ------------------------------------- */

static USBMSC_BRIDGE_TABLE g_UsbmscBridge;
static IOS_DRP g_UsbmscDrp;

/* Exported as ordinal 1 (_USBMSC98_DDB.1) at offset 0 of _DATA for VXDLDR/IOS */
VXD_DDB USBMSC98_DDB = {
    0,                                      /* DDB_Next */
    WIN98_DDK_VERSION,                      /* DDB_SDK_Version (0x0400) */
    UNDEFINED_DEVICE_ID,                    /* DDB_Req_Device_Number */
    1,                                      /* DDB_Dev_Major_Version */
    0,                                      /* DDB_Dev_Minor_Version */
    0,                                      /* DDB_Flags */
    { 'U','S','B','M','S','C','9','8' },    /* DDB_Name */
    UNDEFINED_INIT_ORDER,                   /* DDB_Init_Order */
    (uint32_t)UsbmscControlThunk,           /* DDB_Control_Proc */
    0,                                      /* DDB_V86_API_Proc */
    0,                                      /* DDB_PM_API_Proc */
    0,                                      /* DDB_V86_API_CSIP */
    0,                                      /* DDB_PM_API_CSIP */
    (uint32_t)&g_UsbmscDrp,                 /* DDB_Reference_Data -> DRP -> Bridge */
    0,                                      /* DDB_Service_Table_Ptr */
    0,                                      /* DDB_Service_Table_Size */
    0,                                      /* DDB_Win32_Service_Table */
    0x50726576u,                            /* DDB_Prev ('Prev') */
    sizeof(VXD_DDB),                        /* DDB_Size (80) */
    0x52737631u,                            /* DDB_Reserved1 */
    0x52737632u,                            /* DDB_Reserved2 */
    0x52737633u                             /* DDB_Reserved3 */
};

static USBMSC_BRIDGE_TABLE g_UsbmscBridge = {
    USBMSC_BRIDGE_MAGIC,
    USBMSC_BRIDGE_VERSION,
    sizeof(USBMSC_BRIDGE_TABLE),
    0,
    UsbmscRegisterLun,
    UsbmscUnregisterLun,
    UsbmscCompleteIo,
    UsbmscUpdateMedia
};

/* ---- IOS Registration State -------------------------------------------- */

static IOS_ILB g_UsbmscIlb;

static IOS_DRP g_UsbmscDrp = {
    { 'U','S','B','M','S','C','9','8' },
    DRP_MISC_PD,
    (void *)UsbmscAer,
    &g_UsbmscIlb,
    { 'U','S','B','M','S','C','9','8',' ','P','O','R','T',' ',' ',' ' },
    1,
    DRP_FC_DYNALOAD, /* DRP_feature_code */
    DRP_IF_STD,
    0, /* DRP_bus_type: ESDI/misc */
    0, /* DRP_reg_result (filled by IOS_Register) */
    (uint32_t)&g_UsbmscBridge, /* DRP_reference_data -> Bridge */
    { 0, 0 },
    { 0 }
};

static uint32_t g_IosRegistered = 0;
static uint32_t g_BootComplete  = 0;
static uint32_t g_IosDdb        = 0;
static uint8_t  g_AepLgn        = 0;

/* ---- Per-LUN Slot Table ------------------------------------------------ */

#define SLOT_STATE_FREE       0u
#define SLOT_STATE_MOUNTING   1u
#define SLOT_STATE_ACTIVE     2u
#define SLOT_STATE_UNMOUNTING 3u

typedef struct _USBMSC_LUN_SLOT {
    volatile uint32_t state;
    volatile uint32_t in_flight;
    uint8_t           media_present;
    uint8_t           media_changed;
    uint8_t           removable;
    uint8_t           write_protect;
    uint8_t           num_parts;
    uint8_t           boot_claimed;
    uint8_t           pad[2];
    uint32_t          total_sectors;
    uint32_t          block_size;
    void             *wdm_ctx;
    PFN_WDM_SUBMIT_IO wdm_submit_io;
    char              vendor[8];
    char              product[16];
    char              rev[4];
    USBMSC_PART_DESC  parts[USBMSC_MAX_PARTS];
    IOS_DCB          *phys_dcb;
    IOS_DCB          *log_dcbs[USBMSC_MAX_PARTS];
    uint8_t           drive_letters[USBMSC_MAX_PARTS];
} USBMSC_LUN_SLOT;

static USBMSC_LUN_SLOT g_Slots[USBMSC_MAX_LUN_SLOTS];

/* ---- ISP Helper Wrappers ----------------------------------------------- */

static uint32_t isp_create_ddb(uint16_t size) {
    IOS_ISP_DDB_CREATE isp;
    if (!g_UsbmscIlb.ILB_service) return 0;
    pdr_memset(&isp, 0, sizeof(isp));
    isp.hdr.ISP_func = ISP_CREATE_DDB;
    isp.ddb_size = size;
    g_UsbmscIlb.ILB_service(&isp.hdr);
    return (isp.hdr.ISP_result == 0) ? isp.ddb_ptr : 0;
}

static IOS_DCB *isp_create_dcb(void) {
    IOS_ISP_DCB_CREATE isp;
    if (!g_UsbmscIlb.ILB_service) return (IOS_DCB *)0;
    pdr_memset(&isp, 0, sizeof(isp));
    isp.hdr.ISP_func = ISP_CREATE_DCB;
    isp.dcb_size = (uint16_t)sizeof(IOS_DCB);
    g_UsbmscIlb.ILB_service(&isp.hdr);
    return (isp.hdr.ISP_result == 0) ? (IOS_DCB *)isp.dcb_ptr : (IOS_DCB *)0;
}

static uint16_t isp_insert_calldown(IOS_DCB *dcb, uint32_t dmd_flags) {
    IOS_ISP_CALLDOWN_INSERT isp;
    if (!g_UsbmscIlb.ILB_service || !dcb || !g_IosDdb) return 0xFFFFu;
    pdr_memset(&isp, 0, sizeof(isp));
    isp.hdr.ISP_func = ISP_INSERT_CALLDOWN;
    isp.dcb = (uint32_t)dcb;
    isp.req_rtn = (void *)UsbmscRequest;
    isp.ddb = g_IosDdb;
    isp.expan_len = 0;
    isp.flags = dmd_flags;
    isp.lgn = g_AepLgn;
    g_UsbmscIlb.ILB_service(&isp.hdr);
    return isp.hdr.ISP_result;
}

static uint16_t isp_drive_letter_pick(IOS_DCB *log_dcb, uint8_t *out_drive) {
    IOS_ISP_DRIVE_LETTER_PICK isp;
    if (!g_UsbmscIlb.ILB_service || !log_dcb || !out_drive) return 0xFFFFu;
    pdr_memset(&isp, 0, sizeof(isp));
    isp.hdr.ISP_func = ISP_DRIVE_LETTER_PICK;
    isp.dcb = (uint32_t)log_dcb;
    isp.flags = 0;
    g_UsbmscIlb.ILB_service(&isp.hdr);
    if (isp.hdr.ISP_result == 0) {
        *out_drive = isp.drive;
        return 0;
    }
    return isp.hdr.ISP_result;
}

static uint16_t isp_associate_dcb(IOS_DCB *log_dcb, uint8_t drive_idx) {
    IOS_ISP_DCB_ASSOCIATE isp;
    if (!g_UsbmscIlb.ILB_service || !log_dcb) return 0xFFFFu;
    pdr_memset(&isp, 0, sizeof(isp));
    isp.hdr.ISP_func = ISP_ASSOCIATE_DCB;
    isp.dcb = (uint32_t)log_dcb;
    isp.drive = drive_idx;
    isp.flags = 0;
    g_UsbmscIlb.ILB_service(&isp.hdr);
    return isp.hdr.ISP_result;
}

static void isp_disassociate_dcb(uint8_t drive_idx) {
    IOS_ISP_DCB_DISASSOCIATE isp;
    if (!g_UsbmscIlb.ILB_service || drive_idx >= 26u) return;
    pdr_memset(&isp, 0, sizeof(isp));
    isp.hdr.ISP_func = ISP_DISASSOCIATE_DCB;
    isp.drive = drive_idx;
    g_UsbmscIlb.ILB_service(&isp.hdr);
}

static void isp_destroy_dcb(IOS_DCB *dcb) {
    IOS_ISP_DCB_DESTROY isp;
    if (!g_UsbmscIlb.ILB_service || !dcb) return;
    pdr_memset(&isp, 0, sizeof(isp));
    isp.hdr.ISP_func = ISP_DESTROY_DCB;
    isp.dcb = (uint32_t)dcb;
    g_UsbmscIlb.ILB_service(&isp.hdr);
}

static uint16_t isp_broadcast_dcb_aep(uint16_t aep_func, IOS_DCB *dcb) {
    IOS_ISP_BROADCAST_AEP isp;
    IOS_AEP_DCB aep;
    if (!g_UsbmscIlb.ILB_service || !dcb) return 0xFFFFu;
    pdr_memset(&aep, 0, sizeof(aep));
    aep.hdr.AEP_func = aep_func;
    aep.hdr.AEP_ddb  = g_IosDdb;
    aep.hdr.AEP_lgn  = g_AepLgn;
    aep.dcb          = dcb;
    pdr_memset(&isp, 0, sizeof(isp));
    isp.hdr.ISP_func = ISP_BROADCAST_AEP;
    isp.aep          = &aep.hdr;
    g_UsbmscIlb.ILB_service(&isp.hdr);
    return isp.hdr.ISP_result;
}

/* ---- DCB Population Helpers -------------------------------------------- */

static void fill_common_dcb_geometry(IOS_DCB *dcb, uint32_t slot_id,
                                     uint32_t sectors, uint32_t blk_size,
                                     uint8_t removable, uint8_t write_protect,
                                     int is_logical) {
    uint32_t dev_flags;
    uint32_t cyls = pdr_calc_cylinders(sectors);

    dev_flags = is_logical ? DCB_DEV_LOGICAL : DCB_DEV_PHYSICAL;
    if (removable)      dev_flags |= DCB_DEV_REMOVABLE;
    if (!write_protect) dev_flags |= DCB_DEV_WRITEABLE;

    dcb->DCB_cmn.DCB_dmd_flags          = DCB_DMD_SMALL_MEMORY;
    dcb->DCB_cmn.DCB_device_flags       = dev_flags;
    dcb->DCB_cmn.DCB_apparent_blk_shift = pdr_calc_blk_shift(blk_size ? blk_size : 512u);
    dcb->DCB_cmn.DCB_sig                = DCB_SIG_VALID;
    dcb->DCB_cmn.DCB_device_type        = DCB_TYPE_DISK;

    dcb->DCB_max_xfer_len               = USBMSC_MAX_XFER_BYTES;
    dcb->DCB_actual_sector_cnt_lo       = sectors;
    dcb->DCB_actual_sector_cnt_hi       = 0;
    dcb->DCB_actual_blk_size            = blk_size ? blk_size : 512u;
    dcb->DCB_actual_head_cnt            = 255u;
    dcb->DCB_actual_spt                 = 63u;
    dcb->DCB_actual_cyl_cnt             = cyls;
    dcb->DCB_max_sg_elements            = (uint8_t)USBMSC_MAX_SG;
    dcb->DCB_unit_on_ctl                = (uint8_t)slot_id;
    dcb->DCB_Port_Specific              = slot_id;

    /* Populate apparent BDD geometry as well for direct BlockDev/VFAT queries */
    dcb->DCB_bdd.DCB_apparent_sector_cnt_lo = sectors;
    dcb->DCB_bdd.DCB_apparent_sector_cnt_hi = 0;
    dcb->DCB_bdd.DCB_apparent_blk_size      = blk_size ? blk_size : 512u;
    dcb->DCB_bdd.DCB_apparent_head_cnt      = 255u;
    dcb->DCB_bdd.DCB_apparent_spt           = 63u;
    dcb->DCB_bdd.DCB_apparent_cyl_cnt       = cyls;
}

/* ---- Appy-Time Dynamic Mount & Unmount --------------------------------- */

static void __cdecl UsbmscAppyMount(uint32_t slot_id) {
    USBMSC_LUN_SLOT *slot;
    IOS_DCB *phys;
    IOS_DCB *prev_log;
    uint32_t p;

    if (slot_id >= USBMSC_MAX_LUN_SLOTS) return;
    slot = &g_Slots[slot_id];

    if (slot->state != SLOT_STATE_MOUNTING) {
        return;
    }
    if (!g_IosRegistered || !g_IosDdb) {
        return;
    }

    /* Create physical DCB if not already created during boot AEP_CONFIG_DCB */
    if (!slot->phys_dcb) {
        phys = isp_create_dcb();
        if (!phys) return;
        phys->DCB_cmn.DCB_physical_dcb = (uint32_t)phys;
        fill_common_dcb_geometry(phys, slot_id, slot->total_sectors,
                                 slot->block_size, slot->removable,
                                 slot->write_protect, 0);
        pdr_memcpy(phys->DCB_vendor_id,  slot->vendor,  8);
        pdr_memcpy(phys->DCB_product_id, slot->product, 16);
        pdr_memcpy(phys->DCB_rev_level,  slot->rev,     4);
        pdr_memcpy(phys->DCB_port_name,  "USBMSC98",    8);

        if (isp_insert_calldown(phys, DCB_DMD_SMALL_MEMORY) != 0) {
            isp_destroy_dcb(phys);
            return;
        }
        slot->phys_dcb = phys;
    } else {
        phys = slot->phys_dcb;
    }

    /* Transition active BEFORE broadcasting AEP_CONFIG_DCB / associating DCBs */
    slot->state = SLOT_STATE_ACTIVE;

    /* Create logical volume DCB per partition and associate with free drive letter */
    prev_log = (IOS_DCB *)0;
    for (p = 0; p < slot->num_parts && p < USBMSC_MAX_PARTS; p++) {
        IOS_DCB *log_dcb;
        uint16_t assoc_rc = 0xFFFFu;

        if (slot->log_dcbs[p]) continue;
        if (slot->parts[p].sector_count == 0) continue;

        log_dcb = isp_create_dcb();
        if (!log_dcb) break;

        log_dcb->DCB_cmn.DCB_physical_dcb   = (uint32_t)phys;
        log_dcb->DCB_cmn.DCB_Partition_Start = slot->parts[p].start_lba;
        log_dcb->DCB_cmn.DCB_partition_type  = slot->parts[p].part_type;
        log_dcb->DCB_cmn.DCB_user_drvlet     = 0xFFFFu;
        fill_common_dcb_geometry(log_dcb, slot_id,
                                 slot->parts[p].sector_count,
                                 slot->block_size,
                                 slot->removable,
                                 slot->write_protect, 1);
        pdr_memcpy(log_dcb->DCB_vendor_id,  slot->vendor,  8);
        pdr_memcpy(log_dcb->DCB_product_id, slot->product, 16);
        pdr_memcpy(log_dcb->DCB_rev_level,  slot->rev,     4);
        pdr_memcpy(log_dcb->DCB_port_name,  "USBMSC98",    8);

        /* Each logical DCB MUST own its own calldown node (never alias phys_dcb's) */
        if (isp_insert_calldown(log_dcb, DCB_DMD_SMALL_MEMORY) != 0) {
            isp_destroy_dcb(log_dcb);
            continue;
        }

        /* Broadcast AEP_CONFIG_DCB on the logical DCB so VOLTRACK/VSD layers attach */
        (void)isp_broadcast_dcb_aep(AEP_CONFIG_DCB, log_dcb);

        /* Ask IOS to allocate the first free Win98 drive letter (e.g. E:) before associating */
        {
            uint8_t picked = 0xFFu;
            assoc_rc = isp_drive_letter_pick(log_dcb, &picked);
            if (assoc_rc == 0 && picked >= 2u && picked < 26u) {
                log_dcb->DCB_cmn.DCB_drive_lttr_equiv = picked;
                log_dcb->DCB_cmn.DCB_unit_number = picked;
                assoc_rc = isp_associate_dcb(log_dcb, picked);
                if (assoc_rc == 0) {
                    slot->log_dcbs[p] = log_dcb;
                    slot->drive_letters[p] = picked;
                }
            } else {
                assoc_rc = 0xFFFFu;
            }
        }

        if (assoc_rc != 0) {
            (void)isp_broadcast_dcb_aep(AEP_UNCONFIG_DCB, log_dcb);
            isp_destroy_dcb(log_dcb);
        } else {
            /* Only link logical DCB onto chain after association succeeds */
            if (!prev_log) {
                phys->DCB_cmn.DCB_next_logical_dcb = (uint32_t)log_dcb;
            } else {
                prev_log->DCB_cmn.DCB_next_logical_dcb = (uint32_t)log_dcb;
            }
            prev_log = log_dcb;
        }
    }

    /* Zero stale pointer links? Already attached onto chain above */
}

static void __cdecl UsbmscAppyUnmount(uint32_t slot_id) {
    USBMSC_LUN_SLOT *slot;
    uint32_t p;

    if (slot_id >= USBMSC_MAX_LUN_SLOTS) return;
    slot = &g_Slots[slot_id];

    for (p = 0; p < USBMSC_MAX_PARTS; p++) {
        if (slot->drive_letters[p] < 26u) {
            isp_disassociate_dcb(slot->drive_letters[p]);
            slot->drive_letters[p] = 0xFFu;
        }
        if (slot->log_dcbs[p]) {
            (void)isp_broadcast_dcb_aep(AEP_UNCONFIG_DCB, slot->log_dcbs[p]);
            isp_destroy_dcb(slot->log_dcbs[p]);
            slot->log_dcbs[p] = (IOS_DCB *)0;
        }
    }

    if (slot->phys_dcb) {
        slot->phys_dcb->DCB_cmn.DCB_next_logical_dcb = 0;
        if (!slot->boot_claimed) {
            isp_destroy_dcb(slot->phys_dcb);
        }
        slot->phys_dcb = (IOS_DCB *)0;
    }

    pdr_memset(slot, 0, sizeof(*slot));
    slot->state = SLOT_STATE_FREE;
}

/* ---- IOS Completion Helper --------------------------------------------- */

void __cdecl UsbmscCompleteIo(void *iop_ptr, uint16_t ios_status) {
    IOS_IOP *iop = (IOS_IOP *)iop_ptr;
    if (!iop) return;

    iop->IOP_ior.IOR_status = ios_status;
    iop->IOP_callback_ptr -= 1;
    iop->IOP_callback_ptr->IOP_CB_address(iop);
}

/* ---- IOS Request Handler (Called by IOS via DCB calldown chain) -------- */

static void handle_gen_ioctl(IOS_IOP *iop, USBMSC_LUN_SLOT *slot) {
    uint16_t fn = iop->IOP_ior.ureq.ioctl.IOR_ioctl_function;
    uint16_t minor = (uint16_t)(iop->IOP_ior.ureq.ioctl.IOR_ioctl_control_param & 0xFFFFu);

    /* Int 21h AX=440Dh: Generic IOCTL for Block Devices */
    if (fn == 0x440Du) {
        /* 0x084A/0x484A Lock Logical Volume, 0x086A/0x486A Unlock Logical Volume */
        if ((minor & 0x00FFu) == 0x4Au || (minor & 0x00FFu) == 0x6Au) {
            iop->IOP_ior.ureq.ioctl.IOR_ioctl_return = 0;
            UsbmscCompleteIo(iop, USBMSC_IORS_SUCCESS);
            return;
        }
        /* 0x0866/0x4866 Get Media ID, 0x0860/0x4860 Get Device Params:
         * Let VFAT/VOLTRACK handle BPB-derived queries; report not-supported at port layer. */
        (void)slot;
    }

    iop->IOP_ior.ureq.ioctl.IOR_ioctl_return = 1;
    UsbmscCompleteIo(iop, USBMSC_IORS_INVALID_COMMAND);
}

static void UsbmscDispatchSlotRequest(IOS_IOP *iop, IOS_DCB *orig_dcb,
                                      IOS_DCB *phys_dcb, USBMSC_LUN_SLOT *slot,
                                      uint32_t slot_id, PFN_WDM_SUBMIT_IO submit_fn,
                                      void *wdm_ctx) {
    uint16_t func;
    uint32_t flags;
    USBMSC_IO_REQ req;

    func = iop->IOP_ior.IOR_func;
    flags = iop->IOP_ior.IOR_flags;

    switch (func) {
    case IOR_READ:
    case IOR_WRITE:
    case IOR_WRITEV:
    case IOR_VERIFY: {
        uint32_t lba = iop->IOP_ior.IOR_start_addr_lo;
        uint32_t xfer = iop->IOP_ior.IOR_xfer_count;
        uint32_t blk_sz = slot->block_size ? slot->block_size : 512u;

        if (!slot->media_present) {
            UsbmscCompleteIo(iop, USBMSC_IORS_NO_MEDIA);
            return;
        }
        if ((func == IOR_WRITE || func == IOR_WRITEV) && slot->write_protect) {
            UsbmscCompleteIo(iop, USBMSC_IORS_WRITE_PROTECT);
            return;
        }

        if (flags & IORF_CHAR_COMMAND) {
            if ((xfer % blk_sz) != 0) {
                UsbmscCompleteIo(iop, USBMSC_IORS_INVALID_COMMAND);
                return;
            }
            xfer /= blk_sz;
        }

        if (xfer == 0) {
            UsbmscCompleteIo(iop, USBMSC_IORS_SUCCESS);
            return;
        }

        /* Validate partition bounds and add partition bias without 32-bit wrap */
        if ((flags & IORF_LOGICAL_START_SEC) && !(flags & IORF_PART_BIAS_ADDED) && orig_dcb) {
            uint32_t part_start = orig_dcb->DCB_cmn.DCB_Partition_Start;
            if (orig_dcb != phys_dcb && orig_dcb->DCB_actual_sector_cnt_lo > 0) {
                uint32_t part_sectors = orig_dcb->DCB_actual_sector_cnt_lo;
                if (lba >= part_sectors || xfer > (part_sectors - lba)) {
                    UsbmscCompleteIo(iop, USBMSC_IORS_INVALID_SECTOR);
                    return;
                }
            }
            if (lba > (0xFFFFFFFFu - part_start)) {
                UsbmscCompleteIo(iop, USBMSC_IORS_INVALID_SECTOR);
                return;
            }
            lba += part_start;
        }

        if (lba >= slot->total_sectors || xfer > (slot->total_sectors - lba)) {
            UsbmscCompleteIo(iop, USBMSC_IORS_INVALID_SECTOR);
            return;
        }

        pdr_memset(&req, 0, sizeof(req));
        req.iop = iop;
        req.slot_id = slot_id;
        req.op = (func == IOR_READ) ? USBMSC_OP_READ
                 : (func == IOR_VERIFY) ? USBMSC_OP_VERIFY : USBMSC_OP_WRITE;
        req.lba = lba;
        req.sector_count = xfer;

        if (func == IOR_VERIFY) {
            req.sg_count = 0;
        } else if (flags & IORF_SCATTER_GATHER) {
            IOS_BD_SG *sgd = (IOS_BD_SG *)iop->IOP_ior.IOR_buffer_ptr;
            uint32_t rem = xfer;
            uint32_t n = 0;

            if (!sgd) {
                UsbmscCompleteIo(iop, USBMSC_IORS_MEMORY_ERROR);
                return;
            }
            while (rem > 0 && sgd->BD_SG_Buffer_Ptr && sgd->BD_SG_Count > 0) {
                uint32_t seg = sgd->BD_SG_Count;
                if (flags & IORF_CHAR_COMMAND) {
                    if ((seg % blk_sz) != 0) {
                        UsbmscCompleteIo(iop, USBMSC_IORS_INVALID_COMMAND);
                        return;
                    }
                    seg /= blk_sz;
                }
                if (seg > rem) seg = rem;
                if (n >= USBMSC_MAX_SG) {
                    UsbmscCompleteIo(iop, USBMSC_IORS_BIG_IO_FAILED);
                    return;
                }
                req.sg[n].sectors = seg;
                req.sg[n].buf = sgd->BD_SG_Buffer_Ptr;
                n++;
                rem -= seg;
                sgd++;
            }
            req.sg_count = n;
            req.sector_count = xfer - rem;
            if (req.sg_count == 0) {
                UsbmscCompleteIo(iop, USBMSC_IORS_SUCCESS);
                return;
            }
        } else {
            if (!iop->IOP_ior.IOR_buffer_ptr) {
                UsbmscCompleteIo(iop, USBMSC_IORS_MEMORY_ERROR);
                return;
            }
            req.sg_count = 1;
            req.sg[0].sectors = xfer;
            req.sg[0].buf = iop->IOP_ior.IOR_buffer_ptr;
        }

        if (submit_fn(wdm_ctx, &req) != 0) {
            UsbmscCompleteIo(iop, USBMSC_IORS_DEVICE_ERROR);
        }
        return;
    }

    case IOR_MEDIA_CHECK:
    case IOR_MEDIA_CHECK_RESET:
        if (slot->media_changed) {
            if (func == IOR_MEDIA_CHECK_RESET) {
                slot->media_changed = 0;
            }
            UsbmscCompleteIo(iop, USBMSC_IORS_UNCERTAIN_MEDIA);
            return;
        }
        pdr_memset(&req, 0, sizeof(req));
        req.iop = iop;
        req.slot_id = slot_id;
        req.op = USBMSC_OP_MEDIA_CHECK;
        if (submit_fn(wdm_ctx, &req) != 0) {
            UsbmscCompleteIo(iop, USBMSC_IORS_NO_MEDIA);
        }
        return;

    case IOR_LOCK_MEDIA:
    case IOR_UNLOCK_MEDIA:
    case IOR_EJECT_MEDIA:
        pdr_memset(&req, 0, sizeof(req));
        req.iop = iop;
        req.slot_id = slot_id;
        req.op = (func == IOR_LOCK_MEDIA) ? USBMSC_OP_LOCK_MEDIA
                 : (func == IOR_UNLOCK_MEDIA) ? USBMSC_OP_UNLOCK_MEDIA
                 : USBMSC_OP_EJECT_MEDIA;
        if (submit_fn(wdm_ctx, &req) != 0) {
            UsbmscCompleteIo(iop, USBMSC_IORS_SUCCESS);
        }
        return;

    case IOR_COMPUTE_GEOM:
        pdr_memset(&req, 0, sizeof(req));
        req.iop = iop;
        req.slot_id = slot_id;
        req.op = USBMSC_OP_COMPUTE_GEOM;
        if (submit_fn(wdm_ctx, &req) != 0) {
            UsbmscCompleteIo(iop, USBMSC_IORS_SUCCESS);
        }
        return;

    case IOR_FLUSH_DRIVE:
    case IOR_FLUSH_DRIVE_DISCARD:
        pdr_memset(&req, 0, sizeof(req));
        req.iop = iop;
        req.slot_id = slot_id;
        req.op = USBMSC_OP_FLUSH;
        if (submit_fn(wdm_ctx, &req) != 0) {
            UsbmscCompleteIo(iop, USBMSC_IORS_SUCCESS);
        }
        return;

    case IOR_GEN_IOCTL:
        handle_gen_ioctl(iop, slot);
        return;

    case IOR_LOAD_MEDIA:
    case IOR_CLEAR_QUEUE:
    case IOR_RESTART_QUEUE:
    case IOR_SET_WRITE_STATUS:
    case IOR_SPIN_UP:
    case IOR_SPIN_DOWN:
        UsbmscCompleteIo(iop, USBMSC_IORS_SUCCESS);
        return;

    default:
        UsbmscCompleteIo(iop, USBMSC_IORS_INVALID_COMMAND);
        return;
    }
}

void __cdecl UsbmscRequest(IOS_IOP *iop) {
    IOS_DCB *orig_dcb;
    IOS_DCB *phys_dcb;
    USBMSC_LUN_SLOT *slot;
    uint32_t slot_id;
    PFN_WDM_SUBMIT_IO submit_fn;
    void *wdm_ctx;

    if (!iop) return;

    orig_dcb = iop->IOP_original_dcb;
    phys_dcb = iop->IOP_physical_dcb ? iop->IOP_physical_dcb : orig_dcb;
    if (!phys_dcb) {
        UsbmscCompleteIo(iop, USBMSC_IORS_NO_DEVICE);
        return;
    }

    slot_id = phys_dcb->DCB_Port_Specific;
    if (slot_id >= USBMSC_MAX_LUN_SLOTS) {
        UsbmscCompleteIo(iop, USBMSC_IORS_NO_DEVICE);
        return;
    }

    slot = &g_Slots[slot_id];
    slot->in_flight++;
    submit_fn = slot->wdm_submit_io;
    wdm_ctx = slot->wdm_ctx;

    if (slot->state != SLOT_STATE_ACTIVE || !submit_fn) {
        slot->in_flight--;
        UsbmscCompleteIo(iop, USBMSC_IORS_NO_MEDIA);
        return;
    }

    UsbmscDispatchSlotRequest(iop, orig_dcb, phys_dcb, slot, slot_id, submit_fn, wdm_ctx);
    slot->in_flight--;
}

/* ---- IOS Asynchronous Event Routine (AER) ------------------------------ */

void __cdecl UsbmscAer(IOS_AEP_HDR *aep) {
    if (!aep) return;

    switch (aep->AEP_func) {
    case AEP_INITIALIZE:
        g_AepLgn = aep->AEP_lgn;
        if (!g_IosDdb) {
            g_IosDdb = isp_create_ddb(64);
        }
        aep->AEP_result = g_IosDdb ? AEP_SUCCESS : AEP_FAILURE;
        break;

    case AEP_DEVICE_INQUIRY: {
        IOS_AEP_DCB *inq = (IOS_AEP_DCB *)aep;
        IOS_DCB *dcb = inq->dcb;
        if (dcb && dcb->DCB_unit_on_ctl < USBMSC_MAX_LUN_SLOTS &&
            g_Slots[dcb->DCB_unit_on_ctl].state != SLOT_STATE_FREE &&
            !g_Slots[dcb->DCB_unit_on_ctl].boot_claimed) {
            g_Slots[dcb->DCB_unit_on_ctl].boot_claimed = 1;
            aep->AEP_result = AEP_SUCCESS;
        } else {
            aep->AEP_result = AEP_NO_MORE_DEVICES;
        }
        break;
    }

    case AEP_CONFIG_DCB: {
        IOS_AEP_DCB *cfg = (IOS_AEP_DCB *)aep;
        IOS_DCB *dcb = cfg->dcb;
        g_AepLgn = aep->AEP_lgn;
        if (dcb && (dcb->DCB_cmn.DCB_device_flags & DCB_DEV_PHYSICAL) &&
            dcb->DCB_unit_on_ctl < USBMSC_MAX_LUN_SLOTS) {
            USBMSC_LUN_SLOT *slot = &g_Slots[dcb->DCB_unit_on_ctl];
            if (slot->state != SLOT_STATE_FREE && !slot->phys_dcb) {
                fill_common_dcb_geometry(dcb, dcb->DCB_unit_on_ctl,
                                         slot->total_sectors, slot->block_size,
                                         slot->removable, slot->write_protect, 0);
                pdr_memcpy(dcb->DCB_vendor_id,  slot->vendor,  8);
                pdr_memcpy(dcb->DCB_product_id, slot->product, 16);
                pdr_memcpy(dcb->DCB_rev_level,  slot->rev,     4);
                pdr_memcpy(dcb->DCB_port_name,  "USBMSC98",    8);
                isp_insert_calldown(dcb, DCB_DMD_SMALL_MEMORY);
                slot->phys_dcb = dcb;
                /* Keep SLOT_STATE_MOUNTING so AEP_BOOT_COMPLETE still mounts logical partitions */
            }
        }
        aep->AEP_result = AEP_SUCCESS;
        break;
    }

    case AEP_BOOT_COMPLETE: {
        uint32_t i;
        g_BootComplete = 1;
        g_UsbmscBridge.flags |= USBMSC_BRIDGE_FLAG_BOOT_END;
        /* Mount any USB LUNs that registered before boot completed */
        for (i = 0; i < USBMSC_MAX_LUN_SLOTS; i++) {
            if (g_Slots[i].state == SLOT_STATE_MOUNTING) {
                VxdShellCallAtAppyTime((void *)UsbmscAppyMount, i, CAAFL_RING0, 0);
            }
        }
        aep->AEP_result = AEP_SUCCESS;
        break;
    }

    case AEP_UNCONFIG_DCB:
    case AEP_PEND_UNCONFIG_DCB: {
        IOS_AEP_DCB *uncfg = (IOS_AEP_DCB *)aep;
        IOS_DCB *dcb = uncfg->dcb;
        if (dcb && dcb->DCB_Port_Specific < USBMSC_MAX_LUN_SLOTS) {
            USBMSC_LUN_SLOT *slot = &g_Slots[dcb->DCB_Port_Specific];
            if (slot->phys_dcb == dcb) {
                slot->phys_dcb = (IOS_DCB *)0;
            }
        }
        aep->AEP_result = AEP_SUCCESS;
        break;
    }

    case AEP_IOP_TIMEOUT:
    case AEP_DCB_LOCK:
    case AEP_MOUNT_NOTIFY:
    case AEP_CREATE_VRP:
    case AEP_DESTROY_VRP:
    case AEP_REFRESH_DRIVE:
    case AEP_ASSOCIATE_DCB:
    case AEP_REAL_MODE_HANDOFF:
    case AEP_SYSTEM_SHUTDOWN:
    case AEP_SYSTEM_CRIT_SHUTDOWN:
    case AEP_UNINITIALIZE:
        aep->AEP_result = AEP_SUCCESS;
        break;

    default:
        aep->AEP_result = AEP_FAILURE;
        break;
    }
}

/* ---- Bridge API called by usbsto98.sys --------------------------------- */

int __cdecl UsbmscRegisterLun(const USBMSC_LUN_DESC *desc) {
    uint32_t slot_idx, p;
    USBMSC_LUN_SLOT *slot;

    if (!desc || !desc->wdm_submit_io || desc->total_sectors == 0) {
        return -1;
    }

    for (slot_idx = 0; slot_idx < USBMSC_MAX_LUN_SLOTS; slot_idx++) {
        if (g_Slots[slot_idx].state == SLOT_STATE_FREE) {
            break;
        }
    }
    if (slot_idx >= USBMSC_MAX_LUN_SLOTS) {
        return -1;
    }

    slot = &g_Slots[slot_idx];
    pdr_memset(slot, 0, sizeof(*slot));
    slot->state         = SLOT_STATE_MOUNTING;
    slot->media_present = 1;
    slot->media_changed = 0;
    slot->removable     = desc->removable ? 1u : 0u;
    slot->write_protect = desc->write_protect ? 1u : 0u;
    slot->num_parts     = (desc->num_parts > USBMSC_MAX_PARTS)
                          ? (uint8_t)USBMSC_MAX_PARTS : desc->num_parts;
    if (slot->num_parts > 0) {
        pdr_memcpy(slot->parts, desc->parts, sizeof(USBMSC_PART_DESC) * slot->num_parts);
    }

    slot->total_sectors = desc->total_sectors;
    slot->block_size    = desc->block_size ? desc->block_size : 512u;
    slot->wdm_ctx       = desc->wdm_ctx;
    slot->wdm_submit_io = desc->wdm_submit_io;
    pdr_memcpy(slot->vendor,  desc->vendor,  8);
    pdr_memcpy(slot->product, desc->product, 16);
    pdr_memcpy(slot->rev,     desc->rev,     4);
    for (p = 0; p < USBMSC_MAX_PARTS; p++) {
        slot->drive_letters[p] = 0xFFu;
    }

    if (g_IosRegistered && g_BootComplete) {
        VxdShellCallAtAppyTime((void *)UsbmscAppyMount, slot_idx, CAAFL_RING0, 0);
    }
    return (int)slot_idx;
}

void __cdecl UsbmscUnregisterLun(int slot_id) {
    USBMSC_LUN_SLOT *slot;
    volatile uint32_t spin = 1000000u;
    if (slot_id < 0 || (uint32_t)slot_id >= USBMSC_MAX_LUN_SLOTS) return;

    slot = &g_Slots[slot_id];
    if (slot->state == SLOT_STATE_FREE) return;

    slot->state = SLOT_STATE_UNMOUNTING;
    slot->media_present = 0;
    slot->wdm_submit_io = (PFN_WDM_SUBMIT_IO)0;

    while (slot->in_flight > 0 && --spin > 0) {
        /* Drain any in-progress UsbmscRequest call before unmounting/clearing */
    }

    if (g_IosRegistered) {
        VxdShellCallAtAppyTime((void *)UsbmscAppyUnmount, (uint32_t)slot_id,
                               CAAFL_RING0, 0);
    } else {
        pdr_memset(slot, 0, sizeof(*slot));
        slot->state = SLOT_STATE_FREE;
    }
}

void __cdecl UsbmscUpdateMedia(int slot_id, uint32_t total_sectors,
                               uint32_t block_size, uint8_t media_present,
                               uint8_t write_protect) {
    USBMSC_LUN_SLOT *slot;
    uint32_t p;
    uint8_t shift;
    if (slot_id < 0 || (uint32_t)slot_id >= USBMSC_MAX_LUN_SLOTS) return;

    slot = &g_Slots[slot_id];
    if (slot->state != SLOT_STATE_ACTIVE) return;

    if (slot->media_present != media_present || slot->total_sectors != total_sectors) {
        slot->media_changed = 1;
    }
    slot->media_present = media_present;
    slot->write_protect = write_protect;

    if (slot->phys_dcb) {
        if (write_protect) {
            slot->phys_dcb->DCB_cmn.DCB_device_flags &= ~DCB_DEV_WRITEABLE;
        } else {
            slot->phys_dcb->DCB_cmn.DCB_device_flags |= DCB_DEV_WRITEABLE;
        }
    }
    for (p = 0; p < slot->num_parts && p < USBMSC_MAX_PARTS; p++) {
        if (slot->log_dcbs[p]) {
            if (write_protect) {
                slot->log_dcbs[p]->DCB_cmn.DCB_device_flags &= ~DCB_DEV_WRITEABLE;
            } else {
                slot->log_dcbs[p]->DCB_cmn.DCB_device_flags |= DCB_DEV_WRITEABLE;
            }
        }
    }

    if (total_sectors > 0) {
        slot->total_sectors = total_sectors;
        slot->block_size = block_size ? block_size : 512u;
        shift = pdr_calc_blk_shift(slot->block_size);
        if (slot->phys_dcb) {
            slot->phys_dcb->DCB_cmn.DCB_apparent_blk_shift = shift;
            slot->phys_dcb->DCB_actual_sector_cnt_lo = total_sectors;
            slot->phys_dcb->DCB_actual_blk_size = slot->block_size;
            slot->phys_dcb->DCB_actual_cyl_cnt = pdr_calc_cylinders(total_sectors);
            slot->phys_dcb->DCB_bdd.DCB_apparent_sector_cnt_lo = total_sectors;
            slot->phys_dcb->DCB_bdd.DCB_apparent_blk_size = slot->block_size;
            slot->phys_dcb->DCB_bdd.DCB_apparent_cyl_cnt = pdr_calc_cylinders(total_sectors);
        }
        for (p = 0; p < slot->num_parts && p < USBMSC_MAX_PARTS; p++) {
            if (slot->log_dcbs[p]) {
                IOS_DCB *ld = slot->log_dcbs[p];
                ld->DCB_cmn.DCB_apparent_blk_shift = shift;
                ld->DCB_actual_blk_size = slot->block_size;
                ld->DCB_bdd.DCB_apparent_blk_size = slot->block_size;
                if (slot->parts[p].is_superfloppy) {
                    slot->parts[p].sector_count = total_sectors;
                    ld->DCB_actual_sector_cnt_lo = total_sectors;
                    ld->DCB_actual_cyl_cnt = pdr_calc_cylinders(total_sectors);
                    ld->DCB_bdd.DCB_apparent_sector_cnt_lo = total_sectors;
                    ld->DCB_bdd.DCB_apparent_cyl_cnt = pdr_calc_cylinders(total_sectors);
                }
            }
        }
    }
}

/* ---- VMM Control Message Dispatcher ------------------------------------ */

static void __cdecl UsbmscAppyBootProbe(uint32_t ref) {
    uint32_t i;
    (void)ref;
    g_BootComplete = 1;
    g_UsbmscBridge.flags |= USBMSC_BRIDGE_FLAG_BOOT_END;
    for (i = 0; i < USBMSC_MAX_LUN_SLOTS; i++) {
        if (g_Slots[i].state == SLOT_STATE_MOUNTING) {
            UsbmscAppyMount(i);
        }
    }
}

static void ensure_ios_registered(void) {
    if (g_IosRegistered) return;
    VxdIosRegister(&g_UsbmscDrp);
    if (g_UsbmscDrp.DRP_reg_result == DRP_REMAIN_RESIDENT ||
        g_UsbmscDrp.DRP_reg_result == DRP_MINIMIZE) {
        g_IosRegistered = 1;
        g_UsbmscBridge.flags |= USBMSC_BRIDGE_FLAG_IOS_REG;
    }
}

int __cdecl UsbmscControlHandler(uint32_t msg) {
    switch (msg) {
    case MSG_DEVICE_INIT:
        ensure_ios_registered();
        return g_IosRegistered ? 0 : 1;

    case MSG_SYS_DYNAMIC_DEVICE_INIT:
        ensure_ios_registered();
        if (g_IosRegistered && !g_BootComplete) {
            /* If dynamically loaded post-boot, Appy Time fires immediately; at boot, after AEP_BOOT_COMPLETE */
            VxdShellCallAtAppyTime((void *)UsbmscAppyBootProbe, 0, CAAFL_RING0, 0);
        }
        return g_IosRegistered ? 0 : 1;

    case MSG_SYS_CRITICAL_INIT:
    case MSG_INIT_COMPLETE:
    case MSG_SYS_DYNAMIC_DEVICE_EXIT:
    case MSG_SYSTEM_EXIT:
    case MSG_SYS_CRITICAL_EXIT:
    case MSG_SYS_VM_TERMINATE:
        return 0;

    default:
        return 0;
    }
}
