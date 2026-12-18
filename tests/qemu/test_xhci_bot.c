/*
 * test_xhci_bot.c - Integration test wiring common/hwcore/usb_bot.c directly
 * to common/hwcore/xhci_core.c against QEMU qemu-xhci:
 *   1. Root SuperSpeed (port 5) and behind-hub FullSpeed (port 1.1) usb-storage
 *   2. usb_bot_probe_lun (INQUIRY, TUR, READ CAPACITY, MODE SENSE)
 *   3. MBR + FAT partition read & usb_bot_parse_partitions verification
 *   4. Multi-sector WRITE(10) + READ(10) round-trip
 *   5. BOT illegal-CDB failure + sense + usb_bot_reset_recovery recovery
 *   6. Multi-TD xhci_cancel_td regression test on idle Interrupt IN endpoint
 */
#include "libk.h"
#include "xhci_core.h"
#include "usb_bot.h"

typedef struct bot_xhci_ctx {
    xhci_ctrl_t *hc;
    uint8_t      slot_id;
    uint8_t      in_dci;
    uint8_t      out_dci;
    uint8_t      in_ep;
    uint8_t      out_ep;
} bot_xhci_ctx_t;

typedef struct cancel_cb_state {
    volatile int count;
    uint8_t      comp_code;
} cancel_cb_state_t;

static xhci_ctrl_t g_hc;

static int map_xhci_xfer_rc(int rc, uint8_t cc, uint32_t actual, uint32_t requested) {
    if (rc == XHCI_ERR_STALL || cc == XHCI_COMP_STALL) {
        return USB_BOT_XFER_STALLED;
    }
    if (cc == XHCI_COMP_BABBLE) {
        return USB_BOT_XFER_OVERFLOW;
    }
    if (rc == XHCI_OK) {
        return (requested > 0u && actual < requested) ? USB_BOT_XFER_SHORT : USB_BOT_XFER_OK;
    }
    return USB_BOT_XFER_ERROR;
}

static int ops_bulk_out(void *ctx, const void *buf, uint32_t len, uint32_t *actual) {
    bot_xhci_ctx_t *c = (bot_xhci_ctx_t *)ctx;
    uint32_t got = 0;
    uint8_t cc = 0;
    int rc = xhci_bulk_int_xfer_sync(c->hc, c->slot_id, c->out_dci,
                                     (void *)buf, len, 0, &got, &cc, 3000u);
    if (actual) *actual = got;
    return map_xhci_xfer_rc(rc, cc, got, len);
}

static int ops_bulk_in(void *ctx, void *buf, uint32_t len, uint32_t *actual) {
    bot_xhci_ctx_t *c = (bot_xhci_ctx_t *)ctx;
    uint32_t got = 0;
    uint8_t cc = 0;
    int rc = xhci_bulk_int_xfer_sync(c->hc, c->slot_id, c->in_dci,
                                     buf, len, 1, &got, &cc, 3000u);
    if (actual) *actual = got;
    return map_xhci_xfer_rc(rc, cc, got, len);
}

static int ops_control(void *ctx, uint8_t req_type, uint8_t req,
                       uint16_t value, uint16_t index,
                       void *data, uint16_t len, uint32_t *actual) {
    bot_xhci_ctx_t *c = (bot_xhci_ctx_t *)ctx;
    uint32_t got = 0;
    uint8_t cc = 0;
    int rc = xhci_control_xfer_sync(c->hc, c->slot_id, req_type, req,
                                    value, index, data, len, &got, &cc, 1500u);
    if (actual) *actual = got;
    return map_xhci_xfer_rc(rc, cc, got, len);
}

static int ops_clear_halt(void *ctx, int is_bulk_in) {
    bot_xhci_ctx_t *c = (bot_xhci_ctx_t *)ctx;
    uint8_t dci = is_bulk_in ? c->in_dci : c->out_dci;
    uint8_t ep  = is_bulk_in ? c->in_ep  : c->out_ep;
    int rc;

    rc = xhci_reset_endpoint(c->hc, c->slot_id, dci);
    if (rc != XHCI_OK) return -1;
    rc = xhci_control_xfer_sync(c->hc, c->slot_id, 0x02u, USB_REQ_CLEAR_FEATURE,
                                0u, ep, NULL, 0u, NULL, NULL, 1000u);
    return (rc == XHCI_OK) ? 0 : -1;
}

static int parse_bot_iface_and_eps(const xhci_device_t *dev,
                                   uint8_t *iface_num, uint8_t *subclass,
                                   xhci_ep_config_t *eps, int max_eps) {
    uint32_t off = 0;
    int in_bot = 0;
    int n = 0;

    if (!dev->cfg_desc) return 0;
    while (off + 2u <= dev->cfg_desc_len) {
        uint8_t blen = dev->cfg_desc[off];
        uint8_t btype = dev->cfg_desc[off + 1u];
        if (blen < 2u || off + blen > dev->cfg_desc_len) break;

        if (btype == USB_DT_INTERFACE && blen >= sizeof(usb_iface_desc_t)) {
            const usb_iface_desc_t *id = (const usb_iface_desc_t *)&dev->cfg_desc[off];
            if (id->bInterfaceClass == USB_CLASS_MASS_STORAGE &&
                id->bInterfaceProtocol == USB_PR_BULK) {
                *iface_num = id->bInterfaceNumber;
                *subclass  = id->bInterfaceSubClass;
                in_bot = 1;
            } else {
                in_bot = 0;
            }
        } else if (in_bot && btype == USB_DT_ENDPOINT && blen >= sizeof(usb_ep_desc_t) && n < max_eps) {
            const usb_ep_desc_t *ed = (const usb_ep_desc_t *)&dev->cfg_desc[off];
            memset(&eps[n], 0, sizeof(eps[n]));
            eps[n].ep_addr    = ed->bEndpointAddress;
            eps[n].attributes = ed->bmAttributes;
            eps[n].max_packet = ed->wMaxPacketSize;
            eps[n].interval   = ed->bInterval;
            /* Check immediately following SuperSpeed Endpoint Companion descriptor */
            if (off + blen + 6u <= dev->cfg_desc_len &&
                dev->cfg_desc[off + blen] >= 6u &&
                dev->cfg_desc[off + blen + 1u] == USB_DT_SS_EP_COMP) {
                eps[n].ss_max_burst     = dev->cfg_desc[off + blen + 2u];
                eps[n].ss_mult          = dev->cfg_desc[off + blen + 3u];
                eps[n].ss_bytes_per_int = (uint16_t)dev->cfg_desc[off + blen + 4u] |
                                          ((uint16_t)dev->cfg_desc[off + blen + 5u] << 8);
            }
            n++;
        }
        off += blen;
    }
    return n;
}

static void run_bot_drive_test(xhci_ctrl_t *hc, xhci_device_t *dev, uint8_t tag_seed, const char *label) {
    xhci_ep_config_t eps[4];
    uint8_t iface_num = 0, subclass = USB_SC_SCSI;
    int neps, i, rc;
    bot_xhci_ctx_t ctx;
    usb_bot_ops_t ops;
    usb_bot_dev_t bot;
    usb_bot_lun_info_t info;
    usb_bot_result_t res;
    usb_bot_partition_t parts[USB_BOT_MAX_PARTITIONS];
    int nparts;
    uint8_t *sec0;
    uint8_t *wbuf;
    uint8_t *rbuf;

    rc = xhci_control_xfer_sync(hc, dev->slot_id, 0x00u, USB_REQ_SET_CONFIG,
                                1u, 0u, NULL, 0u, NULL, NULL, 1000u);
    TEST_ASSERT(rc == XHCI_OK, "%s: SET_CONFIG failed (%d)", label, rc);

    neps = parse_bot_iface_and_eps(dev, &iface_num, &subclass, eps, 4);
    TEST_ASSERT(neps >= 2, "%s: expected >=2 endpoints, got %d", label, neps);

    rc = xhci_configure_endpoints(hc, dev->slot_id, eps, (uint32_t)neps, 0u);
    TEST_ASSERT(rc == XHCI_OK, "%s: configure_endpoints failed (%d)", label, rc);

    memset(&ctx, 0, sizeof(ctx));
    ctx.hc = hc;
    ctx.slot_id = dev->slot_id;
    for (i = 0; i < neps; i++) {
        if ((eps[i].attributes & 3u) == USB_EP_XFER_BULK) {
            if (eps[i].ep_addr & 0x80u) {
                ctx.in_ep  = eps[i].ep_addr;
                ctx.in_dci = xhci_ep_addr_to_dci(eps[i].ep_addr);
            } else {
                ctx.out_ep  = eps[i].ep_addr;
                ctx.out_dci = xhci_ep_addr_to_dci(eps[i].ep_addr);
            }
        }
    }
    TEST_ASSERT(ctx.in_dci >= 2u && ctx.out_dci >= 2u, "%s: bulk endpoints missing", label);

    ops.bulk_out   = ops_bulk_out;
    ops.bulk_in    = ops_bulk_in;
    ops.control    = ops_control;
    ops.clear_halt = ops_clear_halt;

    usb_bot_init(&bot, &ops, &ctx, iface_num, subclass);
    bot.reset_delay_ms = 10u;

    /* 1) Probe LUN 0 (INQUIRY + TUR + READ CAPACITY + MODE SENSE) */
    rc = usb_bot_probe_lun(&bot, 0u, &info);
    TEST_ASSERT(rc == USB_BOT_OK && info.present && info.media_ready,
                "%s: usb_bot_probe_lun failed rc=%d present=%u ready=%u",
                label, rc, info.present, info.media_ready);
    TEST_ASSERT(info.block_size == 512u && info.total_sectors == 8192u,
                "%s: unexpected geometry %u sectors x %u B",
                label, info.total_sectors, info.block_size);

    /* 2) Read MBR at LBA 0 and verify FAT partition parsing */
    sec0 = (uint8_t *)dma_alloc(512u, 64u);
    wbuf = (uint8_t *)dma_alloc(4096u, 4096u);
    rbuf = (uint8_t *)dma_alloc(4096u, 4096u);
    TEST_ASSERT(sec0 && wbuf && rbuf, "%s: dma_alloc failed", label);

    rc = usb_bot_read10(&bot, 0u, 0u, 1u, info.block_size, sec0, &res);
    TEST_ASSERT(rc == USB_BOT_OK && res.status == USB_BOT_OK && res.transferred == 512u,
                "%s: read LBA 0 failed rc=%d xfer=%u", label, rc, res.transferred);
    TEST_ASSERT(sec0[510] == 0x55u && sec0[511] == 0xAAu, "%s: bad MBR sig", label);

    nparts = usb_bot_parse_partitions(sec0, info.total_sectors, parts);
    TEST_ASSERT(nparts == 1 && parts[0].start_lba == 2048u &&
                parts[0].sector_count == 6144u && parts[0].part_type == 0x0Cu &&
                !parts[0].is_superfloppy,
                "%s: MBR partition mismatch n=%d start=%u count=%u type=0x%02x",
                label, nparts, parts[0].start_lba, parts[0].sector_count, parts[0].part_type);

    /* 3) 8-sector (4KB) WRITE(10) + READ(10) round-trip at scratch LBA 64 */
    for (i = 0; i < 4096; i++) {
        wbuf[i] = (uint8_t)(tag_seed ^ ((uint32_t)i * 29u) ^ ((uint32_t)i >> 7));
    }
    rc = usb_bot_write10(&bot, 0u, 64u, 8u, info.block_size, wbuf, &res);
    TEST_ASSERT(rc == USB_BOT_OK && res.transferred == 4096u,
                "%s: WRITE(10) failed rc=%d xfer=%u", label, rc, res.transferred);

    memset(rbuf, 0, 4096u);
    rc = usb_bot_read10(&bot, 0u, 64u, 8u, info.block_size, rbuf, &res);
    TEST_ASSERT(rc == USB_BOT_OK && res.transferred == 4096u,
                "%s: READ(10) back failed rc=%d xfer=%u", label, rc, res.transferred);
    TEST_ASSERT(memcmp(wbuf, rbuf, 4096u) == 0, "%s: R/W pattern mismatch", label);

    /* 4) Error handling & BOT reset recovery */
    {
        usb_bot_cmd_t bad_cmd;
        uint8_t *scratch = (uint8_t *)dma_alloc(64u, 64u);
        memset(&bad_cmd, 0, sizeof(bad_cmd));
        bad_cmd.lun     = 0u;
        bad_cmd.cdb_len = 10u;
        bad_cmd.dir     = USB_BOT_DIR_IN;
        bad_cmd.cdb[0]  = 0xFFu;
        bad_cmd.data    = scratch;
        bad_cmd.data_len = 32u;

        rc = usb_bot_exec_scsi(&bot, &bad_cmd, &res, 1);
        TEST_ASSERT(rc == USB_BOT_CMD_FAILED && res.sense_valid && res.sense_key == SCSI_SENSE_ILLEGAL_REQUEST,
                    "%s: expected ILLEGAL_REQUEST rc=%d valid=%u sk=0x%02x",
                    label, rc, res.sense_valid, res.sense_key);

        rc = usb_bot_reset_recovery(&bot);
        TEST_ASSERT(rc == USB_BOT_OK, "%s: usb_bot_reset_recovery failed (%d)", label, rc);

        memset(rbuf, 0, 4096u);
        rc = usb_bot_read10(&bot, 0u, 64u, 8u, info.block_size, rbuf, &res);
        TEST_ASSERT(rc == USB_BOT_OK && memcmp(wbuf, rbuf, 4096u) == 0,
                    "%s: post-reset READ(10) failed rc=%d", label, rc);
    }

    kprintf("  [OK] %s (slot=%u %s, %ux%u B, part@%u+%u FAT32, R/W+recovery=ok)\n",
            label, dev->slot_id, xhci_speed_name(dev->speed),
            info.total_sectors, info.block_size, parts[0].start_lba, parts[0].sector_count);
}

static void cancel_cb(void *ctx, uint8_t comp_code, uint32_t actual_len) {
    cancel_cb_state_t *st = (cancel_cb_state_t *)ctx;
    (void)actual_len;
    st->comp_code = comp_code;
    st->count++;
}

static void run_multi_td_cancel_test(xhci_ctrl_t *hc, xhci_device_t *kbd_dev) {
    xhci_ep_config_t eps[4];
    uint32_t off = 0;
    int neps = 0, i, rc;
    uint8_t int_dci = 0;
    uint8_t *buf1, *buf2, *buf3;
    xhci_td_t *td1 = NULL, *td2 = NULL, *td3 = NULL;
    cancel_cb_state_t st1 = {0, 0}, st2 = {0, 0}, st3 = {0, 0};

    rc = xhci_control_xfer_sync(hc, kbd_dev->slot_id, 0x00u, USB_REQ_SET_CONFIG,
                                1u, 0u, NULL, 0u, NULL, NULL, 1000u);
    TEST_ASSERT(rc == XHCI_OK, "kbd SET_CONFIG failed (%d)", rc);

    while (kbd_dev->cfg_desc && off + 2u <= kbd_dev->cfg_desc_len && neps < 4) {
        uint8_t blen = kbd_dev->cfg_desc[off];
        uint8_t btype = kbd_dev->cfg_desc[off + 1u];
        if (blen < 2u || off + blen > kbd_dev->cfg_desc_len) break;
        if (btype == USB_DT_ENDPOINT && blen >= sizeof(usb_ep_desc_t)) {
            const usb_ep_desc_t *ed = (const usb_ep_desc_t *)&kbd_dev->cfg_desc[off];
            memset(&eps[neps], 0, sizeof(eps[neps]));
            eps[neps].ep_addr    = ed->bEndpointAddress;
            eps[neps].attributes = ed->bmAttributes;
            eps[neps].max_packet = ed->wMaxPacketSize;
            eps[neps].interval   = ed->bInterval;
            neps++;
        }
        off += blen;
    }
    TEST_ASSERT(neps >= 1, "kbd has no endpoints");
    rc = xhci_configure_endpoints(hc, kbd_dev->slot_id, eps, (uint32_t)neps, 0u);
    TEST_ASSERT(rc == XHCI_OK, "kbd configure_endpoints failed (%d)", rc);
    for (i = 0; i < neps; i++) {
        if ((eps[i].attributes & 3u) == USB_EP_XFER_INT && (eps[i].ep_addr & 0x80u)) {
            int_dci = xhci_ep_addr_to_dci(eps[i].ep_addr);
            break;
        }
    }
    TEST_ASSERT(int_dci >= 2u, "kbd interrupt IN DCI missing");

    buf1 = (uint8_t *)dma_alloc(64u, 64u);
    buf2 = (uint8_t *)dma_alloc(64u, 64u);
    buf3 = (uint8_t *)dma_alloc(64u, 64u);
    TEST_ASSERT(buf1 && buf2 && buf3, "dma_alloc failed");

    /* Queue td1 and td2 simultaneously; cancel head td1 -> must not double-complete or drop td2 */
    rc = xhci_submit_transfer(hc, kbd_dev->slot_id, int_dci, buf1, 8u, 1, cancel_cb, &st1, &td1);
    TEST_ASSERT(rc == XHCI_OK && td1, "submit td1 failed");
    rc = xhci_submit_transfer(hc, kbd_dev->slot_id, int_dci, buf2, 8u, 1, cancel_cb, &st2, &td2);
    TEST_ASSERT(rc == XHCI_OK && td2, "submit td2 failed");
    mdelay(3);
    xhci_handle_events(hc);

    rc = xhci_cancel_td(hc, td1);
    TEST_ASSERT(rc == XHCI_OK && st1.count == 1 && st1.comp_code == XHCI_COMP_CANCELLED,
                "multi-TD cancel head td1 failed rc=%d cnt=%d cc=%u", rc, st1.count, st1.comp_code);
    TEST_ASSERT(st2.count == 0 && td2->in_use == 1u,
                "td2 unexpectedly completed when td1 cancelled (cnt=%d in_use=%u)", st2.count, td2->in_use);

    /* Re-cancelling td1 must fail gracefully without a duplicate callback */
    rc = xhci_cancel_td(hc, td1);
    TEST_ASSERT(rc == XHCI_ERR_PARAM && st1.count == 1,
                "double-cancel td1 must return ERR_PARAM and count==1 (rc=%d cnt=%d)", rc, st1.count);

    /* Queue td3 behind td2; cancel tail td3 (non-head path), then cancel td2 */
    rc = xhci_submit_transfer(hc, kbd_dev->slot_id, int_dci, buf3, 8u, 1, cancel_cb, &st3, &td3);
    TEST_ASSERT(rc == XHCI_OK && td3, "submit td3 failed");
    rc = xhci_cancel_td(hc, td3);
    TEST_ASSERT(rc == XHCI_OK && st3.count == 1 && st3.comp_code == XHCI_COMP_CANCELLED,
                "multi-TD cancel tail td3 failed rc=%d cnt=%d cc=%u", rc, st3.count, st3.comp_code);
    TEST_ASSERT(st2.count == 0 && td2->in_use == 1u, "td2 affected by td3 cancel");

    rc = xhci_cancel_td(hc, td2);
    TEST_ASSERT(rc == XHCI_OK && st2.count == 1 && st2.comp_code == XHCI_COMP_CANCELLED,
                "final cancel td2 failed rc=%d cnt=%d cc=%u", rc, st2.count, st2.comp_code);

    /* Running EP reset: live TD must be stopped + cancelled cleanly and remain reusable */
    {
        cancel_cb_state_t st_rst = {0, 0};
        xhci_td_t *td_rst = NULL;
        uint32_t act = 0;
        uint8_t cc = 0;
        rc = xhci_submit_transfer(hc, kbd_dev->slot_id, int_dci, buf1, 8u, 1, cancel_cb, &st_rst, &td_rst);
        TEST_ASSERT(rc == XHCI_OK && td_rst, "submit td_rst failed");
        rc = xhci_reset_endpoint(hc, kbd_dev->slot_id, int_dci);
        TEST_ASSERT(rc == XHCI_OK && st_rst.count == 1 && st_rst.comp_code == XHCI_COMP_CANCELLED,
                    "running EP xhci_reset_endpoint failed rc=%d cnt=%d cc=%u",
                    rc, st_rst.count, st_rst.comp_code);

        /* Sync timeout: must detach stack callback context cleanly and leave EP reusable */
        rc = xhci_bulk_int_xfer_sync(hc, kbd_dev->slot_id, int_dci, buf2, 8u, 1, &act, &cc, 10u);
        TEST_ASSERT(rc == XHCI_ERR_TIMEOUT && cc == XHCI_COMP_TIMEOUT,
                    "expected XHCI_ERR_TIMEOUT rc=%d cc=%u", rc, cc);
        TEST_ASSERT(kbd_dev->eps[int_dci - 1u].td_head == NULL,
                    "timed-out sync TD still active on ep");

        st_rst.count = 0; st_rst.comp_code = 0; td_rst = NULL;
        rc = xhci_submit_transfer(hc, kbd_dev->slot_id, int_dci, buf3, 8u, 1, cancel_cb, &st_rst, &td_rst);
        TEST_ASSERT(rc == XHCI_OK && td_rst, "post-timeout submit failed (%d)", rc);
        rc = xhci_cancel_td(hc, td_rst);
        TEST_ASSERT(rc == XHCI_OK && st_rst.count == 1, "post-timeout cancel failed (%d)", rc);
    }

    kprintf("  [OK] multi-TD cancel + running-EP reset + sync-timeout regression\n");
}

void test_main(void) {
    pci_dev_t pci;
    int rc, ss_count = 0, fs_count = 0, kbd_count = 0;
    uint8_t s;

    rc = pci_find(0xFFFFu, 0xFFFFu, 0x0C0330u, 0, &pci);
    TEST_ASSERT(rc == 0, "qemu-xhci PCI device not found");
    rc = xhci_init(&g_hc, (volatile void *)(uintptr_t)pci.bar[0], 0x10000u);
    TEST_ASSERT(rc == XHCI_OK, "xhci_init failed (%d)", rc);
    rc = xhci_start(&g_hc, 0);
    TEST_ASSERT(rc == XHCI_OK, "xhci_start failed (%d)", rc);
    rc = xhci_enumerate_all(&g_hc);
    TEST_ASSERT(rc >= 3, "xhci_enumerate_all expected >=3 devices, got %d", rc);

    for (s = 1; s <= g_hc.max_slots; s++) {
        xhci_device_t *dev = g_hc.devs[s];
        uint8_t dummy_if = 0, dummy_sc = 0;
        xhci_ep_config_t tmp[4];
        if (!dev || !dev->in_use || dev->is_hub) continue;

        if (parse_bot_iface_and_eps(dev, &dummy_if, &dummy_sc, tmp, 4) >= 2) {
            if (dev->tier == 0 && (dev->speed == XHCI_SPEED_SUPER || dev->speed == XHCI_SPEED_HIGH)) {
                run_bot_drive_test(&g_hc, dev, 0xA1u, "Root BOT");
                ss_count++;
            } else if (dev->tier == 1 && dev->speed == XHCI_SPEED_FULL) {
                run_bot_drive_test(&g_hc, dev, 0x5Eu, "Hub FS BOT");
                fs_count++;
            }
        } else if (dev->dev_desc.idVendor == 0x0627u) {
            run_multi_td_cancel_test(&g_hc, dev);
            kbd_count++;
        }
    }

    TEST_ASSERT(ss_count == 1 && fs_count == 1 && kbd_count == 1,
                "Expected ss=1 fs=1 kbd=1, got ss=%d fs=%d kbd=%d",
                ss_count, fs_count, kbd_count);

    xhci_destroy(&g_hc);
    test_pass("xhci_bot");
}
