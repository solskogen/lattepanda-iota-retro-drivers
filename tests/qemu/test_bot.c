/*
 * test_bot.c - Bare-metal QEMU test for common/hwcore/usb_bot.c
 *
 * Exercises the portable Bulk-Only Transport (BBB/BOT) core against a complete
 * simulated USB Mass Storage BOT device backed by a 256-sector RAM disk (2 LUNs),
 * verifying:
 *   1. Get Max LUN (0xFE) normal response & STALL fallback to 0
 *   2. INQUIRY on LUN 0 and LUN 1 (vendor/product/rev/removable parsing)
 *   3. TEST UNIT READY with initial UNIT ATTENTION -> auto REQUEST SENSE + retry
 *   4. READ CAPACITY (10)
 *   5. MODE SENSE (6) write-protect detection & PREVENT ALLOW MEDIUM REMOVAL
 *   6. Multi-sector WRITE(10) & READ(10) round-trip verification (1, 4, 16, 32 sectors)
 *   7. Residue handling (short transfer with non-zero dCSWDataResidue)
 *   8. Data-stage STALL + ClearFeature HALT + CSW(FAIL) + auto REQUEST SENSE
 *   9. Phase Error (CSW status 2) -> full BOT Reset Recovery (0xFF + clear_halt IN & OUT)
 *  10. Double CSW STALL -> full BOT Reset Recovery + continued I/O
 *  11. Bad CSW tag -> full BOT Reset Recovery
 *  12. Write-protected LUN failure (DATA PROTECT 0x07/0x27) without retry storm
 *  13. Empty LUN 1 (NOT READY / MEDIUM NOT PRESENT 0x02/0x3A)
 *  14. MBR & Superfloppy FAT partition table parsing
 */
#include "libk.h"
#include "usb_bot.h"

#define SIM_SECTORS     256u
#define SIM_BLOCK_SIZE  512u
#define SIM_DISK_BYTES  (SIM_SECTORS * SIM_BLOCK_SIZE)

typedef enum sim_phase {
    PHASE_IDLE = 0,
    PHASE_DATA_IN,
    PHASE_DATA_OUT,
    PHASE_CSW
} sim_phase_t;

/* Fault-injection flags for the simulated BOT device */
typedef struct sim_fault {
    int stall_get_max_lun;
    int stall_next_data_in;       /* STALL during data IN, fail with sense */
    int force_phase_error_once;   /* Return CSW status 2 once */
    int double_stall_csw_once;    /* STALL CSW twice -> forces BOT reset recovery */
    int corrupt_csw_tag_once;     /* Return wrong CSW tag once -> forces BOT reset */
    int short_read_bytes;         /* Truncate next DATA_IN to this many bytes */
    int zlp_before_csw_once;      /* Emit 0-byte packet before CSW once */
} sim_fault_t;

typedef struct sim_lun {
    int     media_present;
    int     write_protect;
    int     unit_attention;       /* Pending UNIT ATTENTION (0x06/0x29) */
    int     prevent_removal;
    uint8_t sense_key;
    uint8_t asc;
    uint8_t ascq;
    uint8_t *storage;
} sim_lun_t;

typedef struct sim_bot_device {
    uint8_t     iface_num;
    uint8_t     max_lun;
    sim_phase_t phase;
    uint32_t    cur_tag;
    uint8_t     cur_lun;
    uint8_t     cur_op;
    uint32_t    data_len;
    uint32_t    data_pos;
    uint32_t    rw_lba;
    uint32_t    rw_blocks;
    uint8_t     csw_status;
    uint32_t    csw_residue;
    int         in_halted;
    int         out_halted;
    int         csw_stall_rem;

    /* Scratch buffer for non-disk IN data (INQUIRY, READ CAP, SENSE, MODE SENSE) */
    uint8_t     resp_buf[64];
    uint32_t    resp_len;
    int         data_from_disk;

    /* Counters verified by test assertions */
    uint32_t    cnt_reset_req;
    uint32_t    cnt_get_max_lun;
    uint32_t    cnt_clear_halt_in;
    uint32_t    cnt_clear_halt_out;
    uint32_t    cnt_req_sense;

    sim_fault_t fault;
    sim_lun_t   luns[2];
} sim_bot_device_t;

static uint8_t g_ramdisk_lun0[SIM_DISK_BYTES];
static uint8_t g_io_buf_w[32 * SIM_BLOCK_SIZE];
static uint8_t g_io_buf_r[32 * SIM_BLOCK_SIZE];

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static void sim_set_sense(sim_lun_t *l, uint8_t key, uint8_t asc, uint8_t ascq) {
    l->sense_key = key;
    l->asc = asc;
    l->ascq = ascq;
}

static void sim_clear_sense(sim_lun_t *l) {
    l->sense_key = SCSI_SENSE_NONE;
    l->asc = 0;
    l->ascq = 0;
}

static void sim_handle_cbw(sim_bot_device_t *d, const usb_bot_cbw_t *cbw) {
    sim_lun_t *lun;
    uint8_t op = cbw->cdb[0];

    d->cur_tag = cbw->tag;
    d->cur_lun = cbw->lun & 0x0Fu;
    d->cur_op = op;
    d->data_len = cbw->data_len;
    d->data_pos = 0;
    d->csw_status = USB_BOT_CSW_OK;
    d->csw_residue = 0;
    d->resp_len = 0;
    d->data_from_disk = 0;

    if (d->cur_lun > d->max_lun) {
        d->csw_status = USB_BOT_CSW_FAIL;
        d->csw_residue = cbw->data_len;
        d->phase = PHASE_CSW;
        return;
    }

    lun = &d->luns[d->cur_lun];

    /* INQUIRY and REQUEST SENSE are always allowed even during Unit Attention */
    if (op == SCSI_OP_INQUIRY) {
        memset(d->resp_buf, 0, 36);
        d->resp_buf[0] = 0x00; /* Direct-access block device */
        d->resp_buf[1] = 0x80; /* RMB = removable */
        d->resp_buf[2] = 0x04; /* SPC-2 */
        d->resp_buf[3] = 0x02; /* Response data format */
        d->resp_buf[4] = 31;   /* Additional length */
        memcpy(&d->resp_buf[8],  "LP98SIM ", 8);
        memcpy(&d->resp_buf[16], (d->cur_lun == 0) ? "USB FLASH FIT   " : "USB CARD READER ", 16);
        memcpy(&d->resp_buf[32], "1.00", 4);
        d->resp_len = 36;
        d->phase = (cbw->data_len > 0) ? PHASE_DATA_IN : PHASE_CSW;
        return;
    }

    if (op == SCSI_OP_REQUEST_SENSE) {
        d->cnt_req_sense++;
        memset(d->resp_buf, 0, 18);
        d->resp_buf[0] = 0x70; /* Current errors, fixed format */
        d->resp_buf[2] = lun->sense_key & 0x0Fu;
        d->resp_buf[7] = 10;   /* Additional sense length */
        d->resp_buf[12] = lun->asc;
        d->resp_buf[13] = lun->ascq;
        sim_clear_sense(lun);
        d->resp_len = 18;
        d->phase = (cbw->data_len > 0) ? PHASE_DATA_IN : PHASE_CSW;
        return;
    }

    /* Unit Attention check for all other commands */
    if (lun->unit_attention) {
        lun->unit_attention = 0;
        sim_set_sense(lun, SCSI_SENSE_UNIT_ATTENTION, SCSI_ASC_POWER_ON_RESET, 0x00);
        d->csw_status = USB_BOT_CSW_FAIL;
        d->csw_residue = cbw->data_len;
        if (cbw->data_len > 0 && (cbw->flags & USB_BOT_CBW_FLAG_IN)) {
            d->in_halted = 1;
            d->phase = PHASE_DATA_IN;
        } else {
            d->phase = PHASE_CSW;
        }
        return;
    }

    /* Media presence check */
    if (!lun->media_present) {
        sim_set_sense(lun, SCSI_SENSE_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRESENT, 0x00);
        d->csw_status = USB_BOT_CSW_FAIL;
        d->csw_residue = cbw->data_len;
        if (cbw->data_len > 0 && (cbw->flags & USB_BOT_CBW_FLAG_IN)) {
            d->in_halted = 1;
            d->phase = PHASE_DATA_IN;
        } else {
            d->phase = PHASE_CSW;
        }
        return;
    }

    switch (op) {
    case SCSI_OP_TEST_UNIT_READY:
        sim_clear_sense(lun);
        d->phase = PHASE_CSW;
        break;

    case SCSI_OP_READ_CAPACITY_10:
        sim_clear_sense(lun);
        put_be32(&d->resp_buf[0], SIM_SECTORS - 1u);
        put_be32(&d->resp_buf[4], SIM_BLOCK_SIZE);
        d->resp_len = 8;
        d->phase = PHASE_DATA_IN;
        break;

    case SCSI_OP_MODE_SENSE_6:
        sim_clear_sense(lun);
        memset(d->resp_buf, 0, 8);
        d->resp_buf[0] = 3; /* Mode data length */
        d->resp_buf[1] = 0; /* Medium type */
        d->resp_buf[2] = lun->write_protect ? 0x80u : 0x00u;
        d->resp_buf[3] = 0; /* Block descriptor length */
        d->resp_len = 4;
        d->phase = PHASE_DATA_IN;
        break;

    case SCSI_OP_PREVENT_ALLOW:
        sim_clear_sense(lun);
        lun->prevent_removal = (cbw->cdb[4] & 1u) ? 1 : 0;
        d->phase = PHASE_CSW;
        break;

    case SCSI_OP_READ_10: {
        uint32_t lba = be32(&cbw->cdb[2]);
        uint16_t cnt = be16(&cbw->cdb[7]);
        if (lba >= SIM_SECTORS || cnt == 0 || lba + cnt > SIM_SECTORS) {
            sim_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0x00);
            d->csw_status = USB_BOT_CSW_FAIL;
            d->csw_residue = cbw->data_len;
            d->in_halted = 1;
            d->phase = PHASE_DATA_IN;
            break;
        }
        sim_clear_sense(lun);
        d->rw_lba = lba;
        d->rw_blocks = cnt;
        d->data_from_disk = 1;
        d->phase = PHASE_DATA_IN;
        break;
    }

    case SCSI_OP_WRITE_10: {
        uint32_t lba = be32(&cbw->cdb[2]);
        uint16_t cnt = be16(&cbw->cdb[7]);
        if (lun->write_protect) {
            sim_set_sense(lun, SCSI_SENSE_DATA_PROTECT, SCSI_ASC_WRITE_PROTECTED, 0x00);
            d->csw_status = USB_BOT_CSW_FAIL;
            d->csw_residue = cbw->data_len;
            d->out_halted = 1;
            d->phase = PHASE_DATA_OUT;
            break;
        }
        if (lba >= SIM_SECTORS || cnt == 0 || lba + cnt > SIM_SECTORS) {
            sim_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0x00);
            d->csw_status = USB_BOT_CSW_FAIL;
            d->csw_residue = cbw->data_len;
            d->out_halted = 1;
            d->phase = PHASE_DATA_OUT;
            break;
        }
        sim_clear_sense(lun);
        d->rw_lba = lba;
        d->rw_blocks = cnt;
        d->data_from_disk = 1;
        d->phase = PHASE_DATA_OUT;
        break;
    }

    default:
        sim_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
        d->csw_status = USB_BOT_CSW_FAIL;
        d->csw_residue = cbw->data_len;
        d->phase = PHASE_CSW;
        break;
    }
}

/* ---- Simulated transport callbacks ------------------------------------- */

static int sim_bulk_out(void *ctx, const void *buf, uint32_t len, uint32_t *actual) {
    sim_bot_device_t *d = (sim_bot_device_t *)ctx;
    if (actual) *actual = 0;

    if (d->out_halted) {
        return USB_BOT_XFER_STALLED;
    }

    if (d->phase == PHASE_IDLE) {
        const usb_bot_cbw_t *cbw = (const usb_bot_cbw_t *)buf;
        if (len != USB_BOT_CBW_LEN || cbw->signature != USB_BOT_CBW_SIG) {
            d->out_halted = 1;
            return USB_BOT_XFER_STALLED;
        }
        sim_handle_cbw(d, cbw);
        if (actual) *actual = len;
        return USB_BOT_XFER_OK;
    }

    if (d->phase == PHASE_DATA_OUT) {
        uint32_t avail = d->rw_blocks * SIM_BLOCK_SIZE;
        uint32_t to_copy = (len > avail) ? avail : len;
        if (d->data_from_disk && d->luns[d->cur_lun].storage) {
            memcpy(d->luns[d->cur_lun].storage + d->rw_lba * SIM_BLOCK_SIZE, buf, to_copy);
        }
        d->data_pos = to_copy;
        d->csw_residue = (d->data_len > to_copy) ? (d->data_len - to_copy) : 0;
        d->phase = PHASE_CSW;
        if (actual) *actual = to_copy;
        return (to_copy == len) ? USB_BOT_XFER_OK : USB_BOT_XFER_SHORT;
    }

    return USB_BOT_XFER_STALLED;
}

static int sim_bulk_in(void *ctx, void *buf, uint32_t len, uint32_t *actual) {
    sim_bot_device_t *d = (sim_bot_device_t *)ctx;
    if (actual) *actual = 0;

    if (d->in_halted) {
        return USB_BOT_XFER_STALLED;
    }

    if (d->phase == PHASE_DATA_IN) {
        if (d->fault.stall_next_data_in) {
            d->fault.stall_next_data_in = 0;
            d->in_halted = 1;
            sim_set_sense(&d->luns[d->cur_lun], SCSI_SENSE_MEDIUM_ERROR, 0x11, 0x00);
            d->csw_status = USB_BOT_CSW_FAIL;
            d->csw_residue = d->data_len;
            d->phase = PHASE_CSW;
            return USB_BOT_XFER_STALLED;
        }

        uint32_t avail = d->data_from_disk ? (d->rw_blocks * SIM_BLOCK_SIZE) : d->resp_len;
        if (d->fault.short_read_bytes > 0) {
            if ((uint32_t)d->fault.short_read_bytes < avail) {
                avail = (uint32_t)d->fault.short_read_bytes;
            }
            d->fault.short_read_bytes = 0;
        }
        uint32_t to_copy = (len > avail) ? avail : len;

        if (d->data_from_disk) {
            memcpy(buf, d->luns[d->cur_lun].storage + d->rw_lba * SIM_BLOCK_SIZE, to_copy);
        } else {
            memcpy(buf, d->resp_buf, to_copy);
        }

        d->data_pos = to_copy;
        d->csw_residue = (d->data_len > to_copy) ? (d->data_len - to_copy) : 0;
        d->phase = PHASE_CSW;
        if (actual) *actual = to_copy;
        return (to_copy == len) ? USB_BOT_XFER_OK : USB_BOT_XFER_SHORT;
    }

    if (d->phase == PHASE_CSW) {
        if (d->fault.zlp_before_csw_once) {
            d->fault.zlp_before_csw_once = 0;
            if (actual) *actual = 0;
            return USB_BOT_XFER_SHORT;
        }

        if (d->fault.double_stall_csw_once) {
            d->fault.double_stall_csw_once = 0;
            d->csw_stall_rem = 2;
        }
        if (d->csw_stall_rem > 0) {
            d->csw_stall_rem--;
            d->in_halted = 1;
            return USB_BOT_XFER_STALLED;
        }

        usb_bot_csw_t csw;
        csw.signature = USB_BOT_CSW_SIG;
        csw.tag = d->cur_tag;
        csw.residue = d->csw_residue;
        csw.status = d->csw_status;

        if (d->fault.force_phase_error_once) {
            d->fault.force_phase_error_once = 0;
            csw.status = USB_BOT_CSW_PHASE_ERROR;
        }
        if (d->fault.corrupt_csw_tag_once) {
            d->fault.corrupt_csw_tag_once = 0;
            csw.tag ^= 0xDEADBEEFu;
        }

        uint32_t to_copy = (len < USB_BOT_CSW_LEN) ? len : USB_BOT_CSW_LEN;
        memcpy(buf, &csw, to_copy);
        d->phase = PHASE_IDLE;
        if (actual) *actual = to_copy;
        return (to_copy == USB_BOT_CSW_LEN) ? USB_BOT_XFER_OK : USB_BOT_XFER_SHORT;
    }

    return USB_BOT_XFER_STALLED;
}

static int sim_control(void *ctx, uint8_t req_type, uint8_t req,
                       uint16_t value, uint16_t index,
                       void *data, uint16_t len, uint32_t *actual) {
    sim_bot_device_t *d = (sim_bot_device_t *)ctx;
    if (actual) *actual = 0;

    if (req_type == USB_RT_CLASS_IFACE_IN && req == USB_BOT_REQ_GET_MAX_LUN &&
        value == 0 && index == d->iface_num && len >= 1) {
        d->cnt_get_max_lun++;
        if (d->fault.stall_get_max_lun) {
            d->fault.stall_get_max_lun = 0;
            return USB_BOT_XFER_STALLED;
        }
        *(uint8_t *)data = d->max_lun;
        if (actual) *actual = 1;
        return USB_BOT_XFER_OK;
    }

    if (req_type == USB_RT_CLASS_IFACE_OUT && req == USB_BOT_REQ_RESET &&
        value == 0 && index == d->iface_num && len == 0) {
        d->cnt_reset_req++;
        d->phase = PHASE_IDLE;
        d->csw_stall_rem = 0;
        /* BOT spec: Reset leaves pipes ready for ClearFeature HALT */
        return USB_BOT_XFER_OK;
    }

    return USB_BOT_XFER_STALLED;
}

static int sim_clear_halt(void *ctx, int is_bulk_in) {
    sim_bot_device_t *d = (sim_bot_device_t *)ctx;
    if (is_bulk_in) {
        d->cnt_clear_halt_in++;
        d->in_halted = 0;
        if (d->phase == PHASE_DATA_IN) d->phase = PHASE_CSW;
    } else {
        d->cnt_clear_halt_out++;
        d->out_halted = 0;
        if (d->phase == PHASE_DATA_OUT) d->phase = PHASE_CSW;
    }
    return USB_BOT_XFER_OK;
}

static void fill_pattern(uint8_t *buf, uint32_t len, uint32_t seed) {
    uint32_t i;
    for (i = 0; i < len; i++) {
        buf[i] = (uint8_t)((seed * 37u + i * 13u + (i >> 8) * 7u) & 0xFFu);
    }
}

void test_main(void) {
    sim_bot_device_t sim;
    usb_bot_dev_t bot;
    usb_bot_ops_t ops;
    usb_bot_result_t res;
    usb_bot_inquiry_t inq;
    usb_bot_lun_info_t info;
    uint8_t max_lun = 0xFF;
    uint32_t last_lba = 0, blk_sz = 0;
    uint8_t ms_buf[8];
    int wp = -1;
    int rc;

    memset(&sim, 0, sizeof(sim));
    memset(g_ramdisk_lun0, 0, sizeof(g_ramdisk_lun0));
    sim.iface_num = 0;
    sim.max_lun = 1; /* 2 LUNs: LUN 0 = flash drive, LUN 1 = empty card reader slot */
    sim.luns[0].media_present = 1;
    sim.luns[0].write_protect = 0;
    sim.luns[0].unit_attention = 1; /* Simulate power-on UNIT ATTENTION */
    sim.luns[0].storage = g_ramdisk_lun0;

    sim.luns[1].media_present = 0;  /* Empty slot */
    sim.luns[1].unit_attention = 0;
    sim.luns[1].storage = NULL;

    ops.bulk_out   = sim_bulk_out;
    ops.bulk_in    = sim_bulk_in;
    ops.control    = sim_control;
    ops.clear_halt = sim_clear_halt;

    usb_bot_init(&bot, &ops, &sim, 0, USB_SC_SCSI);
    bot.reset_delay_ms = 1; /* Fast reset delay for QEMU test */

    /* ---- Test 1: Get Max LUN (normal + STALL fallback) ---- */
    rc = usb_bot_get_max_lun(&bot, &max_lun);
    TEST_ASSERT(rc == USB_BOT_OK && max_lun == 1 && sim.cnt_get_max_lun == 1,
                "Get Max LUN failed: rc=%d max_lun=%u", rc, max_lun);
    kprintf("[bot] Test 1a PASS: Get Max LUN = %u\n", max_lun);

    sim.fault.stall_get_max_lun = 1;
    rc = usb_bot_get_max_lun(&bot, &max_lun);
    TEST_ASSERT(rc == USB_BOT_OK && max_lun == 0,
                "Get Max LUN STALL fallback failed: rc=%d max_lun=%u", rc, max_lun);
    /* Restore max_lun = 1 */
    rc = usb_bot_get_max_lun(&bot, &max_lun);
    TEST_ASSERT(rc == USB_BOT_OK && max_lun == 1, "Get Max LUN restore failed");
    kprintf("[bot] Test 1b PASS: Get Max LUN STALL fallback -> 0\n");

    /* ---- Test 2: INQUIRY on LUN 0 and LUN 1 ---- */
    rc = usb_bot_inquiry(&bot, 0, &inq, &res);
    TEST_ASSERT(rc == USB_BOT_OK, "INQUIRY LUN0 failed: rc=%d", rc);
    TEST_ASSERT(inq.periph_type == 0x00 && inq.removable == 1,
                "INQUIRY LUN0 unexpected type=%u rmb=%u", inq.periph_type, inq.removable);
    TEST_ASSERT(memcmp(inq.vendor, "LP98SIM ", 8) == 0, "INQUIRY vendor mismatch");
    TEST_ASSERT(memcmp(inq.product, "USB FLASH FIT   ", 16) == 0, "INQUIRY product mismatch");
    kprintf("[bot] Test 2 PASS: INQUIRY LUN0='%s' '%s' rev='%s' rmb=%u\n",
            inq.vendor, inq.product, inq.rev, inq.removable);

    /* ---- Test 3: TEST UNIT READY with initial UNIT ATTENTION -> auto REQUEST SENSE + retry ---- */
    uint32_t sense_before = sim.cnt_req_sense;
    rc = usb_bot_test_unit_ready(&bot, 0, &res);
    TEST_ASSERT(rc == USB_BOT_OK, "TUR after Unit Attention failed: rc=%d", rc);
    TEST_ASSERT(sim.cnt_req_sense == sense_before + 1,
                "Expected 1 auto REQUEST SENSE for Unit Attention, got %u",
                sim.cnt_req_sense - sense_before);
    kprintf("[bot] Test 3 PASS: TUR absorbed Unit Attention via auto REQUEST SENSE + retry\n");

    /* ---- Test 4: READ CAPACITY (10) ---- */
    rc = usb_bot_read_capacity10(&bot, 0, &last_lba, &blk_sz, &res);
    TEST_ASSERT(rc == USB_BOT_OK && last_lba == SIM_SECTORS - 1u && blk_sz == SIM_BLOCK_SIZE,
                "READ CAPACITY failed: rc=%d last=%u blk=%u", rc, last_lba, blk_sz);
    kprintf("[bot] Test 4 PASS: READ CAPACITY(10) last_lba=%u block_size=%u\n", last_lba, blk_sz);

    /* ---- Test 5: MODE SENSE (6) & PREVENT ALLOW ---- */
    rc = usb_bot_mode_sense6(&bot, 0, 0x3Fu, ms_buf, sizeof(ms_buf), &wp, &res);
    TEST_ASSERT(rc == USB_BOT_OK && wp == 0, "MODE SENSE(6) failed: rc=%d wp=%d", rc, wp);
    rc = usb_bot_prevent_allow(&bot, 0, 1, &res);
    TEST_ASSERT(rc == USB_BOT_OK && sim.luns[0].prevent_removal == 1, "PREVENT ALLOW lock failed");
    rc = usb_bot_prevent_allow(&bot, 0, 0, &res);
    TEST_ASSERT(rc == USB_BOT_OK && sim.luns[0].prevent_removal == 0, "PREVENT ALLOW unlock failed");
    kprintf("[bot] Test 5 PASS: MODE SENSE(6) WP=%d & PREVENT/ALLOW lock/unlock\n", wp);

    /* ---- Test 6: Multi-sector WRITE(10) & READ(10) round-trip ---- */
    static const uint32_t test_lbas[]   = { 0, 1, 17, 100, 224 };
    static const uint32_t test_counts[] = { 1, 4, 16, 32,  32 };
    uint32_t ti;
    for (ti = 0; ti < 5; ti++) {
        uint32_t lba = test_lbas[ti];
        uint32_t cnt = test_counts[ti];
        uint32_t bytes = cnt * SIM_BLOCK_SIZE;

        fill_pattern(g_io_buf_w, bytes, 0xA000u + ti * 100u);
        memset(g_io_buf_r, 0x55, bytes);

        rc = usb_bot_write10(&bot, 0, lba, cnt, SIM_BLOCK_SIZE, g_io_buf_w, &res);
        TEST_ASSERT(rc == USB_BOT_OK && res.transferred == bytes && res.residue == 0,
                    "WRITE(10) lba=%u cnt=%u failed: rc=%d xfer=%u", lba, cnt, rc, res.transferred);

        /* Verify RAM disk received exact bytes */
        TEST_ASSERT(memcmp(g_ramdisk_lun0 + lba * SIM_BLOCK_SIZE, g_io_buf_w, bytes) == 0,
                    "RAM disk mismatch after WRITE(10) lba=%u cnt=%u", lba, cnt);

        rc = usb_bot_read10(&bot, 0, lba, cnt, SIM_BLOCK_SIZE, g_io_buf_r, &res);
        TEST_ASSERT(rc == USB_BOT_OK && res.transferred == bytes && res.residue == 0,
                    "READ(10) lba=%u cnt=%u failed: rc=%d xfer=%u", lba, cnt, rc, res.transferred);

        TEST_ASSERT(memcmp(g_io_buf_r, g_io_buf_w, bytes) == 0,
                    "READ(10) data mismatch at lba=%u cnt=%u", lba, cnt);
    }
    kprintf("[bot] Test 6 PASS: Multi-sector WRITE(10)/READ(10) round-trip (1,4,16,32 sectors)\n");

    /* ---- Test 7: Residue handling (short DATA_IN + spurious ZLP before CSW) ---- */
    sim.fault.short_read_bytes = 512 + 256; /* Request 4 sectors (2048 B), get 768 B */
    sim.fault.zlp_before_csw_once = 1;
    rc = usb_bot_read10(&bot, 0, 17, 4, SIM_BLOCK_SIZE, g_io_buf_r, &res);
    TEST_ASSERT(rc == USB_BOT_OK && res.transferred == 768u && res.residue == 1280u,
                "Residue test failed: rc=%d xfer=%u resid=%u", rc, res.transferred, res.residue);
    kprintf("[bot] Test 7 PASS: Residue handling xfer=%u resid=%u (with spurious ZLP retry)\n",
            res.transferred, res.residue);

    /* ---- Test 8: Data-stage STALL + ClearFeature HALT + CSW(FAIL) + auto REQUEST SENSE ---- */
    uint32_t clr_in_before = sim.cnt_clear_halt_in;
    sense_before = sim.cnt_req_sense;
    sim.fault.stall_next_data_in = 1;
    rc = usb_bot_read10(&bot, 0, 17, 2, SIM_BLOCK_SIZE, g_io_buf_r, &res);
    TEST_ASSERT(rc == USB_BOT_CMD_FAILED, "Expected CMD_FAILED on data STALL, got %d", rc);
    TEST_ASSERT(sim.cnt_clear_halt_in == clr_in_before + 1, "Expected ClearHalt(IN) on data STALL");
    TEST_ASSERT(sim.cnt_req_sense == sense_before + 1, "Expected auto REQUEST SENSE after data STALL");
    TEST_ASSERT(res.sense_valid && res.sense_key == SCSI_SENSE_MEDIUM_ERROR && res.asc == 0x11,
                "Unexpected sense after STALL: valid=%u key=%x asc=%x",
                res.sense_valid, res.sense_key, res.asc);
    kprintf("[bot] Test 8 PASS: Data STALL -> ClearHalt(IN) -> CSW(FAIL) -> REQUEST SENSE (03/11/00)\n");

    /* ---- Test 9: Phase Error (CSW status 2) -> BOT Reset Recovery (0xFF + clear_halt IN & OUT) ---- */
    uint32_t resets_before = sim.cnt_reset_req;
    uint32_t clr_out_before = sim.cnt_clear_halt_out;
    clr_in_before = sim.cnt_clear_halt_in;
    sim.fault.force_phase_error_once = 1;
    /* usb_bot_read10 uses max_retries=2, so it will recover via BOT Reset and succeed on retry! */
    rc = usb_bot_read10(&bot, 0, 17, 4, SIM_BLOCK_SIZE, g_io_buf_r, &res);
    TEST_ASSERT(rc == USB_BOT_OK, "Phase-error recovery retry failed: rc=%d", rc);
    TEST_ASSERT(sim.cnt_reset_req == resets_before + 1, "Expected BOT Reset 0xFF on Phase Error");
    TEST_ASSERT(sim.cnt_clear_halt_in >= clr_in_before + 1 &&
                sim.cnt_clear_halt_out >= clr_out_before + 1,
                "Expected ClearHalt on both Bulk-IN and Bulk-OUT during BOT Reset Recovery");
    kprintf("[bot] Test 9 PASS: Phase Error -> BOT Reset Recovery (0xFF + clear_halt IN/OUT) -> retry OK\n");

    /* ---- Test 10: Double CSW STALL -> BOT Reset Recovery -> retry OK ---- */
    resets_before = sim.cnt_reset_req;
    sim.fault.double_stall_csw_once = 1;
    rc = usb_bot_read10(&bot, 0, 0, 1, SIM_BLOCK_SIZE, g_io_buf_r, &res);
    TEST_ASSERT(rc == USB_BOT_OK && sim.cnt_reset_req == resets_before + 1,
                "Double CSW STALL recovery failed: rc=%d resets=%u", rc, sim.cnt_reset_req);
    kprintf("[bot] Test 10 PASS: Double CSW STALL -> BOT Reset Recovery -> retry OK\n");

    /* ---- Test 11: Corrupted CSW tag -> BOT Reset Recovery -> retry OK ---- */
    resets_before = sim.cnt_reset_req;
    sim.fault.corrupt_csw_tag_once = 1;
    rc = usb_bot_read10(&bot, 0, 0, 1, SIM_BLOCK_SIZE, g_io_buf_r, &res);
    TEST_ASSERT(rc == USB_BOT_OK && sim.cnt_reset_req == resets_before + 1,
                "Bad CSW tag recovery failed: rc=%d resets=%u", rc, sim.cnt_reset_req);
    kprintf("[bot] Test 11 PASS: Bad CSW tag -> BOT Reset Recovery -> retry OK\n");

    /* ---- Test 12: Write-protected LUN detection ---- */
    sim.luns[0].write_protect = 1;
    rc = usb_bot_mode_sense6(&bot, 0, 0x3Fu, ms_buf, sizeof(ms_buf), &wp, &res);
    TEST_ASSERT(rc == USB_BOT_OK && wp == 1, "Expected WP=1 from MODE SENSE(6)");
    sense_before = sim.cnt_req_sense;
    rc = usb_bot_write10(&bot, 0, 0, 1, SIM_BLOCK_SIZE, g_io_buf_w, &res);
    TEST_ASSERT(rc == USB_BOT_CMD_FAILED && res.sense_valid &&
                res.sense_key == SCSI_SENSE_DATA_PROTECT && res.asc == SCSI_ASC_WRITE_PROTECTED,
                "Expected DATA_PROTECT on WP write: rc=%d key=%x asc=%x",
                rc, res.sense_key, res.asc);
    TEST_ASSERT(sim.cnt_req_sense == sense_before + 1, "WP error should NOT retry repeatedly");
    sim.luns[0].write_protect = 0;
    kprintf("[bot] Test 12 PASS: Write-protected LUN returns DATA_PROTECT (07/27/00) immediately\n");

    /* ---- Test 13: Probe LUN 0 (ready) & LUN 1 (empty card reader slot) ---- */
    rc = usb_bot_probe_lun(&bot, 0, &info);
    TEST_ASSERT(rc == USB_BOT_OK && info.present && info.media_ready &&
                info.total_sectors == SIM_SECTORS && info.block_size == 512 && info.removable,
                "usb_bot_probe_lun(0) mismatch");
    rc = usb_bot_probe_lun(&bot, 1, &info);
    TEST_ASSERT(rc == USB_BOT_OK && info.present && !info.media_ready,
                "usb_bot_probe_lun(1) expected present=1 media_ready=0");
    kprintf("[bot] Test 13 PASS: Multi-LUN probe (LUN0 ready 256 sectors, LUN1 empty)\n");

    /* ---- Test 14: MBR & Superfloppy FAT partition parser ---- */
    uint8_t sec0[512];
    usb_bot_partition_t parts[USB_BOT_MAX_PARTITIONS];
    int nparts;

    /* 14a: Standard MBR with 1 FAT32 LBA partition (type 0x0C) at LBA 63, len 193 */
    memset(sec0, 0, sizeof(sec0));
    sec0[0x1BE + 0] = 0x80;
    sec0[0x1BE + 4] = 0x0C;
    sec0[0x1BE + 8] = 63;
    sec0[0x1BE + 12] = 193;
    sec0[510] = 0x55;
    sec0[511] = 0xAA;
    nparts = usb_bot_parse_partitions(sec0, SIM_SECTORS, parts);
    TEST_ASSERT(nparts == 1 && parts[0].start_lba == 63 && parts[0].sector_count == 193 &&
                parts[0].part_type == 0x0C && parts[0].is_superfloppy == 0,
                "MBR parse failed: n=%d start=%u len=%u", nparts, parts[0].start_lba, parts[0].sector_count);

    /* 14b: Superfloppy FAT16 VBR at LBA 0 */
    memset(sec0, 0, sizeof(sec0));
    sec0[0] = 0xEB; sec0[1] = 0x3C; sec0[2] = 0x90;
    sec0[11] = 0x00; sec0[12] = 0x02; /* 512 B/sector */
    sec0[13] = 4;                     /* 4 sectors/cluster */
    sec0[16] = 2;                     /* 2 FATs */
    memcpy(&sec0[54], "FAT16   ", 8);
    sec0[510] = 0x55;
    sec0[511] = 0xAA;
    nparts = usb_bot_parse_partitions(sec0, SIM_SECTORS, parts);
    TEST_ASSERT(nparts == 1 && parts[0].start_lba == 0 && parts[0].sector_count == SIM_SECTORS &&
                parts[0].is_superfloppy == 1 && parts[0].part_type == 0x06,
                "Superfloppy parse failed");

    /* 14c: MBR with slot 0 = NTFS (0x07) and slot 1 = FAT32 (0x0C) -> must skip NTFS and return only FAT32 */
    memset(sec0, 0, sizeof(sec0));
    sec0[0x1BE + 4]  = 0x07;
    sec0[0x1BE + 8]  = 1;
    sec0[0x1BE + 12] = 62;
    sec0[0x1CE + 4]  = 0x0C;
    sec0[0x1CE + 8]  = 63;
    sec0[0x1CE + 12] = 193;
    sec0[510] = 0x55;
    sec0[511] = 0xAA;
    nparts = usb_bot_parse_partitions(sec0, SIM_SECTORS, parts);
    TEST_ASSERT(nparts == 1 && parts[0].part_type == 0x0C && parts[0].start_lba == 63,
                "MBR mixed NTFS+FAT32 parse failed: n=%d type=0x%02x", nparts, parts[0].part_type);

    /* 14d: MBR with only ext4 (0x83) / NTFS (0x07) -> must return 0 (no bogus superfloppy) */
    memset(sec0, 0, sizeof(sec0));
    sec0[0x1BE + 4]  = 0x83;
    sec0[0x1BE + 8]  = 2;
    sec0[0x1BE + 12] = 100;
    sec0[0x1CE + 4]  = 0x07;
    sec0[0x1CE + 8]  = 102;
    sec0[0x1CE + 12] = 150;
    sec0[510] = 0x55;
    sec0[511] = 0xAA;
    nparts = usb_bot_parse_partitions(sec0, SIM_SECTORS, parts);
    TEST_ASSERT(nparts == 0, "ext4/NTFS-only MBR must return 0 partitions, got %d", nparts);

    /* 14e: GPT protective MBR (0xEE) -> must return 0 */
    memset(sec0, 0, sizeof(sec0));
    sec0[0x1BE + 4]  = 0xEE;
    sec0[0x1BE + 8]  = 1;
    sec0[0x1BE + 12] = 255;
    sec0[510] = 0x55;
    sec0[511] = 0xAA;
    nparts = usb_bot_parse_partitions(sec0, SIM_SECTORS, parts);
    TEST_ASSERT(nparts == 0, "GPT protective MBR must return 0 partitions, got %d", nparts);

    /* 14f: Non-FAT NTFS VBR at LBA 0 -> must return 0 */
    memset(sec0, 0, sizeof(sec0));
    sec0[0] = 0xEB; sec0[1] = 0x52; sec0[2] = 0x90;
    memcpy(&sec0[3], "NTFS    ", 8);
    sec0[11] = 0x00; sec0[12] = 0x02;
    sec0[13] = 8;
    sec0[510] = 0x55;
    sec0[511] = 0xAA;
    nparts = usb_bot_parse_partitions(sec0, SIM_SECTORS, parts);
    TEST_ASSERT(nparts == 0, "NTFS VBR must return 0 partitions, got %d", nparts);

    kprintf("[bot] Test 14 PASS: MBR & Superfloppy FAT partition parsing (incl. non-FAT rejection)\n");

    kprintf("[bot] Summary: cmds=%u resets=%u stalls=%u auto_sense=%u\n",
            bot.stats_cmds, bot.stats_resets, bot.stats_stalls, bot.stats_sense);
    test_pass("bot");
}
