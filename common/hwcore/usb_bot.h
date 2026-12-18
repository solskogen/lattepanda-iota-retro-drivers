/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * usb_bot.h - Portable USB Mass Storage Bulk-Only Transport (BBB/BOT) Core
 *
 * Modelled on Linux kernel v6.12:
 *   - drivers/usb/storage/transport.c
 *   - drivers/usb/storage/protocol.c
 *   - include/linux/usb/storage.h
 *
 * Shared by both the bare-metal QEMU test harness (tests/qemu/test_bot.c)
 * and the Windows 98 WDM driver (drivers/usb_storage/usbstor98.c).
 *
 * Rules: no OS headers, no internal locking, no floating point, no 64-bit div.
 */
#ifndef HWCORE_USB_BOT_H
#define HWCORE_USB_BOT_H

#include "osal.h"
#include <stdint.h>
#include <stddef.h>

/* ---- USB Mass Storage Class / Subclass / Protocol codes ---------------- */

#define USB_CLASS_MASS_STORAGE      0x08u

#define USB_SC_RBC                  0x01u
#define USB_SC_8020                 0x02u
#define USB_SC_QIC                  0x03u
#define USB_SC_UFI                  0x04u
#define USB_SC_8070                 0x05u
#define USB_SC_SCSI                 0x06u

#define USB_PR_BULK                 0x50u

/* Bulk-Only class-specific EP0 requests */
#define USB_BOT_REQ_RESET           0xFFu
#define USB_BOT_REQ_GET_MAX_LUN     0xFEu

/* USB bmRequestType helpers */
#define USB_RT_CLASS_IFACE_OUT      0x21u   /* Host->Dev | Class | Interface */
#define USB_RT_CLASS_IFACE_IN       0xA1u   /* Dev->Host | Class | Interface */

/* ---- CBW / CSW wire structures (USB Mass Storage BBB 1.0) -------------- */

#define USB_BOT_CBW_SIG             0x43425355u /* 'USBC' little-endian */
#define USB_BOT_CSW_SIG             0x53425355u /* 'USBS' little-endian */
#define USB_BOT_CBW_LEN             31u
#define USB_BOT_CSW_LEN             13u

#define USB_BOT_CBW_FLAG_OUT        0x00u
#define USB_BOT_CBW_FLAG_IN         0x80u

#define USB_BOT_CSW_OK              0x00u
#define USB_BOT_CSW_FAIL            0x01u
#define USB_BOT_CSW_PHASE_ERROR     0x02u

#if defined(__GNUC__) || defined(__clang__)
#define USB_BOT_PACKED __attribute__((packed))
#else
#define USB_BOT_PACKED
#endif

#pragma pack(push, 1)
typedef struct usb_bot_cbw {
    uint32_t signature;
    uint32_t tag;
    uint32_t data_len;
    uint8_t  flags;
    uint8_t  lun;
    uint8_t  cdb_len;
    uint8_t  cdb[16];
} USB_BOT_PACKED usb_bot_cbw_t;

typedef struct usb_bot_csw {
    uint32_t signature;
    uint32_t tag;
    uint32_t residue;
    uint8_t  status;
} USB_BOT_PACKED usb_bot_csw_t;
#pragma pack(pop)

/* ---- SCSI opcodes & sense constants ------------------------------------ */

#define SCSI_OP_TEST_UNIT_READY     0x00u
#define SCSI_OP_REQUEST_SENSE       0x03u
#define SCSI_OP_INQUIRY             0x12u
#define SCSI_OP_MODE_SENSE_6        0x1Au
#define SCSI_OP_START_STOP_UNIT     0x1Bu
#define SCSI_OP_PREVENT_ALLOW       0x1Eu
#define SCSI_OP_READ_CAPACITY_10    0x25u
#define SCSI_OP_READ_10             0x28u
#define SCSI_OP_WRITE_10            0x2Au
#define SCSI_OP_SYNCHRONIZE_CACHE   0x35u
#define SCSI_OP_MODE_SENSE_10       0x5Au

#define SCSI_SENSE_NONE             0x00u
#define SCSI_SENSE_RECOVERED_ERROR  0x01u
#define SCSI_SENSE_NOT_READY        0x02u
#define SCSI_SENSE_MEDIUM_ERROR     0x03u
#define SCSI_SENSE_HARDWARE_ERROR   0x04u
#define SCSI_SENSE_ILLEGAL_REQUEST  0x05u
#define SCSI_SENSE_UNIT_ATTENTION   0x06u
#define SCSI_SENSE_DATA_PROTECT     0x07u
#define SCSI_SENSE_ABORTED_COMMAND  0x0Bu

#define SCSI_ASC_NOT_READY          0x04u
#define SCSI_ASCQ_BECOMING_READY    0x01u
#define SCSI_ASC_MEDIUM_CHANGED     0x28u
#define SCSI_ASC_POWER_ON_RESET     0x29u
#define SCSI_ASC_WRITE_PROTECTED    0x27u
#define SCSI_ASC_MEDIUM_NOT_PRESENT 0x3Au

/* ---- Transport callback return codes ----------------------------------- */

typedef enum usb_bot_xfer_status {
    USB_BOT_XFER_OK       = 0,  /* Full requested length transferred */
    USB_BOT_XFER_SHORT    = 1,  /* Short packet (< requested length) */
    USB_BOT_XFER_STALLED  = 2,  /* Endpoint STALL (HALT) */
    USB_BOT_XFER_OVERFLOW = 3,  /* Babble / device sent more than requested */
    USB_BOT_XFER_ERROR    = 4   /* Fatal USB bus/host/disconnect error */
} usb_bot_xfer_status_t;

/* ---- High-level BOT command return codes ------------------------------- */

typedef enum usb_bot_status {
    USB_BOT_OK            = 0,  /* Command succeeded (CSW status 0) */
    USB_BOT_CMD_FAILED    = 1,  /* Command failed (CSW status 1; check sense) */
    USB_BOT_PHASE_ERROR   = 2,  /* Phase error (CSW status 2; reset performed) */
    USB_BOT_ERR_TRANSPORT = 3,  /* Transport / protocol failure (reset performed) */
    USB_BOT_ERR_PARAM     = 4   /* Invalid caller argument */
} usb_bot_status_t;

/* ---- Data transfer direction ------------------------------------------- */

typedef enum usb_bot_dir {
    USB_BOT_DIR_NONE = 0,
    USB_BOT_DIR_IN   = 1,
    USB_BOT_DIR_OUT  = 2
} usb_bot_dir_t;

/* ---- Transport callback vtable ----------------------------------------- */

typedef struct usb_bot_ops {
    /* Bulk OUT transfer on the bulk-out endpoint. */
    int (*bulk_out)(void *ctx, const void *buf, uint32_t len, uint32_t *actual);
    /* Bulk IN transfer on the bulk-in endpoint. */
    int (*bulk_in)(void *ctx, void *buf, uint32_t len, uint32_t *actual);
    /* EP0 control transfer. */
    int (*control)(void *ctx, uint8_t req_type, uint8_t req,
                   uint16_t value, uint16_t index,
                   void *data, uint16_t len, uint32_t *actual);
    /* Clear endpoint HALT (is_bulk_in != 0 -> Bulk IN, 0 -> Bulk OUT). */
    int (*clear_halt)(void *ctx, int is_bulk_in);
} usb_bot_ops_t;

/* ---- Device flags / quirks --------------------------------------------- */

#define USB_BOT_FLAG_IGNORE_RESIDUE (1u << 0)
#define USB_BOT_FLAG_PAD_CDB_12     (1u << 1)
#define USB_BOT_FLAG_GO_SLOW        (1u << 2)

#define USB_BOT_DEFAULT_MAX_XFER_BYTES 32768u
#define USB_BOT_DEFAULT_RESET_DELAY_MS 50u

/* ---- BOT Device Context ------------------------------------------------ */

typedef struct usb_bot_dev {
    usb_bot_ops_t ops;
    void         *ctx;
    uint8_t       iface_num;
    uint8_t       subclass;
    uint8_t       max_lun;
    uint8_t       flags;
    uint32_t      next_tag;
    uint32_t      expected_csw_sig;
    uint32_t      max_xfer_bytes;
    uint32_t      reset_delay_ms;

    /* Diagnostic counters */
    uint32_t      stats_cmds;
    uint32_t      stats_resets;
    uint32_t      stats_stalls;
    uint32_t      stats_sense;
} usb_bot_dev_t;

/* ---- SCSI command & result structures ---------------------------------- */

typedef struct usb_bot_cmd {
    uint8_t       lun;
    uint8_t       cdb_len;
    usb_bot_dir_t dir;
    uint8_t       cdb[16];
    void         *data;
    uint32_t      data_len;
} usb_bot_cmd_t;

typedef struct usb_bot_result {
    usb_bot_status_t status;
    uint8_t          csw_status;
    uint8_t          sense_valid;
    uint8_t          sense_key;
    uint8_t          asc;
    uint8_t          ascq;
    uint32_t         transferred;
    uint32_t         residue;
    uint8_t          sense[18];
} usb_bot_result_t;

/* ---- Parsed INQUIRY & LUN probe info ----------------------------------- */

typedef struct usb_bot_inquiry {
    uint8_t  periph_type;
    uint8_t  removable;
    uint8_t  version;
    uint8_t  raw[36];
    char     vendor[9];     /* 8 chars + NUL */
    char     product[17];   /* 16 chars + NUL */
    char     rev[5];        /* 4 chars + NUL */
} usb_bot_inquiry_t;

typedef struct usb_bot_lun_info {
    uint8_t           lun;
    uint8_t           present;       /* LUN responded to INQUIRY */
    uint8_t           media_ready;   /* Media present and capacity read */
    uint8_t           removable;
    uint8_t           write_protect;
    uint8_t           periph_type;
    uint32_t          last_lba;
    uint32_t          total_sectors; /* last_lba + 1 (capped at 0xFFFFFFFF) */
    uint32_t          block_size;
    usb_bot_inquiry_t inq;
} usb_bot_lun_info_t;

/* ---- MBR / Superfloppy partition table parsing ------------------------- */

#define USB_BOT_MAX_PARTITIONS 4

typedef struct usb_bot_partition {
    uint32_t start_lba;
    uint32_t sector_count;
    uint8_t  part_type;     /* MBR type (0x01/0x04/0x06/0x0B/0x0C/0x0E...) */
    uint8_t  bootable;
    uint8_t  is_superfloppy;
    uint8_t  reserved;
} usb_bot_partition_t;

/* ---- Public API -------------------------------------------------------- */

void usb_bot_init(usb_bot_dev_t *dev, const usb_bot_ops_t *ops, void *ctx,
                  uint8_t iface_num, uint8_t subclass);

int  usb_bot_get_max_lun(usb_bot_dev_t *dev, uint8_t *out_max_lun);
int  usb_bot_reset_recovery(usb_bot_dev_t *dev);

int  usb_bot_transport(usb_bot_dev_t *dev, const usb_bot_cmd_t *cmd,
                       usb_bot_result_t *res);

int  usb_bot_exec_scsi(usb_bot_dev_t *dev, const usb_bot_cmd_t *cmd,
                       usb_bot_result_t *res, int max_retries);

/* Standard SCSI command helpers */
int  usb_bot_inquiry(usb_bot_dev_t *dev, uint8_t lun,
                     usb_bot_inquiry_t *out, usb_bot_result_t *res);
int  usb_bot_test_unit_ready(usb_bot_dev_t *dev, uint8_t lun,
                             usb_bot_result_t *res);
int  usb_bot_request_sense(usb_bot_dev_t *dev, uint8_t lun,
                           uint8_t sense[18], usb_bot_result_t *res);
int  usb_bot_read_capacity10(usb_bot_dev_t *dev, uint8_t lun,
                             uint32_t *out_last_lba, uint32_t *out_block_size,
                             usb_bot_result_t *res);
int  usb_bot_read10(usb_bot_dev_t *dev, uint8_t lun,
                    uint32_t lba, uint32_t num_blocks, uint32_t block_size,
                    void *buf, usb_bot_result_t *res);
int  usb_bot_write10(usb_bot_dev_t *dev, uint8_t lun,
                     uint32_t lba, uint32_t num_blocks, uint32_t block_size,
                     const void *buf, usb_bot_result_t *res);
int  usb_bot_mode_sense6(usb_bot_dev_t *dev, uint8_t lun, uint8_t page_code,
                         void *buf, uint8_t len, int *out_write_protect,
                         usb_bot_result_t *res);
int  usb_bot_prevent_allow(usb_bot_dev_t *dev, uint8_t lun, int prevent,
                           usb_bot_result_t *res);

/* High-level LUN probe (INQUIRY -> TUR -> READ CAPACITY(10) -> MODE SENSE(6)) */
int  usb_bot_probe_lun(usb_bot_dev_t *dev, uint8_t lun,
                       usb_bot_lun_info_t *info);

/* Parse sector 0 (MBR or superfloppy FAT VBR) into partition descriptors.
 * Returns number of FAT partitions found (0..USB_BOT_MAX_PARTITIONS). */
int  usb_bot_parse_partitions(const uint8_t sector0[512],
                              uint32_t total_sectors,
                              usb_bot_partition_t out_parts[USB_BOT_MAX_PARTITIONS]);

#endif /* HWCORE_USB_BOT_H */
