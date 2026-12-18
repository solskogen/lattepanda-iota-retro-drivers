/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * usb_bot.c - Portable USB Mass Storage Bulk-Only Transport (BBB/BOT) Core
 *
 * Modelled on Linux kernel v6.12:
 *   - drivers/usb/storage/transport.c
 *   - drivers/usb/storage/protocol.c
 *   - include/linux/usb/storage.h
 *
 * Implements USB Mass Storage Bulk-Only Transport 1.0:
 *   - CBW/CSW framing with monotonic tag verification and signature checks
 *   - Data-stage STALL handling (ClearFeature HALT + CSW fetch)
 *   - CSW STALL retry and spurious zero-length packet retry
 *   - Skipped-data-phase CSW detection and bogus-residue heuristics
 *   - Phase-error & protocol-error Bulk-Only Mass Storage Reset Recovery
 *     (class request 0xFF + delay + ClearFeature HALT on Bulk IN & Bulk OUT)
 *   - Get Max LUN (class request 0xFE) with STALL fallback to 0
 *   - Automatic REQUEST SENSE after command failure + Unit Attention retries
 *   - Standard SCSI disk commands & MBR/superfloppy partition parser
 */
#include "usb_bot.h"

/* Compile-time wire structure size validation */
typedef char usb_bot_cbw_size_check[(sizeof(usb_bot_cbw_t) == USB_BOT_CBW_LEN) ? 1 : -1];
typedef char usb_bot_csw_size_check[(sizeof(usb_bot_csw_t) == USB_BOT_CSW_LEN) ? 1 : -1];

/* ---- Endianness helpers (x86 little-endian host) ----------------------- */

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void write_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void write_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/* ---- Initialization ---------------------------------------------------- */

void usb_bot_init(usb_bot_dev_t *dev, const usb_bot_ops_t *ops, void *ctx,
                  uint8_t iface_num, uint8_t subclass) {
    if (!dev) return;
    memset(dev, 0, sizeof(*dev));
    if (ops) dev->ops = *ops;
    dev->ctx = ctx;
    dev->iface_num = iface_num;
    dev->subclass = subclass;
    dev->max_lun = 0;
    dev->next_tag = 0;
    dev->expected_csw_sig = 0;
    dev->max_xfer_bytes = USB_BOT_DEFAULT_MAX_XFER_BYTES;
    dev->reset_delay_ms = USB_BOT_DEFAULT_RESET_DELAY_MS;

    /* UFI / SFF-8020i / SFF-8070i expect 12-byte padded CDBs (Linux protocol.c) */
    if (subclass == USB_SC_UFI || subclass == USB_SC_8020 || subclass == USB_SC_8070) {
        dev->flags |= USB_BOT_FLAG_PAD_CDB_12;
    }
}

/* ---- Class-specific EP0 requests --------------------------------------- */

int usb_bot_get_max_lun(usb_bot_dev_t *dev, uint8_t *out_max_lun) {
    uint8_t buf = 0;
    uint32_t actual = 0;
    int rc;

    if (!dev || !dev->ops.control) {
        if (out_max_lun) *out_max_lun = 0;
        return USB_BOT_ERR_PARAM;
    }

    rc = dev->ops.control(dev->ctx,
                          USB_RT_CLASS_IFACE_IN,
                          USB_BOT_REQ_GET_MAX_LUN,
                          0,
                          dev->iface_num,
                          &buf,
                          1,
                          &actual);

    /*
     * Per USB Mass Storage BOT 1.0 section 3.2 and Linux usb_stor_Bulk_max_lun():
     * Devices with a single LUN may STALL Get Max LUN; any valid value is 0..15.
     */
    if ((rc == USB_BOT_XFER_OK || rc == USB_BOT_XFER_SHORT) && actual >= 1 && buf < 16u) {
        dev->max_lun = buf;
    } else {
        dev->max_lun = 0;
    }

    if (out_max_lun) *out_max_lun = dev->max_lun;
    return USB_BOT_OK;
}

int usb_bot_reset_recovery(usb_bot_dev_t *dev) {
    uint32_t actual = 0;
    int rc_reset, rc_in, rc_out;

    if (!dev || !dev->ops.control || !dev->ops.clear_halt) {
        return USB_BOT_ERR_PARAM;
    }

    dev->stats_resets++;

    /* Step 1: Bulk-Only Mass Storage Reset (class request 0xFF) */
    rc_reset = dev->ops.control(dev->ctx,
                                USB_RT_CLASS_IFACE_OUT,
                                USB_BOT_REQ_RESET,
                                0,
                                dev->iface_num,
                                NULL,
                                0,
                                &actual);

    /* Give device firmware time to reset its BOT state machine */
    if (dev->reset_delay_ms > 0) {
        osal_mdelay(dev->reset_delay_ms);
    }

    /* Step 2: Clear Feature HALT on Bulk-IN pipe */
    rc_in = dev->ops.clear_halt(dev->ctx, 1);

    /* Step 3: Clear Feature HALT on Bulk-OUT pipe */
    rc_out = dev->ops.clear_halt(dev->ctx, 0);

    if (rc_reset != USB_BOT_XFER_OK || rc_in != USB_BOT_XFER_OK || rc_out != USB_BOT_XFER_OK) {
        return USB_BOT_ERR_TRANSPORT;
    }
    return USB_BOT_OK;
}

/* ---- Core 3-phase Bulk-Only Transport ---------------------------------- */

static void parse_sense_bytes(usb_bot_result_t *res, const uint8_t *sense, uint32_t len) {
    uint8_t resp_code;
    if (!res || !sense || len < 3) return;
    if (len > sizeof(res->sense)) len = sizeof(res->sense);
    memset(res->sense, 0, sizeof(res->sense));
    memcpy(res->sense, sense, len);

    resp_code = sense[0] & 0x7Fu;
    if (resp_code == 0x70u || resp_code == 0x71u) {
        /* Fixed-format sense data */
        res->sense_valid = 1;
        res->sense_key = sense[2] & 0x0Fu;
        res->asc = (len > 12) ? sense[12] : 0;
        res->ascq = (len > 13) ? sense[13] : 0;
    } else if (resp_code == 0x72u || resp_code == 0x73u) {
        /* Descriptor-format sense data */
        res->sense_valid = 1;
        res->sense_key = sense[1] & 0x0Fu;
        res->asc = sense[2];
        res->ascq = (len > 3) ? sense[3] : 0;
    }
}

int usb_bot_transport(usb_bot_dev_t *dev, const usb_bot_cmd_t *cmd,
                      usb_bot_result_t *res) {
    usb_bot_cbw_t cbw;
    usb_bot_csw_t csw;
    uint32_t actual = 0;
    uint32_t data_actual = 0;
    uint32_t csw_actual = 0;
    uint32_t tag;
    uint32_t transport_resid = 0;
    uint32_t csw_resid = 0;
    uint8_t  cdb_len;
    int rc;
    int fake_babble_sense = 0;
    int skipped_data = 0;

    if (res) memset(res, 0, sizeof(*res));
    if (!dev || !cmd || !dev->ops.bulk_out || !dev->ops.bulk_in) {
        if (res) res->status = USB_BOT_ERR_PARAM;
        return USB_BOT_ERR_PARAM;
    }
    if (cmd->cdb_len == 0 || cmd->cdb_len > 16u) {
        if (res) res->status = USB_BOT_ERR_PARAM;
        return USB_BOT_ERR_PARAM;
    }
    if (cmd->data_len > 0 && !cmd->data) {
        if (res) res->status = USB_BOT_ERR_PARAM;
        return USB_BOT_ERR_PARAM;
    }

    dev->stats_cmds++;
    tag = ++dev->next_tag;
    if (tag == 0) tag = ++dev->next_tag;

    cdb_len = cmd->cdb_len;
    if ((dev->flags & USB_BOT_FLAG_PAD_CDB_12) && cdb_len < 12u) {
        cdb_len = 12u;
    }

    memset(&cbw, 0, sizeof(cbw));
    cbw.signature = USB_BOT_CBW_SIG;
    cbw.tag = tag;
    cbw.data_len = cmd->data_len;
    cbw.flags = (cmd->dir == USB_BOT_DIR_IN) ? USB_BOT_CBW_FLAG_IN : USB_BOT_CBW_FLAG_OUT;
    cbw.lun = cmd->lun & 0x0Fu;
    cbw.cdb_len = cdb_len;
    memcpy(cbw.cdb, cmd->cdb, cmd->cdb_len);

    /* ---- Phase 1: Send CBW ---- */
    actual = 0;
    rc = dev->ops.bulk_out(dev->ctx, &cbw, USB_BOT_CBW_LEN, &actual);
    if (rc != USB_BOT_XFER_OK || actual != USB_BOT_CBW_LEN) {
        if (rc == USB_BOT_XFER_STALLED) dev->stats_stalls++;
        usb_bot_reset_recovery(dev);
        if (res) res->status = USB_BOT_ERR_TRANSPORT;
        return USB_BOT_ERR_TRANSPORT;
    }

    if (dev->flags & USB_BOT_FLAG_GO_SLOW) {
        osal_udelay(125);
    }

    /* ---- Phase 2: Data Stage (if data_len > 0) ---- */
    if (cmd->data_len > 0) {
        data_actual = 0;
        if (cmd->dir == USB_BOT_DIR_IN) {
            rc = dev->ops.bulk_in(dev->ctx, cmd->data, cmd->data_len, &data_actual);
        } else {
            rc = dev->ops.bulk_out(dev->ctx, cmd->data, cmd->data_len, &data_actual);
        }

        if (data_actual > cmd->data_len) {
            data_actual = cmd->data_len;
        }
        transport_resid = cmd->data_len - data_actual;

        if (rc == USB_BOT_XFER_ERROR) {
            usb_bot_reset_recovery(dev);
            if (res) {
                res->status = USB_BOT_ERR_TRANSPORT;
                res->transferred = data_actual;
                res->residue = transport_resid;
            }
            return USB_BOT_ERR_TRANSPORT;
        }

        if (rc == USB_BOT_XFER_STALLED) {
            /*
             * Per BOT 1.0 sections 6.7.2 / 6.7.3: on data-stage STALL, clear
             * HALT on the stalled data pipe and proceed to read the CSW.
             */
            dev->stats_stalls++;
            if (dev->ops.clear_halt) {
                int clr = dev->ops.clear_halt(dev->ctx, (cmd->dir == USB_BOT_DIR_IN) ? 1 : 0);
                if (clr != USB_BOT_XFER_OK) {
                    usb_bot_reset_recovery(dev);
                    if (res) res->status = USB_BOT_ERR_TRANSPORT;
                    return USB_BOT_ERR_TRANSPORT;
                }
            }
        } else if (rc == USB_BOT_XFER_OVERFLOW) {
            /* Device babbled: still fetch CSW, synthesize Illegal Request sense */
            fake_babble_sense = 1;
        } else if (rc == USB_BOT_XFER_SHORT &&
                   cmd->dir == USB_BOT_DIR_IN &&
                   data_actual == USB_BOT_CSW_LEN) {
            /*
             * Linux transport.c quirk: some devices skip the data stage on error
             * and immediately transmit the 13-byte CSW on the Bulk-IN pipe.
             */
            const uint8_t *p = (const uint8_t *)cmd->data;
            if (read_le32(p) == USB_BOT_CSW_SIG) {
                memcpy(&csw, p, USB_BOT_CSW_LEN);
                csw_actual = USB_BOT_CSW_LEN;
                data_actual = 0;
                transport_resid = cmd->data_len;
                skipped_data = 1;
            }
        }
    }

    /* ---- Phase 3: Receive CSW ---- */
    if (!skipped_data) {
        memset(&csw, 0, sizeof(csw));
        csw_actual = 0;
        rc = dev->ops.bulk_in(dev->ctx, &csw, USB_BOT_CSW_LEN, &csw_actual);

        /* Spurious ZLP before CSW quirk (Linux transport.c) */
        if (rc == USB_BOT_XFER_SHORT && csw_actual == 0) {
            csw_actual = 0;
            rc = dev->ops.bulk_in(dev->ctx, &csw, USB_BOT_CSW_LEN, &csw_actual);
        }

        /* BOT 1.0 Figure 2: if CSW stalls, clear Bulk-IN HALT and retry ONCE */
        if (rc == USB_BOT_XFER_STALLED) {
            dev->stats_stalls++;
            if (dev->ops.clear_halt) {
                (void)dev->ops.clear_halt(dev->ctx, 1);
            }
            csw_actual = 0;
            rc = dev->ops.bulk_in(dev->ctx, &csw, USB_BOT_CSW_LEN, &csw_actual);
        }

        if ((rc != USB_BOT_XFER_OK && rc != USB_BOT_XFER_SHORT) ||
            csw_actual != USB_BOT_CSW_LEN) {
            usb_bot_reset_recovery(dev);
            if (res) {
                res->status = USB_BOT_ERR_TRANSPORT;
                res->transferred = data_actual;
                res->residue = transport_resid;
            }
            return USB_BOT_ERR_TRANSPORT;
        }
    }

    /* ---- Validate CSW signature, tag, and status ---- */
    if (csw.signature != USB_BOT_CSW_SIG) {
        /* Reject invalid CSW signature and perform BOT reset recovery */
        usb_bot_reset_recovery(dev);
        if (res) {
            res->status = USB_BOT_ERR_TRANSPORT;
            res->transferred = data_actual;
            res->residue = transport_resid;
        }
        return USB_BOT_ERR_TRANSPORT;
    }

    if (csw.tag != tag || csw.status > USB_BOT_CSW_PHASE_ERROR) {
        usb_bot_reset_recovery(dev);
        if (res) {
            res->status = USB_BOT_ERR_TRANSPORT;
            res->csw_status = csw.status;
            res->transferred = data_actual;
            res->residue = transport_resid;
        }
        return USB_BOT_ERR_TRANSPORT;
    }

    /* ---- Compute effective residue (modelled on Linux transport.c) ---- */
    csw_resid = csw.residue;
    if (csw_resid && !(dev->flags & USB_BOT_FLAG_IGNORE_RESIDUE)) {
        if (csw.status == USB_BOT_CSW_OK && transport_resid == 0 &&
            ((cmd->cdb[0] == SCSI_OP_INQUIRY && cmd->data_len == 36u) ||
             (cmd->cdb[0] == SCSI_OP_READ_CAPACITY_10 && cmd->data_len == 8u))) {
            /* Heuristic: device sends bogus non-zero residue after full response */
            dev->flags |= USB_BOT_FLAG_IGNORE_RESIDUE;
            csw_resid = 0;
        } else {
            if (csw_resid > cmd->data_len) {
                csw_resid = cmd->data_len;
            }
            if (csw_resid > transport_resid) {
                transport_resid = csw_resid;
            }
        }
    }

    if (res) {
        res->csw_status = csw.status;
        res->residue = transport_resid;
        res->transferred = (cmd->data_len >= transport_resid)
                           ? (cmd->data_len - transport_resid) : 0;
    }

    if (csw.status == USB_BOT_CSW_OK) {
        if (fake_babble_sense) {
            static const uint8_t invalid_cdb_sense[18] = {
                0x70, 0x00, SCSI_SENSE_ILLEGAL_REQUEST, 0, 0, 0, 0,
                0x0A, 0, 0, 0, 0, 0x24, 0x00, 0, 0, 0, 0
            };
            if (res) {
                parse_sense_bytes(res, invalid_cdb_sense, sizeof(invalid_cdb_sense));
                res->status = USB_BOT_CMD_FAILED;
            }
            return USB_BOT_CMD_FAILED;
        }
        if (res) res->status = USB_BOT_OK;
        return USB_BOT_OK;
    }

    if (csw.status == USB_BOT_CSW_FAIL) {
        if (res) res->status = USB_BOT_CMD_FAILED;
        return USB_BOT_CMD_FAILED;
    }

    /* csw.status == USB_BOT_CSW_PHASE_ERROR (2): BOT spec mandates reset recovery */
    usb_bot_reset_recovery(dev);
    if (res) res->status = USB_BOT_PHASE_ERROR;
    return USB_BOT_PHASE_ERROR;
}

/* ---- Auto-sense + retry wrapper ---------------------------------------- */

static int is_retryable_sense(uint8_t key, uint8_t asc, uint8_t ascq) {
    if (key == SCSI_SENSE_UNIT_ATTENTION) {
        /* Do not silently swallow media-changed attention; surface it to the OS. */
        if (asc == SCSI_ASC_MEDIUM_CHANGED) {
            return 0;
        }
        return 1; /* Power-on reset or bus reset attention */
    }
    if (key == SCSI_SENSE_RECOVERED_ERROR || key == SCSI_SENSE_NONE) {
        return 1;
    }
    if (key == SCSI_SENSE_NOT_READY && asc == SCSI_ASC_NOT_READY &&
        ascq == SCSI_ASCQ_BECOMING_READY) {
        return 1;
    }
    if (key == SCSI_SENSE_ABORTED_COMMAND) {
        return 1;
    }
    return 0;
}

int usb_bot_request_sense(usb_bot_dev_t *dev, uint8_t lun,
                          uint8_t sense[18], usb_bot_result_t *res) {
    usb_bot_cmd_t cmd;
    usb_bot_result_t local;
    int rc;

    if (!dev || !sense) return USB_BOT_ERR_PARAM;

    memset(sense, 0, 18);
    memset(&cmd, 0, sizeof(cmd));
    cmd.lun = lun;
    cmd.cdb_len = 6;
    cmd.dir = USB_BOT_DIR_IN;
    cmd.cdb[0] = SCSI_OP_REQUEST_SENSE;
    cmd.cdb[4] = 18;
    cmd.data = sense;
    cmd.data_len = 18;

    dev->stats_sense++;
    rc = usb_bot_transport(dev, &cmd, &local);
    if (rc == USB_BOT_OK) {
        parse_sense_bytes(&local, sense, local.transferred ? local.transferred : 18u);
    }
    if (res) *res = local;
    return rc;
}

int usb_bot_exec_scsi(usb_bot_dev_t *dev, const usb_bot_cmd_t *cmd,
                      usb_bot_result_t *res, int max_retries) {
    usb_bot_result_t cur;
    int attempt;

    if (!dev || !cmd) return USB_BOT_ERR_PARAM;
    if (max_retries < 0) max_retries = 0;

    for (attempt = 0; attempt <= max_retries; attempt++) {
        int rc = usb_bot_transport(dev, cmd, &cur);

        if (rc == USB_BOT_OK) {
            if (res) *res = cur;
            return USB_BOT_OK;
        }

        if (rc == USB_BOT_CMD_FAILED) {
            /* Auto-issue REQUEST SENSE unless this command was itself REQUEST SENSE
             * or the transport already supplied synthetic sense (babble). */
            if (cmd->cdb[0] != SCSI_OP_REQUEST_SENSE && !cur.sense_valid) {
                uint8_t sbuf[18];
                usb_bot_result_t sres;
                int src = usb_bot_request_sense(dev, cmd->lun, sbuf, &sres);
                if (src == USB_BOT_OK) {
                    parse_sense_bytes(&cur, sbuf, sres.transferred ? sres.transferred : 18u);
                } else {
                    /* Auto-sense failed at transport layer; reset already ran */
                    cur.status = USB_BOT_ERR_TRANSPORT;
                    if (attempt < max_retries) {
                        continue;
                    }
                    if (res) *res = cur;
                    return USB_BOT_ERR_TRANSPORT;
                }
            }

            if (cur.sense_valid &&
                !(cur.sense_key == SCSI_SENSE_UNIT_ATTENTION &&
                  cmd->cdb_len > 0 && cmd->cdb[0] == SCSI_OP_WRITE_10) &&
                is_retryable_sense(cur.sense_key, cur.asc, cur.ascq) &&
                attempt < max_retries) {
                if (cur.sense_key == SCSI_SENSE_NOT_READY && dev->reset_delay_ms > 0) {
                    osal_mdelay(dev->reset_delay_ms);
                }
                continue;
            }

            if (res) *res = cur;
            return USB_BOT_CMD_FAILED;
        }

        /* USB_BOT_PHASE_ERROR or USB_BOT_ERR_TRANSPORT:
         * usb_bot_transport() already executed BOT reset recovery. Retry if allowed. */
        if (attempt < max_retries) {
            continue;
        }

        if (res) *res = cur;
        return rc;
    }

    if (res) *res = cur;
    return cur.status;
}

/* ---- Standard SCSI command wrappers ------------------------------------ */

static void copy_scsi_str(char *dst, const uint8_t *src, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        uint8_t c = src[i];
        dst[i] = (c >= 0x20u && c <= 0x7Eu) ? (char)c : ' ';
    }
    dst[n] = '\0';
}

int usb_bot_inquiry(usb_bot_dev_t *dev, uint8_t lun,
                    usb_bot_inquiry_t *out, usb_bot_result_t *res) {
    usb_bot_cmd_t cmd;
    usb_bot_result_t local;
    uint8_t buf[36];
    int rc;

    if (!dev || !out) return USB_BOT_ERR_PARAM;

    memset(buf, 0, sizeof(buf));
    memset(out, 0, sizeof(*out));
    memset(&cmd, 0, sizeof(cmd));
    cmd.lun = lun;
    cmd.cdb_len = 6;
    cmd.dir = USB_BOT_DIR_IN;
    cmd.cdb[0] = SCSI_OP_INQUIRY;
    cmd.cdb[4] = sizeof(buf);
    cmd.data = buf;
    cmd.data_len = sizeof(buf);

    rc = usb_bot_exec_scsi(dev, &cmd, &local, 2);
    if (rc == USB_BOT_OK) {
        memcpy(out->raw, buf, sizeof(buf));
        out->periph_type = buf[0] & 0x1Fu;
        out->removable = (buf[1] & 0x80u) ? 1u : 0u;
        out->version = buf[2];
        copy_scsi_str(out->vendor, &buf[8], 8);
        copy_scsi_str(out->product, &buf[16], 16);
        copy_scsi_str(out->rev, &buf[32], 4);
    }
    if (res) *res = local;
    return rc;
}

int usb_bot_test_unit_ready(usb_bot_dev_t *dev, uint8_t lun,
                            usb_bot_result_t *res) {
    usb_bot_cmd_t cmd;
    if (!dev) return USB_BOT_ERR_PARAM;

    memset(&cmd, 0, sizeof(cmd));
    cmd.lun = lun;
    cmd.cdb_len = 6;
    cmd.dir = USB_BOT_DIR_NONE;
    cmd.cdb[0] = SCSI_OP_TEST_UNIT_READY;
    return usb_bot_exec_scsi(dev, &cmd, res, 3);
}

int usb_bot_read_capacity10(usb_bot_dev_t *dev, uint8_t lun,
                            uint32_t *out_last_lba, uint32_t *out_block_size,
                            usb_bot_result_t *res) {
    usb_bot_cmd_t cmd;
    usb_bot_result_t local;
    uint8_t buf[8];
    int rc;

    if (!dev) return USB_BOT_ERR_PARAM;

    memset(buf, 0, sizeof(buf));
    memset(&cmd, 0, sizeof(cmd));
    cmd.lun = lun;
    cmd.cdb_len = 10;
    cmd.dir = USB_BOT_DIR_IN;
    cmd.cdb[0] = SCSI_OP_READ_CAPACITY_10;
    cmd.data = buf;
    cmd.data_len = sizeof(buf);

    rc = usb_bot_exec_scsi(dev, &cmd, &local, 2);
    if (rc == USB_BOT_OK) {
        uint32_t last_lba = read_be32(&buf[0]);
        uint32_t blk_size = read_be32(&buf[4]);
        if (out_last_lba) *out_last_lba = last_lba;
        if (out_block_size) *out_block_size = blk_size;
    }
    if (res) *res = local;
    return rc;
}

static int bot_rw10(usb_bot_dev_t *dev, uint8_t lun, int is_write,
                    uint32_t lba, uint32_t num_blocks, uint32_t block_size,
                    void *buf, usb_bot_result_t *res) {
    uint8_t *p = (uint8_t *)buf;
    uint32_t max_blocks;
    uint32_t total_xferred = 0;
    usb_bot_result_t local;

    if (!dev || !buf || block_size == 0 || num_blocks == 0) {
        return USB_BOT_ERR_PARAM;
    }

    max_blocks = dev->max_xfer_bytes / block_size;
    if (max_blocks == 0) max_blocks = 1;
    if (max_blocks > 0xFFFFu) max_blocks = 0xFFFFu;

    memset(&local, 0, sizeof(local));

    while (num_blocks > 0) {
        uint32_t chunk = (num_blocks > max_blocks) ? max_blocks : num_blocks;
        usb_bot_cmd_t cmd;
        int rc;

        memset(&cmd, 0, sizeof(cmd));
        cmd.lun = lun;
        cmd.cdb_len = 10;
        cmd.dir = is_write ? USB_BOT_DIR_OUT : USB_BOT_DIR_IN;
        cmd.cdb[0] = is_write ? SCSI_OP_WRITE_10 : SCSI_OP_READ_10;
        write_be32(&cmd.cdb[2], lba);
        write_be16(&cmd.cdb[7], (uint16_t)chunk);
        cmd.data = p;
        cmd.data_len = chunk * block_size;

        rc = usb_bot_exec_scsi(dev, &cmd, &local, 2);
        total_xferred += local.transferred;
        if (rc != USB_BOT_OK) {
            local.transferred = total_xferred;
            if (res) *res = local;
            return rc;
        }
        /* If device returned partial data (residue > 0), stop and report it */
        if (local.residue > 0) {
            local.transferred = total_xferred;
            if (res) *res = local;
            return USB_BOT_OK;
        }

        lba += chunk;
        num_blocks -= chunk;
        p += chunk * block_size;
    }

    local.status = USB_BOT_OK;
    local.transferred = total_xferred;
    local.residue = 0;
    if (res) *res = local;
    return USB_BOT_OK;
}

int usb_bot_read10(usb_bot_dev_t *dev, uint8_t lun,
                   uint32_t lba, uint32_t num_blocks, uint32_t block_size,
                   void *buf, usb_bot_result_t *res) {
    return bot_rw10(dev, lun, 0, lba, num_blocks, block_size, buf, res);
}

int usb_bot_write10(usb_bot_dev_t *dev, uint8_t lun,
                    uint32_t lba, uint32_t num_blocks, uint32_t block_size,
                    const void *buf, usb_bot_result_t *res) {
    return bot_rw10(dev, lun, 1, lba, num_blocks, block_size, (void *)buf, res);
}

int usb_bot_mode_sense6(usb_bot_dev_t *dev, uint8_t lun, uint8_t page_code,
                        void *buf, uint8_t len, int *out_write_protect,
                        usb_bot_result_t *res) {
    usb_bot_cmd_t cmd;
    usb_bot_result_t local;
    uint8_t scratch[192];
    uint8_t *dst = buf ? (uint8_t *)buf : scratch;
    uint8_t req_len = len;
    int rc;

    if (!dev) return USB_BOT_ERR_PARAM;
    if (req_len == 0) req_len = 4;
    if (!buf && req_len > sizeof(scratch)) req_len = sizeof(scratch);

    memset(dst, 0, req_len);
    memset(&cmd, 0, sizeof(cmd));
    cmd.lun = lun;
    cmd.cdb_len = 6;
    cmd.dir = USB_BOT_DIR_IN;
    cmd.cdb[0] = SCSI_OP_MODE_SENSE_6;
    cmd.cdb[2] = page_code & 0x3Fu;
    cmd.cdb[4] = req_len;
    cmd.data = dst;
    cmd.data_len = req_len;

    rc = usb_bot_exec_scsi(dev, &cmd, &local, 1);
    if (rc == USB_BOT_OK && out_write_protect) {
        /* Mode Parameter Header(6): byte 2 bit 7 is WP (Write Protect) */
        *out_write_protect = (req_len >= 3 && (dst[2] & 0x80u)) ? 1 : 0;
    }
    if (res) *res = local;
    return rc;
}

int usb_bot_prevent_allow(usb_bot_dev_t *dev, uint8_t lun, int prevent,
                          usb_bot_result_t *res) {
    usb_bot_cmd_t cmd;
    if (!dev) return USB_BOT_ERR_PARAM;

    memset(&cmd, 0, sizeof(cmd));
    cmd.lun = lun;
    cmd.cdb_len = 6;
    cmd.dir = USB_BOT_DIR_NONE;
    cmd.cdb[0] = SCSI_OP_PREVENT_ALLOW;
    cmd.cdb[4] = prevent ? 1u : 0u;
    return usb_bot_exec_scsi(dev, &cmd, res, 1);
}

/* ---- High-level LUN probe ---------------------------------------------- */

int usb_bot_probe_lun(usb_bot_dev_t *dev, uint8_t lun,
                      usb_bot_lun_info_t *info) {
    usb_bot_result_t res;
    uint8_t ms_buf[8];
    int wp = 0;
    int rc;

    if (!dev || !info) return USB_BOT_ERR_PARAM;

    memset(info, 0, sizeof(*info));
    info->lun = lun;
    info->block_size = 512u;

    /* 1. INQUIRY */
    rc = usb_bot_inquiry(dev, lun, &info->inq, &res);
    if (rc != USB_BOT_OK) {
        return rc;
    }
    info->present = 1;
    info->periph_type = info->inq.periph_type;
    info->removable = info->inq.removable;

    /* Only direct-access block devices (0x00) and RBC (0x0E) are disks */
    if (info->periph_type != 0x00u && info->periph_type != 0x0Eu) {
        return USB_BOT_OK;
    }

    /* 2. TEST UNIT READY (absorbs initial UNIT ATTENTION / spin-up) */
    rc = usb_bot_test_unit_ready(dev, lun, &res);
    if (rc != USB_BOT_OK) {
        /* Empty card reader slot is normal: present=1, media_ready=0 */
        return USB_BOT_OK;
    }

    /* 3. READ CAPACITY (10) */
    rc = usb_bot_read_capacity10(dev, lun, &info->last_lba, &info->block_size, &res);
    if (rc != USB_BOT_OK || info->block_size == 0) {
        return USB_BOT_OK;
    }
    info->total_sectors = (info->last_lba == 0xFFFFFFFFu)
                          ? 0xFFFFFFFFu : (info->last_lba + 1u);
    info->media_ready = 1;

    /* 4. MODE SENSE (6) page 0x3F for write-protect status (optional on flash sticks) */
    if (usb_bot_mode_sense6(dev, lun, 0x3Fu, ms_buf, sizeof(ms_buf), &wp, &res) == USB_BOT_OK) {
        info->write_protect = (uint8_t)(wp ? 1u : 0u);
    }

    return USB_BOT_OK;
}

/* ---- MBR / Superfloppy FAT partition table parser ---------------------- */

static int is_power_of_two_u8(uint8_t v) {
    return v != 0 && (v & (uint8_t)(v - 1u)) == 0;
}

static int looks_like_fat_vbr(const uint8_t s[512]) {
    uint16_t bps;
    uint8_t spc, nfats;

    if (s[510] != 0x55u || s[511] != 0xAAu) return 0;
    if (s[0] != 0xEBu && s[0] != 0xE9u) return 0;

    bps = read_le16(&s[11]);
    spc = s[13];
    nfats = s[16];
    if (bps != 512u || !is_power_of_two_u8(spc) || nfats < 1u || nfats > 2u) {
        return 0;
    }
    if (memcmp(&s[54], "FAT", 3) == 0 || memcmp(&s[82], "FAT32", 5) == 0) {
        return 1;
    }
    return 0;
}

static int is_fat_part_type(uint8_t t) {
    return (t == 0x01u || t == 0x04u || t == 0x06u ||
            t == 0x0Bu || t == 0x0Cu || t == 0x0Eu);
}

int usb_bot_parse_partitions(const uint8_t sector0[512],
                             uint32_t total_sectors,
                             usb_bot_partition_t out_parts[USB_BOT_MAX_PARTITIONS]) {
    int count = 0;
    int i;

    if (!sector0 || !out_parts || total_sectors == 0) return 0;
    memset(out_parts, 0, sizeof(usb_bot_partition_t) * USB_BOT_MAX_PARTITIONS);

    /* Case 1: Superfloppy (FAT12/16/32 VBR directly at LBA 0) */
    if (looks_like_fat_vbr(sector0)) {
        out_parts[0].start_lba = 0;
        out_parts[0].sector_count = total_sectors;
        out_parts[0].part_type = (memcmp(&sector0[82], "FAT32", 5) == 0) ? 0x0Cu : 0x06u;
        out_parts[0].bootable = 0;
        out_parts[0].is_superfloppy = 1;
        return 1;
    }

    /* Case 2: Standard MBR partition table (offsets 0x1BE..0x1FD) */
    if (sector0[510] == 0x55u && sector0[511] == 0xAAu) {
        int valid_mbr = 1;
        for (i = 0; i < 4; i++) {
            const uint8_t *e = &sector0[0x1BE + i * 16];
            uint8_t status = e[0];
            if (status != 0x00u && status != 0x80u) {
                valid_mbr = 0;
                break;
            }
        }
        if (valid_mbr) {
            /* First pass: prefer FAT partitions, then accept any non-extended partition */
            for (i = 0; i < 4 && count < USB_BOT_MAX_PARTITIONS; i++) {
                const uint8_t *e = &sector0[0x1BE + i * 16];
                uint8_t ptype = e[4];
                uint32_t start = read_le32(&e[8]);
                uint32_t length = read_le32(&e[12]);

                if (ptype == 0 || ptype == 0x05u || ptype == 0x0Fu || ptype == 0xEEu) {
                    continue;
                }
                if (start == 0 || length == 0) continue;
                if (start >= total_sectors) continue;
                if (length > total_sectors - start) {
                    length = total_sectors - start;
                }
                if (!is_fat_part_type(ptype)) {
                    continue;
                }
                out_parts[count].start_lba = start;
                out_parts[count].sector_count = length;
                out_parts[count].part_type = ptype;
                out_parts[count].bootable = (e[0] == 0x80u) ? 1u : 0u;
                out_parts[count].is_superfloppy = 0;
                count++;
            }
        }
    }

    return count;
}
