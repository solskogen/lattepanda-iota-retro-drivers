/*
 * test_xhci.c - Bare-metal QEMU test suite for common/hwcore/xhci_core.c
 *
 * Tests:
 *   1. xHCI init, Supported Protocol caps (USB2 + USB3 ports), start
 *   2. Enumeration on root ports (usb-kbd, usb-mouse, usb-storage, usb-hub)
 *   3. Enumeration behind usb-hub and hub-behind-a-hub (tier 1 & tier 2)
 *   4. HID configuration, class request, interrupt IN endpoint + cancel/stop
 *   5. BOT Mass Storage on BOTH root port (HS) and behind 2 hubs (FS):
 *      - READ CAPACITY(10)
 *      - Multi-sector READ(10) crossing 4KB page boundary (verify pattern)
 *      - Multi-sector WRITE(10) + READ(10) verify
 *      - Short packet test (INQUIRY)
 *   6. Stall recovery:
 *      - Unsupported SCSI command -> Bulk IN STALL -> Reset EP + CLEAR_FEATURE + CSW + REQUEST SENSE + READ(10)
 *      - Invalid control request -> EP0 STALL -> automatic EP0 recovery + GET_DESCRIPTOR
 */
#include "libk.h"
#include "xhci_core.h"

#define CBW_SIGNATURE   0x43425355u
#define CSW_SIGNATURE   0x53425355u

typedef struct __attribute__((packed)) bot_cbw {
    uint32_t sig;
    uint32_t tag;
    uint32_t data_len;
    uint8_t  flags;
    uint8_t  lun;
    uint8_t  cdb_len;
    uint8_t  cdb[16];
} bot_cbw_t;

typedef struct __attribute__((packed)) bot_csw {
    uint32_t sig;
    uint32_t tag;
    uint32_t residue;
    uint8_t  status;
} bot_csw_t;

static xhci_ctrl_t g_hc;
static uint32_t    g_bot_tag = 1;

static uint8_t pattern_byte(uint32_t sector, uint32_t off, uint32_t disk_id) {
    return (uint8_t)((sector * 37u + off * 13u + disk_id * 97u) & 0xFFu);
}

static void print_port_path(const xhci_device_t *dev) {
    uint8_t i;
    kprintf("1-%u", dev->port_path[0]);
    for (i = 1; i <= dev->tier; i++) {
        kprintf(".%u", dev->port_path[i]);
    }
}

static void get_iface0_class(const xhci_device_t *dev, uint8_t *cls, uint8_t *sub, uint8_t *proto) {
    uint32_t off = 0;
    *cls = dev->dev_desc.bDeviceClass;
    *sub = dev->dev_desc.bDeviceSubClass;
    *proto = dev->dev_desc.bDeviceProtocol;
    if (!dev->cfg_desc) return;
    while (off + 2u <= dev->cfg_desc_len) {
        uint8_t blen = dev->cfg_desc[off];
        uint8_t btype = dev->cfg_desc[off + 1u];
        if (blen < 2u || off + blen > dev->cfg_desc_len) break;
        if (btype == USB_DT_INTERFACE && blen >= sizeof(usb_iface_desc_t)) {
            const usb_iface_desc_t *id = (const usb_iface_desc_t *)&dev->cfg_desc[off];
            *cls   = id->bInterfaceClass;
            *sub   = id->bInterfaceSubClass;
            *proto = id->bInterfaceProtocol;
            return;
        }
        off += blen;
    }
}

static void print_tree_recursive(xhci_ctrl_t *hc, uint8_t parent_slot, int indent) {
    uint8_t s;
    for (s = 1; s <= hc->max_slots; s++) {
        xhci_device_t *dev = hc->devs[s];
        uint8_t cls, sub, proto;
        int k;
        if (!dev || !dev->in_use || dev->parent_slot != parent_slot) continue;
        get_iface0_class(dev, &cls, &sub, &proto);
        for (k = 0; k < indent; k++) kprintf("  ");
        print_port_path(dev);
        kprintf("  slot=%u tier=%u route=0x%05x %s  %04x:%04x  class=%02x/%02x/%02x",
                dev->slot_id, dev->tier, dev->route_string, xhci_speed_name(dev->speed),
                dev->dev_desc.idVendor, dev->dev_desc.idProduct, cls, sub, proto);
        if (dev->is_hub) kprintf("  [HUB %u ports]", dev->hub_num_ports);
        else if (cls == 0x03 && proto == 0x01) kprintf("  [HID Keyboard]");
        else if (cls == 0x03 && proto == 0x02) kprintf("  [HID Mouse]");
        else if (cls == 0x08 && proto == 0x50) kprintf("  [BOT Storage]");
        kprintf("\n");
        if (dev->is_hub) {
            print_tree_recursive(hc, dev->slot_id, indent + 1);
        }
    }
}

static int find_endpoints(const xhci_device_t *dev, xhci_ep_config_t *eps, int max_eps) {
    uint32_t off = 0;
    int n = 0;
    if (!dev->cfg_desc) return 0;
    while (off + 2u <= dev->cfg_desc_len && n < max_eps) {
        uint8_t blen = dev->cfg_desc[off];
        uint8_t btype = dev->cfg_desc[off + 1u];
        if (blen < 2u || off + blen > dev->cfg_desc_len) break;
        if (btype == USB_DT_ENDPOINT && blen >= sizeof(usb_ep_desc_t)) {
            const usb_ep_desc_t *ed = (const usb_ep_desc_t *)&dev->cfg_desc[off];
            memset(&eps[n], 0, sizeof(eps[n]));
            eps[n].ep_addr    = ed->bEndpointAddress;
            eps[n].attributes = ed->bmAttributes;
            eps[n].max_packet = ed->wMaxPacketSize;
            eps[n].interval   = ed->bInterval;
            n++;
        }
        off += blen;
    }
    return n;
}

typedef struct cancel_cb_state {
    volatile int called;
    uint8_t comp_code;
} cancel_cb_state_t;

static void cancel_test_cb(void *ctx, uint8_t comp_code, uint32_t actual_len) {
    cancel_cb_state_t *st = (cancel_cb_state_t *)ctx;
    (void)actual_len;
    st->comp_code = comp_code;
    st->called = 1;
}

static void test_hid_device(xhci_ctrl_t *hc, xhci_device_t *dev, const char *label) {
    xhci_ep_config_t eps[4];
    int neps, i, rc;
    uint8_t int_dci = 0;
    uint8_t *buf;
    xhci_td_t *td = NULL;
    cancel_cb_state_t cst;
    uint32_t actual = 0;

    /* SET_CONFIGURATION(1) */
    rc = xhci_control_xfer_sync(hc, dev->slot_id, 0x00, USB_REQ_SET_CONFIG, 1, 0,
                                NULL, 0, NULL, NULL, 1000);
    TEST_ASSERT(rc == XHCI_OK, "%s: SET_CONFIG failed (%d)", label, rc);

    neps = find_endpoints(dev, eps, 4);
    TEST_ASSERT(neps >= 1, "%s: expected >=1 endpoint, got %d", label, neps);

    rc = xhci_configure_endpoints(hc, dev->slot_id, eps, (uint32_t)neps, 0);
    TEST_ASSERT(rc == XHCI_OK, "%s: configure_endpoints failed (%d)", label, rc);

    for (i = 0; i < neps; i++) {
        if ((eps[i].attributes & 3u) == USB_EP_XFER_INT && (eps[i].ep_addr & 0x80u)) {
            int_dci = xhci_ep_addr_to_dci(eps[i].ep_addr);
            break;
        }
    }
    TEST_ASSERT(int_dci >= 2, "%s: no Interrupt IN endpoint found", label);

    /* HID Class GET_DESCRIPTOR (HID Report Descriptor, type 0x22) */
    buf = (uint8_t *)dma_alloc(256, 64);
    TEST_ASSERT(buf != NULL, "dma_alloc failed");
    rc = xhci_control_xfer_sync(hc, dev->slot_id, 0x81, USB_REQ_GET_DESCRIPTOR,
                                0x2200, 0, buf, 256, &actual, NULL, 1000);
    TEST_ASSERT(rc == XHCI_OK && actual > 10, "%s: GET HID report desc failed rc=%d len=%u",
                label, rc, actual);

    /* HID SET_IDLE(0) */
    rc = xhci_control_xfer_sync(hc, dev->slot_id, 0x21, 0x0A, 0, 0,
                                NULL, 0, NULL, NULL, 1000);
    TEST_ASSERT(rc == XHCI_OK, "%s: HID SET_IDLE failed (%d)", label, rc);

    /* Submit async Interrupt IN transfer (no key pressed, so stays pending) and cancel it */
    memset(&cst, 0, sizeof(cst));
    rc = xhci_submit_transfer(hc, dev->slot_id, int_dci, buf, 8, 1, cancel_test_cb, &cst, &td);
    TEST_ASSERT(rc == XHCI_OK && td != NULL, "%s: submit interrupt IN failed", label);
    mdelay(5);
    xhci_handle_events(hc);
    if (!cst.called) {
        rc = xhci_cancel_td(hc, td);
        TEST_ASSERT(rc == XHCI_OK, "%s: cancel_td failed (%d)", label, rc);
        TEST_ASSERT(cst.called && cst.comp_code == XHCI_COMP_CANCELLED,
                    "%s: cancel cb not called (called=%d cc=%u)", label, cst.called, cst.comp_code);
    }

    kprintf("  [OK] %s (slot=%u, int_dci=%u, report_desc=%u B, int_cancel=ok)\n",
            label, dev->slot_id, int_dci, actual);
}

static int bot_cmd(xhci_ctrl_t *hc, uint8_t slot, uint8_t in_dci, uint8_t out_dci,
                   const uint8_t *cdb, uint8_t cdb_len, int data_in,
                   void *data, uint32_t data_len, uint32_t *actual_out,
                   uint8_t *csw_status_out, int *data_stalled_out)
{
    bot_cbw_t *cbw = (bot_cbw_t *)dma_alloc(64, 64);
    bot_csw_t *csw = (bot_csw_t *)dma_alloc(64, 64);
    uint32_t xfer = 0;
    uint8_t cc = 0;
    int rc;

    if (data_stalled_out) *data_stalled_out = 0;
    memset(cbw, 0, sizeof(*cbw));
    cbw->sig      = CBW_SIGNATURE;
    cbw->tag      = g_bot_tag++;
    cbw->data_len = data_len;
    cbw->flags    = data_in ? 0x80u : 0x00u;
    cbw->lun      = 0;
    cbw->cdb_len  = cdb_len;
    memcpy(cbw->cdb, cdb, cdb_len);

    /* Phase 1: CBW */
    rc = xhci_bulk_int_xfer_sync(hc, slot, out_dci, cbw, sizeof(*cbw), 0, &xfer, &cc, 2000);
    if (rc != XHCI_OK) return rc;

    /* Phase 2: Data */
    if (data_len > 0 && data) {
        rc = xhci_bulk_int_xfer_sync(hc, slot, data_in ? in_dci : out_dci,
                                     data, data_len, data_in, &xfer, &cc, 3000);
        if (actual_out) *actual_out = xfer;
        if (rc == XHCI_ERR_STALL) {
            if (data_stalled_out) *data_stalled_out = 1;
            /* Recover stalled endpoint: Reset Endpoint + CLEAR_FEATURE(ENDPOINT_HALT) */
            uint8_t ep_addr = hc->devs[slot]->eps[(data_in ? in_dci : out_dci) - 1u].ep_addr;
            int r2 = xhci_reset_endpoint(hc, slot, data_in ? in_dci : out_dci);
            TEST_ASSERT(r2 == XHCI_OK, "xhci_reset_endpoint failed (%d)", r2);
            r2 = xhci_control_xfer_sync(hc, slot, 0x02, USB_REQ_CLEAR_FEATURE,
                                        0, ep_addr, NULL, 0, NULL, NULL, 1000);
            TEST_ASSERT(r2 == XHCI_OK, "CLEAR_FEATURE(ENDPOINT_HALT) failed (%d)", r2);
        } else if (rc != XHCI_OK) {
            return rc;
        }
    }

    /* Phase 3: CSW */
    memset(csw, 0, sizeof(*csw));
    rc = xhci_bulk_int_xfer_sync(hc, slot, in_dci, csw, sizeof(*csw), 1, &xfer, &cc, 2000);
    if (rc == XHCI_ERR_STALL) {
        uint8_t ep_addr = hc->devs[slot]->eps[in_dci - 1u].ep_addr;
        xhci_reset_endpoint(hc, slot, in_dci);
        xhci_control_xfer_sync(hc, slot, 0x02, USB_REQ_CLEAR_FEATURE,
                               0, ep_addr, NULL, 0, NULL, NULL, 1000);
        rc = xhci_bulk_int_xfer_sync(hc, slot, in_dci, csw, sizeof(*csw), 1, &xfer, &cc, 2000);
    }
    if (rc != XHCI_OK) return rc;
    TEST_ASSERT(csw->sig == CSW_SIGNATURE && csw->tag == cbw->tag,
                "Bad CSW sig=0x%x tag=%u (exp %u)", csw->sig, csw->tag, cbw->tag);
    if (csw_status_out) *csw_status_out = csw->status;
    return XHCI_OK;
}

static void test_storage_device(xhci_ctrl_t *hc, xhci_device_t *dev, uint32_t disk_id, const char *label) {
    xhci_ep_config_t eps[4];
    int neps, i, rc;
    uint8_t in_dci = 0, out_dci = 0;
    uint8_t csw_st = 0;
    uint32_t actual = 0;
    int stalled = 0;
    uint8_t *buf;
    uint32_t last_lba, blk_size, sec, off;

    rc = xhci_control_xfer_sync(hc, dev->slot_id, 0x00, USB_REQ_SET_CONFIG, 1, 0,
                                NULL, 0, NULL, NULL, 1000);
    TEST_ASSERT(rc == XHCI_OK, "%s: SET_CONFIG failed (%d)", label, rc);

    neps = find_endpoints(dev, eps, 4);
    rc = xhci_configure_endpoints(hc, dev->slot_id, eps, (uint32_t)neps, 0);
    TEST_ASSERT(rc == XHCI_OK, "%s: configure_endpoints failed (%d)", label, rc);

    for (i = 0; i < neps; i++) {
        if ((eps[i].attributes & 3u) == USB_EP_XFER_BULK) {
            if (eps[i].ep_addr & 0x80u) in_dci  = xhci_ep_addr_to_dci(eps[i].ep_addr);
            else                        out_dci = xhci_ep_addr_to_dci(eps[i].ep_addr);
        }
    }
    TEST_ASSERT(in_dci >= 2 && out_dci >= 2, "%s: missing bulk endpoints", label);

    buf = (uint8_t *)dma_alloc(8192, 4096);
    TEST_ASSERT(buf != NULL, "dma_alloc failed");

    /* 1) INQUIRY (36 bytes in 64-byte request -> tests short packet) */
    {
        uint8_t cdb[6] = { 0x12, 0, 0, 0, 36, 0 };
        memset(buf, 0, 64);
        rc = bot_cmd(hc, dev->slot_id, in_dci, out_dci, cdb, 6, 1, buf, 36, &actual, &csw_st, NULL);
        TEST_ASSERT(rc == XHCI_OK && csw_st == 0 && actual == 36,
                    "%s: INQUIRY failed rc=%d csw=%u actual=%u", label, rc, csw_st, actual);
    }

    /* 2) READ CAPACITY (10) */
    {
        uint8_t cdb[10] = { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        memset(buf, 0, 16);
        rc = bot_cmd(hc, dev->slot_id, in_dci, out_dci, cdb, 10, 1, buf, 8, &actual, &csw_st, NULL);
        TEST_ASSERT(rc == XHCI_OK && csw_st == 0 && actual == 8,
                    "%s: READ CAPACITY failed rc=%d csw=%u actual=%u", label, rc, csw_st, actual);
        last_lba = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) | ((uint32_t)buf[2] << 8) | buf[3];
        blk_size = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) | ((uint32_t)buf[6] << 8) | buf[7];
        TEST_ASSERT(last_lba == 255 && blk_size == 512,
                    "%s: unexpected capacity last_lba=%u blk_size=%u", label, last_lba, blk_size);
    }

    /* 3) READ(10) of 10 sectors (5120 bytes, crossing 4KB page boundary!) at LBA 16,
     *    using an unaligned offset (buf + 137) to also exercise unaligned page splitting! */
    {
        uint8_t cdb[10] = { 0x28, 0, 0, 0, 0, 16, 0, 0, 10, 0 };
        uint8_t *rbuf = buf + 137;
        memset(rbuf, 0xAA, 10 * 512);
        rc = bot_cmd(hc, dev->slot_id, in_dci, out_dci, cdb, 10, 1, rbuf, 10 * 512, &actual, &csw_st, NULL);
        TEST_ASSERT(rc == XHCI_OK && csw_st == 0 && actual == 10 * 512,
                    "%s: READ(10) 10 sectors failed rc=%d csw=%u actual=%u", label, rc, csw_st, actual);
        for (sec = 0; sec < 10; sec++) {
            for (off = 0; off < 512; off++) {
                uint8_t exp = pattern_byte(16u + sec, off, disk_id);
                uint8_t got = rbuf[sec * 512u + off];
                TEST_ASSERT(got == exp, "%s: READ mismatch sec=%u off=%u got=0x%02x exp=0x%02x",
                            label, 16u + sec, off, got, exp);
            }
        }
    }

    /* 4) WRITE(10) of 6 sectors (3072 bytes) at LBA 40 + READ(10) back */
    {
        uint8_t wcdb[10] = { 0x2A, 0, 0, 0, 0, 40, 0, 0, 6, 0 };
        uint8_t rcdb[10] = { 0x28, 0, 0, 0, 0, 40, 0, 0, 6, 0 };
        uint8_t *wbuf = buf + 2048; /* crosses 4KB boundary at +4096! */
        for (sec = 0; sec < 6; sec++) {
            for (off = 0; off < 512; off++) {
                wbuf[sec * 512u + off] = (uint8_t)(0x5Au ^ (sec * 19u + off * 7u + disk_id));
            }
        }
        rc = bot_cmd(hc, dev->slot_id, in_dci, out_dci, wcdb, 10, 0, wbuf, 6 * 512, &actual, &csw_st, NULL);
        TEST_ASSERT(rc == XHCI_OK && csw_st == 0 && actual == 6 * 512,
                    "%s: WRITE(10) failed rc=%d csw=%u actual=%u", label, rc, csw_st, actual);

        memset(wbuf, 0, 6 * 512);
        rc = bot_cmd(hc, dev->slot_id, in_dci, out_dci, rcdb, 10, 1, wbuf, 6 * 512, &actual, &csw_st, NULL);
        TEST_ASSERT(rc == XHCI_OK && csw_st == 0 && actual == 6 * 512,
                    "%s: READ-back failed rc=%d csw=%u actual=%u", label, rc, csw_st, actual);
        for (sec = 0; sec < 6; sec++) {
            for (off = 0; off < 512; off++) {
                uint8_t exp = (uint8_t)(0x5Au ^ (sec * 19u + off * 7u + disk_id));
                uint8_t got = wbuf[sec * 512u + off];
                TEST_ASSERT(got == exp, "%s: WRITE/READ mismatch sec=%u off=%u got=0x%02x exp=0x%02x",
                            label, 40u + sec, off, got, exp);
            }
        }
    }

    /* 5) Unsupported SCSI command 0xFF -> Check Condition + REQUEST SENSE */
    {
        uint8_t bad_cdb[10] = { 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        uint8_t sense_cdb[6] = { 0x03, 0, 0, 0, 18, 0 };
        uint8_t rcdb[10] = { 0x28, 0, 0, 0, 0, 0, 0, 0, 2, 0 };

        rc = bot_cmd(hc, dev->slot_id, in_dci, out_dci, bad_cdb, 10, 1, buf, 512,
                     &actual, &csw_st, &stalled);
        TEST_ASSERT(rc == XHCI_OK && csw_st == 1,
                    "%s: unsupported SCSI expected CSW status=1, got rc=%d csw=%u stalled=%d",
                    label, rc, csw_st, stalled);

        /* REQUEST SENSE(0x03) */
        memset(buf, 0, 32);
        rc = bot_cmd(hc, dev->slot_id, in_dci, out_dci, sense_cdb, 6, 1, buf, 18,
                     &actual, &csw_st, NULL);
        TEST_ASSERT(rc == XHCI_OK && csw_st == 0 && actual == 18 && (buf[2] & 0x0F) == 0x05,
                    "%s: REQUEST SENSE failed rc=%d csw=%u sk=0x%x",
                    label, rc, csw_st, buf[2] & 0x0F);

        /* 5b) Explicit Bulk IN STALL: read Bulk IN while BOT device expects CBW ->
         *     device stalls Bulk IN -> Reset Endpoint + Set TR Dequeue + CLEAR_FEATURE recovery */
        {
            uint8_t ep_addr = dev->eps[in_dci - 1u].ep_addr;
            uint8_t cc = 0;

            rc = xhci_bulk_int_xfer_sync(hc, dev->slot_id, in_dci, buf, 64, 1, &actual, &cc, 1000);
            TEST_ASSERT(rc == XHCI_ERR_STALL && cc == XHCI_COMP_STALL && dev->eps[in_dci - 1u].halted == 1,
                        "%s: expected Bulk IN STALL, got rc=%d cc=%u halted=%u",
                        label, rc, cc, dev->eps[in_dci - 1u].halted);
            stalled = 1;

            /* Recover: xhci_reset_endpoint (Reset EP + Set TR Dequeue) + CLEAR_FEATURE */
            rc = xhci_reset_endpoint(hc, dev->slot_id, in_dci);
            TEST_ASSERT(rc == XHCI_OK && dev->eps[in_dci - 1u].halted == 0,
                        "%s: xhci_reset_endpoint failed (%d)", label, rc);
            rc = xhci_control_xfer_sync(hc, dev->slot_id, 0x02, USB_REQ_CLEAR_FEATURE,
                                        0, ep_addr, NULL, 0, NULL, NULL, 1000);
            TEST_ASSERT(rc == XHCI_OK, "%s: CLEAR_FEATURE(ENDPOINT_HALT) failed (%d)", label, rc);
        }

        /* Verify normal READ(10) still works after Bulk STALL recovery */
        memset(buf, 0, 1024);
        rc = bot_cmd(hc, dev->slot_id, in_dci, out_dci, rcdb, 10, 1, buf, 1024,
                     &actual, &csw_st, NULL);
        TEST_ASSERT(rc == XHCI_OK && csw_st == 0 && actual == 1024,
                    "%s: post-stall READ(10) failed rc=%d csw=%u", label, rc, csw_st);
        for (sec = 0; sec < 2; sec++) {
            for (off = 0; off < 512; off++) {
                TEST_ASSERT(buf[sec * 512u + off] == pattern_byte(sec, off, disk_id),
                            "%s: post-stall data mismatch", label);
            }
        }
    }

    /* 6) EP0 STALL recovery: request bogus descriptor type 0x77, then valid DEVICE desc */
    {
        uint8_t cc = 0;
        rc = xhci_control_xfer_sync(hc, dev->slot_id, 0x80, USB_REQ_GET_DESCRIPTOR,
                                    0x7700, 0, buf, 18, &actual, &cc, 1000);
        TEST_ASSERT(rc == XHCI_ERR_STALL && cc == XHCI_COMP_STALL,
                    "%s: expected EP0 STALL, got rc=%d cc=%u", label, rc, cc);

        memset(buf, 0, 18);
        rc = xhci_control_xfer_sync(hc, dev->slot_id, 0x80, USB_REQ_GET_DESCRIPTOR,
                                    (uint16_t)(USB_DT_DEVICE << 8), 0, buf, 18, &actual, &cc, 1000);
        TEST_ASSERT(rc == XHCI_OK && actual == 18 && buf[1] == USB_DT_DEVICE,
                    "%s: EP0 recovery GET_DESCRIPTOR failed rc=%d cc=%u actual=%u",
                    label, rc, cc, actual);
    }

    kprintf("  [OK] %s (slot=%u, %s, cap=%ux%u, read10+write10+stall_recovery(stalled=%d)+ep0_stall=ok)\n",
            label, dev->slot_id, xhci_speed_name(dev->speed),
            last_lba + 1u, blk_size, stalled);
}

void test_main(void) {
    pci_dev_t pci;
    int rc, total = 0;
    int root_kbd = 0, root_mouse = 0, root_stor = 0, root_hub = 0;
    int hub1_kbd = 0, hub1_mouse = 0, hub2_hub = 0;
    int hub2_kbd = 0, hub2_mouse = 0, hub2_stor = 0;
    uint8_t s, p;
    uint32_t f1, f2;

    rc = pci_find(0xFFFF, 0xFFFF, 0x0C0330, 0, &pci);
    TEST_ASSERT(rc == 0, "qemu-xhci PCI device not found");
    kprintf("xHCI PCI %02x:%02x.%u %04x:%04x BAR0=0x%08x\n",
            pci.bus, pci.dev, pci.fn, pci.vendor, pci.device, (uint32_t)pci.bar[0]);

    rc = xhci_init(&g_hc, (volatile void *)(uintptr_t)pci.bar[0], 0x10000u);
    TEST_ASSERT(rc == XHCI_OK, "xhci_init failed (%d)", rc);
    kprintf("xHCI v%x.%02x max_slots=%u max_ports=%u ctx_size=%u scratchpads=%u\n",
            g_hc.hci_version >> 8, g_hc.hci_version & 0xFF,
            g_hc.max_slots, g_hc.max_ports, g_hc.ctx_size, g_hc.max_scratchpads);

    {
        int n_usb2 = 0, n_usb3 = 0;
        kprintf("Port protocols:");
        for (p = 0; p < g_hc.max_ports; p++) {
            kprintf(" P%u=USB%u", p + 1u, g_hc.port_proto[p]);
            if (g_hc.port_proto[p] == 2) n_usb2++;
            if (g_hc.port_proto[p] == 3) n_usb3++;
        }
        kprintf("\n");
        TEST_ASSERT(n_usb2 == 4 && n_usb3 == 4,
                    "Supported Protocol caps expected 4 USB2 + 4 USB3 ports, got %d + %d",
                    n_usb2, n_usb3);
    }

    rc = xhci_start(&g_hc, 0);
    TEST_ASSERT(rc == XHCI_OK, "xhci_start failed (%d)", rc);

    f1 = xhci_get_frame_number(&g_hc);
    mdelay(5);
    f2 = xhci_get_frame_number(&g_hc);
    kprintf("MFINDEX frame check: %u -> %u\n", f1, f2);
    TEST_ASSERT(f2 != f1, "MFINDEX frame number did not advance");

    rc = xhci_enumerate_all(&g_hc);
    TEST_ASSERT(rc >= 4, "xhci_enumerate_all found only %d root devices", rc);

    kprintf("\n=== Enumerated USB Tree ===\n");
    print_tree_recursive(&g_hc, 0, 0);
    kprintf("===========================\n\n");

    /* Verify every expected device and exercise HID & Storage on root + hubs */
    for (s = 1; s <= g_hc.max_slots; s++) {
        xhci_device_t *dev = g_hc.devs[s];
        uint8_t cls, sub, proto;
        if (!dev || !dev->in_use) continue;
        total++;
        get_iface0_class(dev, &cls, &sub, &proto);

        if (dev->tier == 0) {
            if (cls == 0x03 && proto == 0x01) {
                TEST_ASSERT(dev->dev_desc.idVendor == 0x0627 && dev->dev_desc.idProduct == 0x0001,
                            "Unexpected root kbd VID:PID");
                test_hid_device(&g_hc, dev, "Root Keyboard (1-1)");
                root_kbd++;
            } else if (cls == 0x03 && proto == 0x02) {
                TEST_ASSERT(dev->dev_desc.idVendor == 0x0627 && dev->dev_desc.idProduct == 0x0001,
                            "Unexpected root mouse VID:PID");
                test_hid_device(&g_hc, dev, "Root Mouse (1-2)");
                root_mouse++;
            } else if (cls == 0x08 && proto == 0x50) {
                TEST_ASSERT(dev->dev_desc.idVendor == 0x46F4 && dev->dev_desc.idProduct == 0x0001,
                            "Unexpected root storage VID:PID");
                test_storage_device(&g_hc, dev, 1, "Root BOT Storage (1-3)");
                root_stor++;
            } else if (dev->is_hub) {
                TEST_ASSERT(dev->dev_desc.idVendor == 0x0409 && dev->dev_desc.idProduct == 0x55AA,
                            "Unexpected root hub VID:PID");
                root_hub++;
            }
        } else if (dev->tier == 1) {
            if (cls == 0x03 && proto == 0x01) {
                test_hid_device(&g_hc, dev, "Hub1 Keyboard (1-4.1)");
                hub1_kbd++;
            } else if (cls == 0x03 && proto == 0x02) {
                test_hid_device(&g_hc, dev, "Hub1 Mouse (1-4.2)");
                hub1_mouse++;
            } else if (dev->is_hub) {
                hub2_hub++;
            }
        } else if (dev->tier == 2) {
            if (cls == 0x03 && proto == 0x01) {
                test_hid_device(&g_hc, dev, "Hub2 Keyboard (1-4.3.1)");
                hub2_kbd++;
            } else if (cls == 0x03 && proto == 0x02) {
                test_hid_device(&g_hc, dev, "Hub2 Mouse (1-4.3.2)");
                hub2_mouse++;
            } else if (cls == 0x08 && proto == 0x50) {
                test_storage_device(&g_hc, dev, 2, "Hub2 BOT Storage (1-4.3.3)");
                hub2_stor++;
            }
        }
    }

    TEST_ASSERT(total == 10, "Expected 10 total enumerated devices, got %d", total);
    TEST_ASSERT(root_kbd == 1 && root_mouse == 1 && root_stor == 1 && root_hub == 1,
                "Root counts wrong: kbd=%d mouse=%d stor=%d hub=%d",
                root_kbd, root_mouse, root_stor, root_hub);
    TEST_ASSERT(hub1_kbd == 1 && hub1_mouse == 1 && hub2_hub == 1,
                "Hub1 counts wrong: kbd=%d mouse=%d hub2=%d",
                hub1_kbd, hub1_mouse, hub2_hub);
    TEST_ASSERT(hub2_kbd == 1 && hub2_mouse == 1 && hub2_stor == 1,
                "Hub2 counts wrong: kbd=%d mouse=%d stor=%d",
                hub2_kbd, hub2_mouse, hub2_stor);

    /* Verify deconfigure, port reset, & poll_ports stability */
    TEST_ASSERT(xhci_poll_ports(&g_hc) == 0, "Unexpected topology change on idle poll_ports");
    for (s = 1; s <= g_hc.max_slots; s++) {
        if (g_hc.devs[s] && !g_hc.devs[s]->is_hub) {
            uint8_t *rbuf = (uint8_t *)dma_alloc(64, 64);
            uint32_t act = 0;
            TEST_ASSERT(xhci_deconfigure_device(&g_hc, s) == XHCI_OK,
                        "xhci_deconfigure_device(%u) failed", s);
            TEST_ASSERT(xhci_reset_device_port(&g_hc, s) == XHCI_OK,
                        "xhci_reset_device_port(%u) failed", s);
            TEST_ASSERT(xhci_control_xfer_sync(&g_hc, s, 0x80, USB_REQ_GET_DESCRIPTOR,
                                               (uint16_t)(USB_DT_DEVICE << 8), 0,
                                               rbuf, 18, &act, NULL, 1000) == XHCI_OK && act == 18,
                        "post-reset GET_DESCRIPTOR(%u) failed", s);
            kprintf("  [OK] deconfigure + reset_device_port(slot=%u) + GET_DESCRIPTOR=ok\n", s);

            xhci_disconnect_device(&g_hc, s);
            TEST_ASSERT(g_hc.devs[s] == NULL && g_hc.dcbaa[s] == 0,
                        "disconnect_device(%u) left stale devs/dcbaa", s);
            TEST_ASSERT(xhci_control_xfer_sync(&g_hc, s, 0x80, USB_REQ_GET_DESCRIPTOR,
                                               (uint16_t)(USB_DT_DEVICE << 8), 0,
                                               rbuf, 18, &act, NULL, 100) == XHCI_ERR_NO_DEV,
                        "post-disconnect transfer on slot %u should return XHCI_ERR_NO_DEV", s);
            kprintf("  [OK] disconnect_device(slot=%u) cleanup + UAF guard=ok\n", s);
            break;
        }
    }

    kprintf("Events processed: %u\n", g_hc.events_processed);
    xhci_destroy(&g_hc);
    {
        volatile const uint8_t *mmio = (volatile const uint8_t *)(uintptr_t)pci.bar[0];
        uint8_t caplen = *(volatile const uint8_t *)mmio;
        uint32_t rtsoff = *(volatile const uint32_t *)(mmio + 0x18u) & ~0x1Fu;
        volatile const uint8_t *op = mmio + caplen;
        volatile const uint8_t *ir0 = mmio + rtsoff + 0x20u;
        uint32_t usbsts = *(volatile const uint32_t *)(op + 0x04u);
        uint32_t config = *(volatile const uint32_t *)(op + 0x38u);
        uint32_t dcbaap_lo = *(volatile const uint32_t *)(op + 0x30u);
        uint32_t dcbaap_hi = *(volatile const uint32_t *)(op + 0x34u);
        uint32_t erstsz = *(volatile const uint32_t *)(ir0 + 0x08u);
        uint32_t erstba_lo = *(volatile const uint32_t *)(ir0 + 0x10u);
        uint32_t erstba_hi = *(volatile const uint32_t *)(ir0 + 0x14u);
        TEST_ASSERT((usbsts & 1u) != 0u && config == 0u &&
                    dcbaap_lo == 0u && dcbaap_hi == 0u &&
                    erstsz == 0u && erstba_lo == 0u && erstba_hi == 0u,
                    "xhci_destroy left live controller state/pointers");
    }
    test_pass("xhci");
}
