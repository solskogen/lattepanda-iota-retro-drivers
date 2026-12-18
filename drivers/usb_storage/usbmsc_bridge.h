/*
 * usbmsc_bridge.h - Shared Ring-0 Bridge ABI between usbmsc98.pdr (IOS PDR)
 *                   and usbsto98.sys (WDM USB Mass Storage BOT driver)
 *
 * Compiled by BOTH Open Watcom v2 (wcc386, usbmsc98.pdr) and
 * i686-w64-mingw32-gcc (usbsto98.sys).
 *
 * All function pointers use explicit __cdecl (caller cleans stack, return in
 * EAX, EBX/ESI/EDI/EBP callee-saved) so both toolchains match identically.
 */
#ifndef USBMSC_BRIDGE_H
#define USBMSC_BRIDGE_H

#include <stdint.h>

#define USBMSC_BRIDGE_MAGIC         0x42383955u /* 'U98B' */
#define USBMSC_BRIDGE_VERSION       0x00010000u /* v1.0 */
#define USBMSC_VXD_NAME             "USBMSC98"  /* Exact 8-byte DDB_Name */

#define USBMSC_MAX_LUN_SLOTS        16u
#define USBMSC_MAX_PARTS            4u
#define USBMSC_MAX_SG               16u
#define USBMSC_MAX_XFER_BYTES       32768u

/* Bridge status flags */
#define USBMSC_BRIDGE_FLAG_IOS_REG  (1u << 0)
#define USBMSC_BRIDGE_FLAG_BOOT_END (1u << 1)

/* Bridge I/O operation codes */
#define USBMSC_OP_READ              0u
#define USBMSC_OP_WRITE             1u
#define USBMSC_OP_VERIFY            2u
#define USBMSC_OP_MEDIA_CHECK       3u
#define USBMSC_OP_LOCK_MEDIA        4u
#define USBMSC_OP_UNLOCK_MEDIA      5u
#define USBMSC_OP_EJECT_MEDIA       6u
#define USBMSC_OP_COMPUTE_GEOM      7u
#define USBMSC_OP_FLUSH             8u

/* IOS IOR_status values returned via pdr_complete_io */
#define USBMSC_IORS_SUCCESS         0x0000u
#define USBMSC_IORS_INVALID_SECTOR  0x0010u
#define USBMSC_IORS_CANCELED        0x0011u
#define USBMSC_IORS_MEDIA_ERROR     0x0014u
#define USBMSC_IORS_DEVICE_ERROR    0x0015u
#define USBMSC_IORS_INVALID_COMMAND 0x0016u
#define USBMSC_IORS_NO_DEVICE       0x0017u
#define USBMSC_IORS_NO_MEDIA        0x0018u
#define USBMSC_IORS_UNCERTAIN_MEDIA 0x0019u
#define USBMSC_IORS_MEMORY_ERROR    0x001Du
#define USBMSC_IORS_TIME_OUT        0x001Eu
#define USBMSC_IORS_WRITE_PROTECT   0x001Fu
#define USBMSC_IORS_NOT_READY       0x0020u
#define USBMSC_IORS_BIG_IO_FAILED   0x002Cu

#pragma pack(push, 1)

typedef struct _USBMSC_SG_ELEM {
    uint32_t sectors;       /* Number of sectors in this segment */
    void    *buf;           /* Ring-0 linear virtual buffer address */
} USBMSC_SG_ELEM;

typedef struct _USBMSC_PART_DESC {
    uint32_t start_lba;
    uint32_t sector_count;
    uint8_t  part_type;
    uint8_t  bootable;
    uint8_t  is_superfloppy;
    uint8_t  reserved;
} USBMSC_PART_DESC;

typedef struct _USBMSC_IO_REQ {
    void          *iop;             /* Opaque IOS IOP* passed to pdr_complete_io */
    uint32_t       slot_id;         /* PDR slot index */
    uint32_t       op;              /* USBMSC_OP_* */
    uint32_t       lba;             /* Physical LBA (partition start already added) */
    uint32_t       sector_count;    /* Total sectors across all SG elements */
    uint32_t       sg_count;        /* 1..USBMSC_MAX_SG (0 for non-data ops) */
    USBMSC_SG_ELEM sg[USBMSC_MAX_SG];
} USBMSC_IO_REQ;

/* Non-blocking submission callback implemented by usbsto98.sys.
 * Returns 0 if queued (will call pdr_complete_io asynchronously),
 * or non-zero if rejected synchronously (PDR completes IOP immediately). */
typedef int (__cdecl *PFN_WDM_SUBMIT_IO)(void *wdm_ctx, const USBMSC_IO_REQ *req);

typedef struct _USBMSC_LUN_DESC {
    void              *wdm_ctx;
    PFN_WDM_SUBMIT_IO  wdm_submit_io;
    uint32_t           total_sectors;
    uint32_t           block_size;
    uint8_t            lun;
    uint8_t            removable;
    uint8_t            write_protect;
    uint8_t            num_parts;
    char               vendor[8];
    char               product[16];
    char               rev[4];
    USBMSC_PART_DESC   parts[USBMSC_MAX_PARTS];
} USBMSC_LUN_DESC;

/* PDR callbacks invoked by usbsto98.sys */
typedef int  (__cdecl *PFN_PDR_REGISTER_LUN)(const USBMSC_LUN_DESC *desc);
typedef void (__cdecl *PFN_PDR_UNREGISTER_LUN)(int slot_id);
typedef void (__cdecl *PFN_PDR_COMPLETE_IO)(void *iop, uint16_t ios_status);
typedef void (__cdecl *PFN_PDR_UPDATE_MEDIA)(int slot_id, uint32_t total_sectors,
                                             uint32_t block_size,
                                             uint8_t media_present,
                                             uint8_t write_protect);

typedef struct _USBMSC_BRIDGE_TABLE {
    uint32_t               magic;
    uint32_t               version;
    uint32_t               size;
    uint32_t               flags;
    PFN_PDR_REGISTER_LUN   pdr_register_lun;
    PFN_PDR_UNREGISTER_LUN pdr_unregister_lun;
    PFN_PDR_COMPLETE_IO    pdr_complete_io;
    PFN_PDR_UPDATE_MEDIA   pdr_update_media;
} USBMSC_BRIDGE_TABLE;

#pragma pack(pop)

#endif /* USBMSC_BRIDGE_H */
