/*
 * xhci_core.c - Portable xHCI 1.0/1.1/1.2 Host Controller Core
 *
 * Ported from Linux v6.12:
 *   drivers/usb/host/xhci.h
 *   drivers/usb/host/xhci.c
 *   drivers/usb/host/xhci-mem.c
 *   drivers/usb/host/xhci-ring.c
 * License: GPL-2.0
 */
#include "xhci_core.h"

/* ---- xHCI Register Offsets ---------------------------------------------- */
#define XHCI_CAP_CAPLENGTH      0x00u
#define XHCI_CAP_HCIVERSION     0x02u
#define XHCI_CAP_HCSPARAMS1     0x04u
#define XHCI_CAP_HCSPARAMS2     0x08u
#define XHCI_CAP_HCCPARAMS1     0x10u
#define XHCI_CAP_DBOFF          0x14u
#define XHCI_CAP_RTSOFF         0x18u
#define XHCI_CAP_HCCPARAMS2     0x1Cu

#define XHCI_OP_USBCMD          0x00u
#define XHCI_OP_USBSTS          0x04u
#define XHCI_OP_DNCTRL          0x14u
#define XHCI_OP_CRCR            0x18u
#define XHCI_OP_DCBAAP          0x30u
#define XHCI_OP_CONFIG          0x38u
#define XHCI_OP_PORTSC(p)       (0x400u + ((uint32_t)(p) * 0x10u))

#define USBCMD_RUN              (1u << 0)
#define USBCMD_HCRST            (1u << 1)
#define USBCMD_INTE             (1u << 2)
#define USBCMD_HSEE             (1u << 3)

#define USBSTS_HCH              (1u << 0)
#define USBSTS_HSE              (1u << 2)
#define USBSTS_EINT             (1u << 3)
#define USBSTS_PCD              (1u << 4)
#define USBSTS_CNR              (1u << 11)

#define PORTSC_CCS              (1u << 0)
#define PORTSC_PED              (1u << 1)
#define PORTSC_OCA              (1u << 3)
#define PORTSC_PR               (1u << 4)
#define PORTSC_PP               (1u << 9)
#define PORTSC_SPEED_SHIFT      10u
#define PORTSC_SPEED_MASK       (0xFu << 10)
#define PORTSC_CSC              (1u << 17)
#define PORTSC_PEC              (1u << 18)
#define PORTSC_WRC              (1u << 19)
#define PORTSC_OCC              (1u << 20)
#define PORTSC_PRC              (1u << 21)
#define PORTSC_PLC              (1u << 22)
#define PORTSC_CEC              (1u << 23)
#define PORTSC_WPR              (1u << 31)
#define PORTSC_W1C_BITS         (PORTSC_CSC | PORTSC_PEC | PORTSC_WRC | \
                                 PORTSC_OCC | PORTSC_PRC | PORTSC_PLC | PORTSC_CEC)
/* Bits to preserve on RMW (never write 1 to PED or W1C bits unintentionally) */
#define PORTSC_PRESERVE_MASK    (PORTSC_PP | (3u << 14) | (7u << 25))

/* Runtime registers */
#define XHCI_RT_MFINDEX         0x00u
#define XHCI_IR0_BASE           0x20u
#define XHCI_IR_IMAN            0x00u
#define XHCI_IR_IMOD            0x04u
#define XHCI_IR_ERSTSZ          0x08u
#define XHCI_IR_ERSTBA          0x10u
#define XHCI_IR_ERDP            0x18u

#define IMAN_IP                 (1u << 0)
#define IMAN_IE                 (1u << 1)
#define ERDP_EHB                (1u << 3)

/* Extended Capability IDs */
#define XHCI_EXT_CAP_LEGACY     1u
#define XHCI_EXT_CAP_PROTOCOL   2u

/* TRB Types */
#define TRB_TYPE_NORMAL         1u
#define TRB_TYPE_SETUP          2u
#define TRB_TYPE_DATA           3u
#define TRB_TYPE_STATUS         4u
#define TRB_TYPE_LINK           6u
#define TRB_TYPE_TR_NOOP        8u
#define TRB_TYPE_ENABLE_SLOT    9u
#define TRB_TYPE_DISABLE_SLOT   10u
#define TRB_TYPE_ADDR_DEV       11u
#define TRB_TYPE_CONFIG_EP      12u
#define TRB_TYPE_EVAL_CTX       13u
#define TRB_TYPE_RESET_EP       14u
#define TRB_TYPE_STOP_EP        15u
#define TRB_TYPE_SET_DEQ        16u
#define TRB_TYPE_RESET_DEV      17u
#define TRB_TYPE_TRANSFER_EVT   32u
#define TRB_TYPE_CMD_COMPLETE   33u
#define TRB_TYPE_PORT_CHANGE    34u

#define TRB_CYCLE               (1u << 0)
#define TRB_TC                  (1u << 1)   /* Toggle Cycle (Link TRB) */
#define TRB_ISP                 (1u << 2)   /* Interrupt on Short Packet */
#define TRB_CHAIN               (1u << 4)
#define TRB_IOC                 (1u << 5)   /* Interrupt on Completion */
#define TRB_IDT                 (1u << 6)   /* Immediate Data */
#define TRB_DC                  (1u << 9)   /* Deconfigure (Config EP cmd) */
#define TRB_TYPE(t)             (((uint32_t)(t) & 0x3Fu) << 10)
#define TRB_GET_TYPE(c)         (((c) >> 10) & 0x3Fu)
#define TRB_DIR_IN              (1u << 16)
#define TRB_TRT_NONE            (0u << 16)
#define TRB_TRT_OUT             (2u << 16)
#define TRB_TRT_IN              (3u << 16)

/* Context bitfields (from Linux xhci.h) */
#define SLOT_FLAG               (1u << 0)
#define EP0_FLAG                (1u << 1)
#define DEV_MTT                 (1u << 25)
#define DEV_HUB                 (1u << 26)
#define LAST_CTX(n)             (((uint32_t)(n) & 0x1Fu) << 27)
#define ROOT_HUB_PORT(p)        (((uint32_t)(p) & 0xFFu) << 16)
#define XHCI_MAX_PORTS_CTX(p)   (((uint32_t)(p) & 0xFFu) << 24)
#define TT_THINK_TIME(t)        (((uint32_t)(t) & 0x3u) << 16)

#define EP_STATE_MASK           0x7u
#define EP_STATE_DISABLED       0u
#define EP_STATE_RUNNING        1u
#define EP_STATE_HALTED         2u
#define EP_STATE_STOPPED        3u
#define EP_STATE_ERROR          4u

#define EP_MULT(p)              (((uint32_t)(p) & 0x3u) << 8)
#define EP_INTERVAL(p)          (((uint32_t)(p) & 0xFFu) << 16)
#define EP_MAX_ESIT_HI(p)       ((((uint32_t)(p) >> 16) & 0xFFu) << 24)
#define EP_MAX_ESIT_LO(p)       (((uint32_t)(p) & 0xFFFFu) << 16)
#define EP_AVG_TRB_LEN(p)       ((uint32_t)(p) & 0xFFFFu)

#define EP_ERROR_COUNT(p)       (((uint32_t)(p) & 0x3u) << 1)
#define EP_TYPE_FIELD(p)        (((uint32_t)(p) & 0x7u) << 3)
#define EP_MAX_BURST(p)         (((uint32_t)(p) & 0xFFu) << 8)
#define EP_MAX_PACKET(p)        (((uint32_t)(p) & 0xFFFFu) << 16)

#define XHCI_EP_ISOC_OUT        1u
#define XHCI_EP_BULK_OUT        2u
#define XHCI_EP_INT_OUT         3u
#define XHCI_EP_CTRL            4u
#define XHCI_EP_ISOC_IN         5u
#define XHCI_EP_BULK_IN         6u
#define XHCI_EP_INT_IN          7u

/* Hub class feature selectors & port status bits (USB 2.0 Table 11-17/21/22) */
#define HUB_FEAT_PORT_ENABLE        1u
#define HUB_FEAT_PORT_RESET         4u
#define HUB_FEAT_PORT_POWER         8u
#define HUB_FEAT_C_PORT_CONNECTION  16u
#define HUB_FEAT_C_PORT_ENABLE      17u
#define HUB_FEAT_C_PORT_RESET       20u

#define HUB_PS_CONNECTION           0x0001u
#define HUB_PS_ENABLE               0x0002u
#define HUB_PS_RESET                0x0010u
#define HUB_PS_POWER                0x0100u
#define HUB_PS_LOW_SPEED            0x0200u
#define HUB_PS_HIGH_SPEED           0x0400u

#define HUB_PC_CONNECTION           0x0001u
#define HUB_PC_ENABLE               0x0002u
#define HUB_PC_RESET                0x0010u

/* Context structs (first 32 bytes; stride is hc->ctx_size = 32 or 64) */
typedef struct xhci_input_ctrl_ctx {
    uint32_t drop_flags;
    uint32_t add_flags;
    uint32_t rsvd[6];
} xhci_input_ctrl_ctx_t;

typedef struct xhci_slot_ctx {
    uint32_t dev_info;
    uint32_t dev_info2;
    uint32_t tt_info;
    uint32_t dev_state;
    uint32_t rsvd[4];
} xhci_slot_ctx_t;

typedef struct xhci_ep_ctx {
    uint32_t ep_info;
    uint32_t ep_info2;
    uint32_t deq_lo;
    uint32_t deq_hi;
    uint32_t tx_info;
    uint32_t rsvd[3];
} xhci_ep_ctx_t;

/* ---- Internal helpers --------------------------------------------------- */

static inline xhci_input_ctrl_ctx_t *in_ctrl_ctx(xhci_ctrl_t *hc, xhci_device_t *dev) {
    (void)hc;
    return (xhci_input_ctrl_ctx_t *)dev->in_ctx;
}

static inline xhci_slot_ctx_t *in_slot_ctx(xhci_ctrl_t *hc, xhci_device_t *dev) {
    return (xhci_slot_ctx_t *)((uint8_t *)dev->in_ctx + hc->ctx_size);
}

static inline xhci_ep_ctx_t *in_ep_ctx(xhci_ctrl_t *hc, xhci_device_t *dev, uint8_t dci) {
    return (xhci_ep_ctx_t *)((uint8_t *)dev->in_ctx + (uint32_t)(dci + 1u) * hc->ctx_size);
}

static inline xhci_slot_ctx_t *out_slot_ctx(xhci_ctrl_t *hc, xhci_device_t *dev) {
    (void)hc;
    return (xhci_slot_ctx_t *)dev->out_ctx;
}

static inline xhci_ep_ctx_t *out_ep_ctx(xhci_ctrl_t *hc, xhci_device_t *dev, uint8_t dci) {
    return (xhci_ep_ctx_t *)((uint8_t *)dev->out_ctx + (uint32_t)dci * hc->ctx_size);
}

static uint32_t fls32(uint32_t x) {
    uint32_t r = 0;
    while (x) {
        r++;
        x >>= 1;
    }
    return r;
}

static uint32_t clamp_u32(uint32_t v, uint32_t lo, uint32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint32_t rounddown_pow2(uint32_t v) {
    uint32_t b;
    if (v == 0) return 0;
    b = fls32(v) - 1u;
    return 1u << b;
}

/* Exact port of Linux v6.12 xhci_get_endpoint_interval() */
static uint32_t xhci_calc_interval(uint8_t speed, uint8_t xfer_type, uint8_t bInterval) {
    switch (speed) {
    case XHCI_SPEED_HIGH:
        if (xfer_type == USB_EP_XFER_CONTROL || xfer_type == USB_EP_XFER_BULK) {
            if (bInterval == 0) return 0;
            return clamp_u32(fls32(bInterval) - 1u, 0, 15);
        }
        /* fall through */
    case XHCI_SPEED_SUPER:
    case XHCI_SPEED_SUPER_PLUS:
        if (xfer_type == USB_EP_XFER_INT || xfer_type == USB_EP_XFER_ISOC) {
            return clamp_u32(bInterval, 1, 16) - 1u;
        }
        return 0;

    case XHCI_SPEED_FULL:
        if (xfer_type == USB_EP_XFER_ISOC) {
            return (clamp_u32(bInterval, 1, 16) - 1u) + 3u;
        }
        /* fall through */
    case XHCI_SPEED_LOW:
        if (xfer_type == USB_EP_XFER_INT || xfer_type == USB_EP_XFER_ISOC) {
            uint32_t frames = bInterval ? bInterval : 1u;
            return clamp_u32(fls32(frames * 8u) - 1u, 3, 10);
        }
        return 0;

    default:
        return 0;
    }
}

static uint32_t xhci_ep_type_code(uint8_t xfer_type, int is_in) {
    switch (xfer_type) {
    case USB_EP_XFER_CONTROL: return XHCI_EP_CTRL;
    case USB_EP_XFER_ISOC:    return is_in ? XHCI_EP_ISOC_IN : XHCI_EP_ISOC_OUT;
    case USB_EP_XFER_BULK:    return is_in ? XHCI_EP_BULK_IN : XHCI_EP_BULK_OUT;
    case USB_EP_XFER_INT:     return is_in ? XHCI_EP_INT_IN  : XHCI_EP_INT_OUT;
    default:                  return 0;
    }
}

static void xhci_ring_db(xhci_ctrl_t *hc, uint8_t slot_id, uint32_t target) {
    osal_mb();
    osal_w32(hc->db_base, (uint32_t)slot_id * 4u, target);
}

static void *xhci_dma_alloc(xhci_ctrl_t *hc, size_t size, size_t align, uint64_t *phys) {
    uintptr_t saved = 0;
    void *p;
    if (hc && hc->alloc_unlock_cb) hc->alloc_unlock_cb(hc->alloc_lock_ctx, &saved);
    p = osal_dma_alloc(size, align, phys);
    if (hc && hc->alloc_relock_cb) hc->alloc_relock_cb(hc->alloc_lock_ctx, saved);
    return p;
}

static void xhci_dma_free(xhci_ctrl_t *hc, void *va, size_t size) {
    uintptr_t saved = 0;
    if (!va) return;
    if (hc && hc->alloc_unlock_cb) hc->alloc_unlock_cb(hc->alloc_lock_ctx, &saved);
    osal_dma_free(va, size);
    if (hc && hc->alloc_relock_cb) hc->alloc_relock_cb(hc->alloc_lock_ctx, saved);
}

static uint32_t xhci_wait_step(xhci_ctrl_t *hc, uint32_t us) {
    if (hc->yield_cb) {
        uint32_t elapsed = hc->yield_cb(hc->yield_ctx, us);
        return (elapsed > 0u) ? elapsed : us;
    }
    xhci_handle_events(hc);
    osal_udelay(us);
    return us;
}

/* Delay helper that yields to OS if yield_cb is installed (avoids holding spinlock during mdelay) */
static void xhci_sleep_ms(xhci_ctrl_t *hc, uint32_t ms) {
    if (hc->yield_cb) {
        uint32_t budget_us = ms * 1000u;
        uint32_t elapsed_us = 0u;
        while (elapsed_us < budget_us) {
            uint32_t step = hc->yield_cb(hc->yield_ctx, 1000u);
            elapsed_us += (step > 0u) ? step : 1000u;
        }
    } else {
        osal_mdelay(ms);
    }
}

/* ---- Ring helpers ------------------------------------------------------- */

static int xhci_alloc_ring(xhci_ctrl_t *hc, xhci_trb_t **ring_out, uint64_t *phys_out) {
    uint64_t phys = 0;
    xhci_trb_t *r = (xhci_trb_t *)xhci_dma_alloc(hc, XHCI_RING_TRBS * sizeof(xhci_trb_t), 64, &phys);
    if (!r) return XHCI_ERR_NOMEM;
    /* Link TRB at index XHCI_RING_USABLE pointing back to start with TC=1 */
    r[XHCI_RING_USABLE].param_lo = (uint32_t)(phys & 0xFFFFFFFFULL);
    r[XHCI_RING_USABLE].param_hi = (uint32_t)(phys >> 32);
    r[XHCI_RING_USABLE].status   = 0;
    r[XHCI_RING_USABLE].ctrl     = TRB_TYPE(TRB_TYPE_LINK) | TRB_TC;
    *ring_out = r;
    *phys_out = phys;
    return XHCI_OK;
}

static void xhci_free_ring(xhci_ctrl_t *hc, xhci_trb_t **ring_p) {
    if (*ring_p) {
        xhci_dma_free(hc, *ring_p, XHCI_RING_TRBS * sizeof(xhci_trb_t));
        *ring_p = NULL;
    }
}

static uint32_t ring_free_trbs(uint32_t enq, uint32_t deq) {
    uint32_t used = (enq >= deq) ? (enq - deq) : (XHCI_RING_USABLE - deq + enq);
    return (XHCI_RING_USABLE - 1u) - used;
}

static int ring_idx_in_td(uint32_t idx, uint32_t first, uint32_t last) {
    if (first <= last) {
        return (idx >= first && idx <= last);
    }
    return (idx >= first && idx < XHCI_RING_USABLE) || (idx <= last);
}

/* ---- Command Ring ------------------------------------------------------- */

static int xhci_cmd_submit(xhci_ctrl_t *hc, uint32_t p_lo, uint32_t p_hi,
                           uint32_t status, uint32_t ctrl,
                           xhci_cmd_cb_t cb, void *cb_ctx)
{
    uint32_t i;
    xhci_pending_cmd_t *pc = NULL;
    xhci_trb_t *trb;
    uint64_t trb_phys;

    for (i = 0; i < XHCI_MAX_PENDING_CMDS; i++) {
        if (!hc->pending_cmds[i].in_use) {
            pc = &hc->pending_cmds[i];
            break;
        }
    }
    if (!pc) return XHCI_ERR_RING_FULL;

    trb = &hc->cmd_ring[hc->cmd_enq];
    trb_phys = hc->cmd_ring_phys + (uint64_t)hc->cmd_enq * sizeof(xhci_trb_t);

    pc->in_use   = 1;
    pc->trb_phys = trb_phys;
    pc->cb       = cb;
    pc->cb_ctx   = cb_ctx;

    trb->param_lo = p_lo;
    trb->param_hi = p_hi;
    trb->status   = status;
    osal_mb();
    trb->ctrl     = (ctrl & ~TRB_CYCLE) | (hc->cmd_pcs ? TRB_CYCLE : 0u);

    hc->cmd_enq++;
    if (hc->cmd_enq >= XHCI_RING_USABLE) {
        xhci_trb_t *link = &hc->cmd_ring[XHCI_RING_USABLE];
        link->param_lo = (uint32_t)(hc->cmd_ring_phys & 0xFFFFFFFFULL);
        link->param_hi = (uint32_t)(hc->cmd_ring_phys >> 32);
        link->status   = 0;
        osal_mb();
        link->ctrl     = TRB_TYPE(TRB_TYPE_LINK) | TRB_TC | (hc->cmd_pcs ? TRB_CYCLE : 0u);
        hc->cmd_enq    = 0;
        hc->cmd_pcs   ^= 1u;
    }

    xhci_ring_db(hc, 0, 0);
    return XHCI_OK;
}

typedef struct xhci_sync_cmd_state {
    volatile uint8_t done;
    uint8_t          comp_code;
    uint8_t          slot_id;
} xhci_sync_cmd_state_t;

static void xhci_sync_cmd_cb(void *ctx, uint8_t comp_code, uint8_t slot_id) {
    xhci_sync_cmd_state_t *st = (xhci_sync_cmd_state_t *)ctx;
    st->comp_code = comp_code;
    st->slot_id   = slot_id;
    st->done      = 1;
}

static int xhci_cmd_sync(xhci_ctrl_t *hc, uint32_t p_lo, uint32_t p_hi,
                         uint32_t status, uint32_t ctrl,
                         uint8_t *comp_out, uint8_t *slot_out, uint32_t timeout_ms)
{
    xhci_sync_cmd_state_t st;
    uint32_t budget_us = timeout_ms * 1000u;
    uint32_t elapsed_us = 0u;
    int rc;

    memset(&st, 0, sizeof(st));
    rc = xhci_cmd_submit(hc, p_lo, p_hi, status, ctrl, xhci_sync_cmd_cb, &st);
    if (rc != XHCI_OK) return rc;

    while (!st.done && elapsed_us < budget_us) {
        elapsed_us += xhci_wait_step(hc, 100);
    }

    if (!st.done) {
        /* Clear leaked pending cmd entry */
        uint32_t i;
        for (i = 0; i < XHCI_MAX_PENDING_CMDS; i++) {
            if (hc->pending_cmds[i].in_use && hc->pending_cmds[i].cb_ctx == &st) {
                hc->pending_cmds[i].cb     = NULL;
                hc->pending_cmds[i].cb_ctx = NULL;
                hc->pending_cmds[i].in_use = 0;
            }
        }
        if (comp_out) *comp_out = XHCI_COMP_TIMEOUT;
        return XHCI_ERR_TIMEOUT;
    }

    if (comp_out) *comp_out = st.comp_code;
    if (slot_out) *slot_out = st.slot_id;
    return (st.comp_code == XHCI_COMP_SUCCESS) ? XHCI_OK : XHCI_ERR_IO;
}

/* ---- BIOS Handoff & Extended Capabilities ------------------------------- */

static void xhci_parse_ext_caps(xhci_ctrl_t *hc) {
    uint32_t hcc1 = osal_r32(hc->mmio, XHCI_CAP_HCCPARAMS1);
    uint32_t xecp = ((hcc1 >> 16) & 0xFFFFu) * 4u;
    uint32_t guard = 64;
    int proto_found = 0;
    uint32_t i;

    while (xecp && xecp < hc->mmio_len && guard--) {
        uint32_t cap  = osal_r32(hc->mmio, xecp);
        uint8_t  id   = (uint8_t)(cap & 0xFFu);
        uint8_t  next = (uint8_t)((cap >> 8) & 0xFFu);

        if (id == XHCI_EXT_CAP_LEGACY) {
            /* BIOS-to-OS Handoff (xHCI 4.22.1) */
            if (cap & (1u << 16)) {
                uint32_t timeout = 1000;
                osal_w32(hc->mmio, xecp, cap | (1u << 24));
                while ((osal_r32(hc->mmio, xecp) & (1u << 16)) && timeout--) {
                    osal_mdelay(1);
                }
            }
            /* Disable all SMIs, clear R/W1C status bits 29..31 */
            osal_w32(hc->mmio, xecp + 4u, 0xE0000000u);
        } else if (id == XHCI_EXT_CAP_PROTOCOL) {
            uint8_t  major  = (uint8_t)((cap >> 24) & 0xFFu);
            uint32_t dw2    = osal_r32(hc->mmio, xecp + 8u);
            uint8_t  offset = (uint8_t)(dw2 & 0xFFu);        /* 1-based */
            uint8_t  count  = (uint8_t)((dw2 >> 8) & 0xFFu);
            if (offset >= 1 && (major == 2 || major == 3)) {
                proto_found = 1;
                for (i = 0; i < count; i++) {
                    uint32_t pidx = (uint32_t)(offset - 1u) + i;
                    if (pidx < XHCI_MAX_PORTS) {
                        hc->port_proto[pidx] = major;
                    }
                }
            }
        }

        if (next == 0) break;
        xecp += (uint32_t)next * 4u;
    }

    if (!proto_found) {
        for (i = 0; i < hc->max_ports && i < XHCI_MAX_PORTS; i++) {
            hc->port_proto[i] = 2;
        }
    }
}

/* ---- Initialization, Start, Stop, Destroy ------------------------------- */

int xhci_init(xhci_ctrl_t *hc, volatile void *mmio, uint32_t mmio_len) {
    uint32_t caplen, hcs1, hcs2, hcc1, hcc2, dboff, rtsoff;
    uint32_t timeout, i;
    volatile uint8_t *ir0;

    if (!hc || !mmio) return XHCI_ERR_PARAM;
    memset(hc, 0, sizeof(*hc));
    hc->mmio     = mmio;
    hc->mmio_len = mmio_len ? mmio_len : 0x10000u;

    uint32_t capbase = osal_r32(mmio, XHCI_CAP_CAPLENGTH);
    caplen = capbase & 0xFFu;
    hcs1   = osal_r32(mmio, XHCI_CAP_HCSPARAMS1);
    hcs2   = osal_r32(mmio, XHCI_CAP_HCSPARAMS2);
    hcc1   = osal_r32(mmio, XHCI_CAP_HCCPARAMS1);
    hcc2   = osal_r32(mmio, XHCI_CAP_HCCPARAMS2);
    dboff  = osal_r32(mmio, XHCI_CAP_DBOFF) & ~0x3u;
    rtsoff = osal_r32(mmio, XHCI_CAP_RTSOFF) & ~0x1Fu;

    hc->hci_version = (uint16_t)(capbase >> 16);
    hc->max_slots   = (uint8_t)(hcs1 & 0xFFu);
    if (hc->max_slots > XHCI_MAX_SLOTS) hc->max_slots = XHCI_MAX_SLOTS;
    hc->max_ports   = (uint8_t)((hcs1 >> 24) & 0xFFu);
    if (hc->max_ports > XHCI_MAX_PORTS) hc->max_ports = XHCI_MAX_PORTS;
    hc->ctx_size    = (hcc1 & (1u << 2)) ? 64u : 32u;
    hc->lec         = (uint8_t)((hcc2 >> 5) & 1u);
    hc->max_scratchpads = (uint16_t)((((hcs2 >> 21) & 0x1Fu) << 5) | ((hcs2 >> 27) & 0x1Fu));

    hc->op_base = (volatile uint8_t *)mmio + caplen;
    hc->db_base = (volatile uint8_t *)mmio + dboff;
    hc->rt_base = (volatile uint8_t *)mmio + rtsoff;

    /* Parse Extended Capabilities & perform BIOS handoff */
    xhci_parse_ext_caps(hc);

    /* Halt controller */
    osal_w32(hc->op_base, XHCI_OP_USBCMD, 0);
    timeout = 500;
    while (!(osal_r32(hc->op_base, XHCI_OP_USBSTS) & USBSTS_HCH) && timeout--) {
        osal_mdelay(1);
    }

    /* Reset controller (HCRST) */
    osal_w32(hc->op_base, XHCI_OP_USBCMD, USBCMD_HCRST);
    timeout = 1000;
    while ((osal_r32(hc->op_base, XHCI_OP_USBCMD) & USBCMD_HCRST) && timeout--) {
        osal_mdelay(1);
    }
    timeout = 1000;
    while ((osal_r32(hc->op_base, XHCI_OP_USBSTS) & USBSTS_CNR) && timeout--) {
        osal_mdelay(1);
    }
    if (osal_r32(hc->op_base, XHCI_OP_USBSTS) & USBSTS_CNR) {
        return XHCI_ERR_TIMEOUT;
    }

    /* Allocate DCBAA (256 * 8 = 2048 bytes, 64-byte aligned) */
    hc->dcbaa = (uint64_t *)osal_dma_alloc(256u * sizeof(uint64_t), 64, &hc->dcbaa_phys);
    if (!hc->dcbaa) goto fail_nomem;

    /* Allocate Scratchpad Buffer Array & individual 4KB Scratchpad pages */
    if (hc->max_scratchpads > 0) {
        size_t arr_sz = (size_t)hc->max_scratchpads * sizeof(uint64_t);
        if (arr_sz < 64) arr_sz = 64;
        hc->scratch_array = (uint64_t *)osal_dma_alloc(arr_sz, 64, &hc->scratch_array_phys);
        if (!hc->scratch_array) goto fail_nomem;
        hc->scratch_pages = (void **)osal_alloc((size_t)hc->max_scratchpads * sizeof(void *));
        if (!hc->scratch_pages) goto fail_nomem;
        hc->scratch_count = hc->max_scratchpads;
        for (i = 0; i < hc->max_scratchpads; i++) {
            uint64_t pg_phys = 0;
            hc->scratch_pages[i] = osal_dma_alloc(4096, 4096, &pg_phys);
            if (!hc->scratch_pages[i]) goto fail_nomem;
            hc->scratch_array[i] = pg_phys;
        }
        hc->dcbaa[0] = hc->scratch_array_phys;
    }

    /* Command Ring */
    if (xhci_alloc_ring(hc, &hc->cmd_ring, &hc->cmd_ring_phys) != XHCI_OK) goto fail_nomem;
    hc->cmd_enq = 0;
    hc->cmd_pcs = 1;

    /* Pre-allocated 4KB DMA scratch page for control/hub queries */
    hc->ctrl_scratch = osal_dma_alloc(4096, 64, &hc->ctrl_scratch_phys);
    if (!hc->ctrl_scratch) goto fail_nomem;

    /* Event Ring & ERST */
    hc->evt_ring = (xhci_trb_t *)osal_dma_alloc(XHCI_EVT_TRBS * sizeof(xhci_trb_t), 64, &hc->evt_ring_phys);
    if (!hc->evt_ring) goto fail_nomem;
    hc->evt_deq = 0;
    hc->evt_ccs = 1;

    hc->erst = (xhci_erst_entry_t *)osal_dma_alloc(64, 64, &hc->erst_phys);
    if (!hc->erst) goto fail_nomem;
    hc->erst[0].seg_addr_lo = (uint32_t)(hc->evt_ring_phys & 0xFFFFFFFFULL);
    hc->erst[0].seg_addr_hi = (uint32_t)(hc->evt_ring_phys >> 32);
    hc->erst[0].seg_size    = XHCI_EVT_TRBS;
    hc->erst[0].reserved    = 0;

    /* Program operational registers */
    osal_w32(hc->op_base, XHCI_OP_CONFIG, hc->max_slots);
    osal_w64(hc->op_base, XHCI_OP_DCBAAP, hc->dcbaa_phys);
    osal_w64(hc->op_base, XHCI_OP_CRCR, hc->cmd_ring_phys | 1ULL);

    /* Program Interrupter 0 (leave IE=0 until xhci_start) */
    ir0 = hc->rt_base + XHCI_IR0_BASE;
    osal_w32(ir0, XHCI_IR_ERSTSZ, 1);
    osal_w64(ir0, XHCI_IR_ERDP, hc->evt_ring_phys);
    osal_w64(ir0, XHCI_IR_ERSTBA, hc->erst_phys);
    osal_w32(ir0, XHCI_IR_IMOD, 0x000000A0u); /* 40 us moderation */
    osal_w32(ir0, XHCI_IR_IMAN, IMAN_IP);     /* clear IP, keep IE=0 */

    hc->initialized = 1;
    return XHCI_OK;

fail_nomem:
    xhci_destroy(hc);
    return XHCI_ERR_NOMEM;
}

int xhci_start(xhci_ctrl_t *hc, int enable_irq) {
    volatile uint8_t *ir0;
    uint32_t cmd, timeout;

    if (!hc || !hc->initialized) return XHCI_ERR_PARAM;
    hc->irq_enabled = enable_irq ? 1u : 0u;
    hc->hse_seen    = 0;

    ir0 = hc->rt_base + XHCI_IR0_BASE;
    if (enable_irq) {
        osal_w32(ir0, XHCI_IR_IMAN, IMAN_IP | IMAN_IE);
        cmd = USBCMD_RUN | USBCMD_INTE | USBCMD_HSEE;
    } else {
        osal_w32(ir0, XHCI_IR_IMAN, IMAN_IP);
        cmd = USBCMD_RUN;
    }

    osal_w32(hc->op_base, XHCI_OP_USBCMD, cmd);
    timeout = 500;
    while ((osal_r32(hc->op_base, XHCI_OP_USBSTS) & USBSTS_HCH) && timeout--) {
        osal_mdelay(1);
    }
    if (osal_r32(hc->op_base, XHCI_OP_USBSTS) & USBSTS_HCH) {
        osal_w32(hc->op_base, XHCI_OP_USBCMD, 0);
        osal_w32(ir0, XHCI_IR_IMAN, IMAN_IP);
        hc->irq_enabled = 0;
        return XHCI_ERR_TIMEOUT;
    }

    hc->running = 1;
    return XHCI_OK;
}

void xhci_stop(xhci_ctrl_t *hc) {
    uint32_t timeout;
    if (!hc || !hc->op_base) return;

    hc->running     = 0;
    hc->irq_enabled = 0;

    if (hc->rt_base) {
        osal_w32(hc->rt_base + XHCI_IR0_BASE, XHCI_IR_IMAN, IMAN_IP);
    }
    osal_w32(hc->op_base, XHCI_OP_USBCMD, 0);
    timeout = 500;
    while (!(osal_r32(hc->op_base, XHCI_OP_USBSTS) & USBSTS_HCH) && timeout--) {
        osal_mdelay(1);
    }
}

static void xhci_quiesce_and_clear_regs(xhci_ctrl_t *hc) {
    uint32_t sts;
    uint32_t timeout;
    if (!hc || !hc->op_base) return;

    xhci_stop(hc);
    sts = osal_r32(hc->op_base, XHCI_OP_USBSTS);
    if (sts == 0xFFFFFFFFu) return;

    /* Clear controller pointers before resetting and freeing DMA buffers */
    osal_w32(hc->op_base, XHCI_OP_CONFIG, 0);
    osal_w64(hc->op_base, XHCI_OP_DCBAAP, 0);
    osal_w64(hc->op_base, XHCI_OP_CRCR, 0);
    if (hc->rt_base) {
        volatile uint8_t *ir0 = hc->rt_base + XHCI_IR0_BASE;
        osal_w32(ir0, XHCI_IR_IMAN, IMAN_IP);
        osal_w32(ir0, XHCI_IR_ERSTSZ, 0);
        osal_w64(ir0, XHCI_IR_ERSTBA, 0);
        osal_w64(ir0, XHCI_IR_ERDP, 0);
    }
    osal_mb();

    osal_w32(hc->op_base, XHCI_OP_USBCMD, USBCMD_HCRST);
    timeout = 250;
    while ((osal_r32(hc->op_base, XHCI_OP_USBCMD) & USBCMD_HCRST) && timeout--) {
        osal_mdelay(1);
    }
    timeout = 250;
    while ((osal_r32(hc->op_base, XHCI_OP_USBSTS) & USBSTS_CNR) && timeout--) {
        osal_mdelay(1);
    }
}

void xhci_destroy(xhci_ctrl_t *hc) {
    uint32_t s, e;
    if (!hc) return;

    xhci_quiesce_and_clear_regs(hc);

    for (s = 1; s <= XHCI_MAX_SLOTS; s++) {
        xhci_device_t *dev = hc->devs[s];
        if (!dev) continue;
        for (e = 0; e < XHCI_MAX_EPS; e++) {
            xhci_ep_t *ep = &dev->eps[e];
            while (ep->td_head) {
                xhci_td_t *td = ep->td_head;
                ep->td_head = td->next;
                td->in_use = 0;
                if (td->cb) td->cb(td->cb_ctx, XHCI_COMP_DEV_GONE, 0);
            }
            ep->td_tail = NULL;
            xhci_free_ring(hc, &ep->ring);
        }
        if (dev->out_ctx) osal_dma_free(dev->out_ctx, 32u * hc->ctx_size);
        if (dev->in_ctx)  osal_dma_free(dev->in_ctx,  33u * hc->ctx_size);
        if (dev->cfg_desc) osal_free(dev->cfg_desc);
        osal_free(dev);
        hc->devs[s] = NULL;
    }

    if (hc->ctrl_scratch)  { osal_dma_free(hc->ctrl_scratch, 4096); hc->ctrl_scratch = NULL; }
    if (hc->erst)          { osal_dma_free(hc->erst, 64); hc->erst = NULL; }
    if (hc->evt_ring)      { osal_dma_free(hc->evt_ring, XHCI_EVT_TRBS * sizeof(xhci_trb_t)); hc->evt_ring = NULL; }
    xhci_free_ring(hc, &hc->cmd_ring);
    if (hc->scratch_pages) {
        for (s = 0; s < hc->scratch_count; s++) {
            if (hc->scratch_pages[s]) osal_dma_free(hc->scratch_pages[s], 4096);
        }
        osal_free(hc->scratch_pages);
        hc->scratch_pages = NULL;
        hc->scratch_count = 0;
    }
    if (hc->scratch_array) {
        size_t sz = (size_t)hc->max_scratchpads * sizeof(uint64_t);
        if (sz < 64) sz = 64;
        osal_dma_free(hc->scratch_array, sz);
        hc->scratch_array = NULL;
    }
    if (hc->dcbaa)         { osal_dma_free(hc->dcbaa, 256u * sizeof(uint64_t)); hc->dcbaa = NULL; }
    hc->dcbaa_phys    = 0;
    hc->cmd_ring_phys = 0;
    hc->evt_ring_phys = 0;
    hc->erst_phys     = 0;
    hc->initialized   = 0;
}

void xhci_set_yield_cb(xhci_ctrl_t *hc, xhci_yield_cb_t cb, void *ctx) {
    if (!hc) return;
    hc->yield_cb  = cb;
    hc->yield_ctx = ctx;
}

void xhci_set_dma_lock_cb(xhci_ctrl_t *hc,
                          xhci_alloc_unlock_cb_t unlock_cb,
                          xhci_alloc_relock_cb_t relock_cb,
                          void *ctx)
{
    if (!hc) return;
    hc->alloc_unlock_cb = unlock_cb;
    hc->alloc_relock_cb = relock_cb;
    hc->alloc_lock_ctx  = ctx;
}

/* ---- Interrupt / Event Ring Handling ------------------------------------ */

int xhci_ack_irq(xhci_ctrl_t *hc) {
    uint32_t sts;
    volatile uint8_t *ir0;
    if (!hc || !hc->running || !hc->op_base) return 0;

    sts = osal_r32(hc->op_base, XHCI_OP_USBSTS);
    if (sts == 0xFFFFFFFFu) {
        hc->running     = 0;
        hc->irq_enabled = 0;
        hc->hse_seen    = 1;
        return 0;
    }
    if (!(sts & (USBSTS_EINT | USBSTS_PCD | USBSTS_HSE))) {
        return 0;
    }

    ir0 = hc->rt_base + XHCI_IR0_BASE;
    if (sts & USBSTS_HSE) {
        hc->hse_seen    = 1;
        hc->running     = 0;
        hc->irq_enabled = 0;
        osal_w32(hc->op_base, XHCI_OP_USBCMD, 0);
        osal_w32(hc->op_base, XHCI_OP_USBSTS, sts & (USBSTS_EINT | USBSTS_PCD | USBSTS_HSE));
        osal_w32(ir0, XHCI_IR_IMAN, IMAN_IP);
        return 1;
    }

    /* Acknowledge EINT/PCD (W1C) and mask interrupter 0 until DPC drains events */
    osal_w32(hc->op_base, XHCI_OP_USBSTS, sts & (USBSTS_EINT | USBSTS_PCD));
    osal_w32(ir0, XHCI_IR_IMAN, IMAN_IP); /* clears IP (RW1C) and sets IE=0 */
    return 1;
}

static uint32_t sum_trb_lengths(xhci_ep_t *ep, uint32_t start_idx, uint32_t end_excl) {
    uint32_t sum = 0;
    uint32_t idx = start_idx;
    uint32_t guard = XHCI_RING_USABLE;

    while (idx != end_excl && guard--) {
        sum += (ep->ring[idx].status & 0x1FFFFu);
        idx++;
        if (idx >= XHCI_RING_USABLE) idx = 0;
    }
    return sum;
}

static void complete_td(xhci_ep_t *ep, xhci_td_t *td, uint8_t comp_code, uint32_t actual_len) {
    xhci_xfer_cb_t cb = td->cb;
    void *ctx = td->cb_ctx;

    /* Pop from head of ep->td_head; advance ep->deq only when completing the head TD */
    if (ep->td_head == td) {
        ep->td_head = td->next;
        if (!ep->td_head) ep->td_tail = NULL;
        ep->deq = td->last_idx + 1u;
        if (ep->deq >= XHCI_RING_USABLE) ep->deq = 0;
    } else {
        xhci_td_t *prev = ep->td_head;
        while (prev && prev->next != td) prev = prev->next;
        if (prev) {
            prev->next = td->next;
            if (ep->td_tail == td) ep->td_tail = prev;
        }
    }

    td->next   = NULL;
    td->in_use = 0;

    if (cb) cb(ctx, comp_code, actual_len);
}

static void handle_transfer_event(xhci_ctrl_t *hc, const xhci_trb_t *evt) {
    uint8_t  slot_id   = (uint8_t)((evt->ctrl >> 24) & 0xFFu);
    uint8_t  dci       = (uint8_t)((evt->ctrl >> 16) & 0x1Fu);
    uint8_t  comp_code = (uint8_t)((evt->status >> 24) & 0xFFu);
    uint32_t residual  = evt->status & 0xFFFFFFu;
    uint64_t trb_phys  = ((uint64_t)evt->param_hi << 32) | evt->param_lo;
    xhci_device_t *dev;
    xhci_ep_t *ep;
    xhci_td_t *td;
    uint32_t idx;

    if (slot_id == 0 || slot_id > XHCI_MAX_SLOTS || dci == 0 || dci > XHCI_MAX_EPS) return;
    dev = hc->devs[slot_id];
    if (!dev || !dev->in_use) return;
    ep = &dev->eps[dci - 1u];
    if (!ep->ring) return;

    /* Ignore Stop Endpoint notifications (handled when Stop EP command completes) */
    if (comp_code == XHCI_COMP_STOPPED ||
        comp_code == XHCI_COMP_STOPPED_LEN_INV ||
        comp_code == XHCI_COMP_STOPPED_SHORT_PKT) {
        return;
    }

    td = ep->td_head;
    if (!td) return;

    /* Compute TRB index on this ring (no 64-bit division: 16 bytes/TRB -> >> 4) */
    if (trb_phys < ep->ring_phys ||
        trb_phys >= ep->ring_phys + (uint64_t)XHCI_RING_TRBS * sizeof(xhci_trb_t)) {
        return;
    }
    idx = (uint32_t)((trb_phys - ep->ring_phys) >> 4);
    if (idx >= XHCI_RING_USABLE) return;

    /* Walk past any earlier TDs if somehow skipped? Normally idx is inside td_head */
    if (!ring_idx_in_td(idx, td->first_idx, td->last_idx)) {
        /* Try to find matching TD in list */
        xhci_td_t *scan = td->next;
        while (scan && !ring_idx_in_td(idx, scan->first_idx, scan->last_idx)) {
            scan = scan->next;
        }
        if (!scan) return;
        td = scan;
    }

    if (td->is_ctrl) {
        /* Control TD: first_idx = Setup, (first+1..last-1) = Data, last_idx = Status */
        if (comp_code == XHCI_COMP_SHORT_PACKET && idx != td->last_idx) {
            uint32_t data_start = td->first_idx + 1u;
            uint32_t trb_len = ep->ring[idx].status & 0x1FFFFu;
            uint32_t before;
            if (data_start >= XHCI_RING_USABLE) data_start = 0;
            before = sum_trb_lengths(ep, data_start, idx);
            td->xfer_len = before + ((residual <= trb_len) ? (trb_len - residual) : 0u);
            td->short_pkt_seen = 1;
            /* Wait for Status TRB IOC event */
            return;
        }
        if (comp_code == XHCI_COMP_SUCCESS || comp_code == XHCI_COMP_SHORT_PACKET) {
            uint32_t actual = td->short_pkt_seen ? td->xfer_len : td->total_len;
            complete_td(ep, td, XHCI_COMP_SUCCESS, actual);
            return;
        }
        /* Error (STALL / USB_TX_ERR / etc.): EP0 halts on error */
        ep->halted = 1;
        complete_td(ep, td, comp_code, td->xfer_len);
        return;
    }

    /* Bulk / Interrupt TD */
    if (comp_code == XHCI_COMP_SHORT_PACKET) {
        uint32_t trb_len = ep->ring[idx].status & 0x1FFFFu;
        uint32_t before  = sum_trb_lengths(ep, td->first_idx, idx);
        uint32_t got     = before + ((residual <= trb_len) ? (trb_len - residual) : 0u);

        if (idx != td->last_idx) {
            /* Mid-TD short packet: record length and wait for IOC on last_idx */
            td->xfer_len = got;
            td->short_pkt_seen = 1;
            return;
        }
        /* Short packet on the last TRB (or single-TRB TD) */
        if (!td->short_pkt_seen) {
            td->xfer_len = got;
        }
        complete_td(ep, td, XHCI_COMP_SHORT_PACKET, td->xfer_len);
        return;
    }

    if (comp_code == XHCI_COMP_SUCCESS) {
        if (idx == td->last_idx) {
            uint32_t actual = td->short_pkt_seen ? td->xfer_len : td->total_len;
            uint8_t final_cc = td->short_pkt_seen ? XHCI_COMP_SHORT_PACKET : XHCI_COMP_SUCCESS;
            complete_td(ep, td, final_cc, actual);
        }
        return;
    }

    /* Error condition (STALL, USB_TX_ERR, BABBLE, DATA_BUF_ERR, SPLIT_TX_ERR, ...) */
    ep->halted = 1;
    if (!td->short_pkt_seen) {
        uint32_t trb_len = ep->ring[idx].status & 0x1FFFFu;
        uint32_t before  = sum_trb_lengths(ep, td->first_idx, idx);
        td->xfer_len = before + ((residual <= trb_len) ? (trb_len - residual) : 0u);
    }
    complete_td(ep, td, comp_code, td->xfer_len);
}

static void handle_cmd_complete_event(xhci_ctrl_t *hc, const xhci_trb_t *evt) {
    uint64_t cmd_phys  = ((uint64_t)evt->param_hi << 32) | evt->param_lo;
    uint8_t  comp_code = (uint8_t)((evt->status >> 24) & 0xFFu);
    uint8_t  slot_id   = (uint8_t)((evt->ctrl >> 24) & 0xFFu);
    uint32_t i;

    for (i = 0; i < XHCI_MAX_PENDING_CMDS; i++) {
        if (hc->pending_cmds[i].in_use && hc->pending_cmds[i].trb_phys == cmd_phys) {
            xhci_cmd_cb_t cb = hc->pending_cmds[i].cb;
            void *ctx        = hc->pending_cmds[i].cb_ctx;
            hc->pending_cmds[i].in_use = 0;
            if (cb) cb(ctx, comp_code, slot_id);
            return;
        }
    }
}

uint32_t xhci_handle_events(xhci_ctrl_t *hc) {
    uint32_t count = 0;
    volatile uint8_t *ir0;
    uint64_t erdp;

    if (!hc || !hc->initialized || !hc->evt_ring) return 0;

    if (hc->hse_seen) {
        uint32_t i, s, e;
        for (i = 0; i < XHCI_MAX_PENDING_CMDS; i++) {
            if (hc->pending_cmds[i].in_use) {
                xhci_cmd_cb_t cb = hc->pending_cmds[i].cb;
                void *ctx = hc->pending_cmds[i].cb_ctx;
                hc->pending_cmds[i].cb     = NULL;
                hc->pending_cmds[i].cb_ctx = NULL;
                hc->pending_cmds[i].in_use = 0;
                if (cb) cb(ctx, XHCI_COMP_USB_TX_ERR, 0);
            }
        }
        for (s = 1; s <= XHCI_MAX_SLOTS; s++) {
            xhci_device_t *dev = hc->devs[s];
            if (!dev) continue;
            for (e = 0; e < XHCI_MAX_EPS; e++) {
                xhci_ep_t *ep = &dev->eps[e];
                while (ep->td_head) {
                    complete_td(ep, ep->td_head, XHCI_COMP_DEV_GONE, 0);
                }
            }
        }
        return 0;
    }

    while (count < XHCI_EVT_TRBS) {
        xhci_trb_t evt = hc->evt_ring[hc->evt_deq];
        uint8_t cycle  = (uint8_t)(evt.ctrl & TRB_CYCLE);
        uint32_t type;

        if (cycle != hc->evt_ccs) break;
        osal_mb();

        type = TRB_GET_TYPE(evt.ctrl);
        hc->evt_deq++;
        if (hc->evt_deq >= XHCI_EVT_TRBS) {
            hc->evt_deq = 0;
            hc->evt_ccs ^= 1u;
        }
        hc->events_processed++;
        count++;

        if (type == TRB_TYPE_TRANSFER_EVT) {
            handle_transfer_event(hc, &evt);
        } else if (type == TRB_TYPE_CMD_COMPLETE) {
            handle_cmd_complete_event(hc, &evt);
        } else if (type == TRB_TYPE_PORT_CHANGE) {
            hc->port_change_seen = 1;
        }
    }

    ir0  = hc->rt_base + XHCI_IR0_BASE;
    erdp = hc->evt_ring_phys + (uint64_t)hc->evt_deq * sizeof(xhci_trb_t);
    osal_w64(ir0, XHCI_IR_ERDP, erdp | ERDP_EHB);

    if (hc->irq_enabled) {
        /* Re-enable IE without clearing IP (IP is RW1C, writing 0 preserves it) */
        osal_w32(ir0, XHCI_IR_IMAN, IMAN_IE);
    }

    return count;
}

uint32_t xhci_get_frame_number(xhci_ctrl_t *hc) {
    if (!hc || !hc->rt_base) return 0;
    /* MFINDEX counts 125us microframes; shift >> 3 gives 1ms USB frame number */
    return (osal_r32(hc->rt_base, XHCI_RT_MFINDEX) & 0x3FFFu) >> 3;
}

uint32_t xhci_read_portsc(xhci_ctrl_t *hc, uint8_t port_idx) {
    if (!hc || !hc->op_base || port_idx >= hc->max_ports) return 0;
    return osal_r32(hc->op_base, XHCI_OP_PORTSC(port_idx));
}

/* ---- Transfer Submission (Async + 4KB Page Splitting) ------------------- */

static xhci_td_t *alloc_td(xhci_ep_t *ep) {
    uint32_t i;
    for (i = 0; i < XHCI_MAX_TDS_PER_EP; i++) {
        if (!ep->td_pool[i].in_use) {
            memset(&ep->td_pool[i], 0, sizeof(xhci_td_t));
            ep->td_pool[i].in_use = 1;
            return &ep->td_pool[i];
        }
    }
    return NULL;
}

static void enqueue_td_list(xhci_ep_t *ep, xhci_td_t *td) {
    td->next = NULL;
    if (!ep->td_tail) {
        ep->td_head = ep->td_tail = td;
    } else {
        ep->td_tail->next = td;
        ep->td_tail = td;
    }
}

/* Count how many 4KB-page-split TRBs a buffer of length len requires */
static uint32_t count_buf_trbs(const void *buf, uint32_t len) {
    uint32_t n = 0;
    uintptr_t p = (uintptr_t)buf;
    if (len == 0) return 0;
    while (len > 0) {
        uint32_t chunk = 4096u - (uint32_t)(p & 0xFFFu);
        if (chunk > len) chunk = len;
        p   += chunk;
        len -= chunk;
        n++;
    }
    return n;
}

/* Compute xHCI 1.0+ TD Size field (bits 21:17 of status) using 32-bit math only */
static uint32_t calc_td_size(uint32_t rem_bytes, uint16_t max_pkt, int is_last) {
    uint32_t pkts;
    if (is_last || rem_bytes == 0) return 0;
    if (max_pkt == 0) max_pkt = 8;
    pkts = (rem_bytes + (uint32_t)max_pkt - 1u) / (uint32_t)max_pkt;
    if (pkts > 31u) pkts = 31u;
    return pkts << 17;
}

/* Advance ring enqueue by 1, updating Link TRB if wrapping */
static void ring_advance_enq(xhci_ep_t *ep, int chain) {
    ep->enq++;
    if (ep->enq >= XHCI_RING_USABLE) {
        xhci_trb_t *link = &ep->ring[XHCI_RING_USABLE];
        link->param_lo = (uint32_t)(ep->ring_phys & 0xFFFFFFFFULL);
        link->param_hi = (uint32_t)(ep->ring_phys >> 32);
        link->status   = 0;
        osal_mb();
        link->ctrl     = TRB_TYPE(TRB_TYPE_LINK) | TRB_TC |
                         (chain ? TRB_CHAIN : 0u) | (ep->pcs ? TRB_CYCLE : 0u);
        ep->enq        = 0;
        ep->pcs       ^= 1u;
    }
}

int xhci_submit_control(xhci_ctrl_t *hc, uint8_t slot_id,
                        const usb_setup_pkt_t *setup,
                        void *data, uint32_t len,
                        xhci_xfer_cb_t cb, void *cb_ctx,
                        xhci_td_t **out_td)
{
    xhci_device_t *dev;
    xhci_ep_t *ep;
    xhci_td_t *td;
    uint32_t data_trbs, total_trbs;
    uint32_t first_idx, first_ctrl;
    uint32_t setup_lo, setup_hi, trt;
    int dir_in;

    if (!hc || !hc->running || !setup || slot_id == 0 || slot_id > XHCI_MAX_SLOTS) {
        return XHCI_ERR_PARAM;
    }
    dev = hc->devs[slot_id];
    if (!dev || !dev->in_use) return XHCI_ERR_NO_DEV;
    ep = &dev->eps[0]; /* EP0 = DCI 1 */
    if (!ep->ring || !ep->configured) return XHCI_ERR_PARAM;
    if (ep->halted) return XHCI_ERR_STALL;

    if (len > 0 && !data) return XHCI_ERR_PARAM;
    data_trbs  = count_buf_trbs(data, len);
    total_trbs = 2u + data_trbs; /* Setup + Data(s) + Status */

    if (ring_free_trbs(ep->enq, ep->deq) < total_trbs) {
        return XHCI_ERR_RING_FULL;
    }

    td = alloc_td(ep);
    if (!td) return XHCI_ERR_RING_FULL;

    dir_in = (setup->bmRequestType & 0x80u) != 0;
    if (len == 0) {
        trt = TRB_TRT_NONE;
    } else {
        trt = dir_in ? TRB_TRT_IN : TRB_TRT_OUT;
    }

    setup_lo = (uint32_t)setup->bmRequestType |
               ((uint32_t)setup->bRequest << 8) |
               ((uint32_t)setup->wValue << 16);
    setup_hi = (uint32_t)setup->wIndex |
               ((uint32_t)setup->wLength << 16);

    first_idx = ep->enq;
    td->first_idx = first_idx;
    td->trb_count = total_trbs;
    td->total_len = len;
    td->is_ctrl   = 1;
    td->dci       = 1;
    td->slot_id   = slot_id;
    td->cb        = cb;
    td->cb_ctx    = cb_ctx;

    /* 1) Setup Stage TRB (write with inverted cycle bit first, flip last) */
    first_ctrl = TRB_TYPE(TRB_TYPE_SETUP) | TRB_IDT | trt | (ep->pcs ? TRB_CYCLE : 0u);
    ep->ring[first_idx].param_lo = setup_lo;
    ep->ring[first_idx].param_hi = setup_hi;
    ep->ring[first_idx].status   = 8u; /* Setup packet is always 8 bytes */
    ep->ring[first_idx].ctrl     = first_ctrl ^ TRB_CYCLE;
    ring_advance_enq(ep, 0);

    /* 2) Optional Data Stage TRB(s), split at 4KB page boundaries */
    if (len > 0) {
        const uint8_t *p = (const uint8_t *)data;
        uint32_t rem = len;
        uint32_t k = 0;

        while (rem > 0) {
            uint32_t chunk = 4096u - (uint32_t)((uintptr_t)p & 0xFFFu);
            uint64_t phys;
            uint32_t c;
            int is_last_data;

            if (chunk > rem) chunk = rem;
            phys = osal_virt_to_phys(p);
            rem -= chunk;
            is_last_data = (rem == 0);

            if (k == 0) {
                c = TRB_TYPE(TRB_TYPE_DATA) | (dir_in ? TRB_DIR_IN : 0u);
            } else {
                c = TRB_TYPE(TRB_TYPE_NORMAL);
            }
            if (!is_last_data) c |= TRB_CHAIN;
            if (dir_in)        c |= TRB_ISP;
            c |= (ep->pcs ? TRB_CYCLE : 0u);

            ep->ring[ep->enq].param_lo = (uint32_t)(phys & 0xFFFFFFFFULL);
            ep->ring[ep->enq].param_hi = (uint32_t)(phys >> 32);
            ep->ring[ep->enq].status   = chunk | calc_td_size(rem, ep->max_packet, is_last_data);
            osal_mb();
            ep->ring[ep->enq].ctrl     = c;

            ring_advance_enq(ep, !is_last_data);
            p += chunk;
            k++;
        }
    }

    /* 3) Status Stage TRB (DIR opposite of Data stage; IN if no data) */
    td->last_idx = ep->enq;
    {
        uint32_t status_dir = (len > 0 && dir_in) ? 0u : TRB_DIR_IN;
        ep->ring[ep->enq].param_lo = 0;
        ep->ring[ep->enq].param_hi = 0;
        ep->ring[ep->enq].status   = 0;
        osal_mb();
        ep->ring[ep->enq].ctrl     = TRB_TYPE(TRB_TYPE_STATUS) | status_dir |
                                     TRB_IOC | (ep->pcs ? TRB_CYCLE : 0u);
        ring_advance_enq(ep, 0);
    }

    enqueue_td_list(ep, td);
    if (out_td) *out_td = td;

    /* Commit first TRB cycle bit and ring EP0 doorbell (target = 1) */
    osal_mb();
    ep->ring[first_idx].ctrl = first_ctrl;
    xhci_ring_db(hc, slot_id, 1);
    return XHCI_OK;
}

int xhci_submit_transfer(xhci_ctrl_t *hc, uint8_t slot_id, uint8_t dci,
                         void *data, uint32_t len, int is_in,
                         xhci_xfer_cb_t cb, void *cb_ctx,
                         xhci_td_t **out_td)
{
    xhci_device_t *dev;
    xhci_ep_t *ep;
    xhci_td_t *td;
    uint32_t ntrbs, first_idx, first_ctrl = 0;

    if (!hc || !hc->running || slot_id == 0 || slot_id > XHCI_MAX_SLOTS ||
        dci < 2 || dci > XHCI_MAX_EPS) {
        return XHCI_ERR_PARAM;
    }
    dev = hc->devs[slot_id];
    if (!dev || !dev->in_use) return XHCI_ERR_NO_DEV;
    ep = &dev->eps[dci - 1u];
    if (!ep->ring || !ep->configured) return XHCI_ERR_PARAM;
    if (ep->halted) return XHCI_ERR_STALL;
    if (len > 0 && !data) return XHCI_ERR_PARAM;

    ntrbs = (len == 0) ? 1u : count_buf_trbs(data, len);
    if (ring_free_trbs(ep->enq, ep->deq) < ntrbs) {
        return XHCI_ERR_RING_FULL;
    }

    td = alloc_td(ep);
    if (!td) return XHCI_ERR_RING_FULL;

    first_idx = ep->enq;
    td->first_idx = first_idx;
    td->trb_count = ntrbs;
    td->total_len = len;
    td->is_ctrl   = 0;
    td->dci       = dci;
    td->slot_id   = slot_id;
    td->cb        = cb;
    td->cb_ctx    = cb_ctx;

    if (len == 0) {
        /* Zero-Length Packet (ZLP) */
        first_ctrl = TRB_TYPE(TRB_TYPE_NORMAL) | TRB_IOC |
                     (is_in ? TRB_ISP : 0u) | (ep->pcs ? TRB_CYCLE : 0u);
        td->last_idx = first_idx;
        ep->ring[first_idx].param_lo = 0;
        ep->ring[first_idx].param_hi = 0;
        ep->ring[first_idx].status   = 0;
        ep->ring[first_idx].ctrl     = first_ctrl ^ TRB_CYCLE;
        ring_advance_enq(ep, 0);
    } else {
        const uint8_t *p = (const uint8_t *)data;
        uint32_t rem = len;
        uint32_t k = 0;

        while (rem > 0) {
            uint32_t chunk = 4096u - (uint32_t)((uintptr_t)p & 0xFFFu);
            uint64_t phys;
            uint32_t c;
            int is_last;

            if (chunk > rem) chunk = rem;
            phys = osal_virt_to_phys(p);
            rem -= chunk;
            is_last = (rem == 0);

            c = TRB_TYPE(TRB_TYPE_NORMAL) | (ep->pcs ? TRB_CYCLE : 0u);
            if (is_in)   c |= TRB_ISP;
            if (!is_last) c |= TRB_CHAIN;
            else          c |= TRB_IOC;

            ep->ring[ep->enq].param_lo = (uint32_t)(phys & 0xFFFFFFFFULL);
            ep->ring[ep->enq].param_hi = (uint32_t)(phys >> 32);
            ep->ring[ep->enq].status   = chunk | calc_td_size(rem, ep->max_packet, is_last);
            if (k == 0) {
                first_ctrl = c;
                ep->ring[ep->enq].ctrl = c ^ TRB_CYCLE;
            } else {
                osal_mb();
                ep->ring[ep->enq].ctrl = c;
            }
            if (is_last) td->last_idx = ep->enq;

            ring_advance_enq(ep, !is_last);
            p += chunk;
            k++;
        }
    }

    enqueue_td_list(ep, td);
    if (out_td) *out_td = td;

    osal_mb();
    ep->ring[first_idx].ctrl = first_ctrl;
    xhci_ring_db(hc, slot_id, dci);
    return XHCI_OK;
}

/* ---- Synchronous Transfer Helpers --------------------------------------- */

typedef struct xhci_sync_xfer_state {
    volatile uint8_t done;
    uint8_t          comp_code;
    uint32_t         actual_len;
} xhci_sync_xfer_state_t;

static void xhci_sync_xfer_cb(void *ctx, uint8_t comp_code, uint32_t actual_len) {
    xhci_sync_xfer_state_t *st = (xhci_sync_xfer_state_t *)ctx;
    st->comp_code  = comp_code;
    st->actual_len = actual_len;
    st->done       = 1;
}

int xhci_control_xfer_sync(xhci_ctrl_t *hc, uint8_t slot_id,
                           uint8_t bmRequestType, uint8_t bRequest,
                           uint16_t wValue, uint16_t wIndex,
                           void *data, uint16_t wLength,
                           uint32_t *actual_len, uint8_t *comp_code,
                           uint32_t timeout_ms)
{
    usb_setup_pkt_t setup;
    xhci_sync_xfer_state_t st;
    xhci_td_t *td = NULL;
    uint32_t budget_us = timeout_ms * 1000u;
    uint32_t elapsed_us = 0u;
    int rc;

    setup.bmRequestType = bmRequestType;
    setup.bRequest      = bRequest;
    setup.wValue        = wValue;
    setup.wIndex        = wIndex;
    setup.wLength       = wLength;

    memset(&st, 0, sizeof(st));
    rc = xhci_submit_control(hc, slot_id, &setup, data, wLength, xhci_sync_xfer_cb, &st, &td);
    if (rc != XHCI_OK) return rc;

    while (!st.done && elapsed_us < budget_us) {
        elapsed_us += xhci_wait_step(hc, 100);
    }

    if (!st.done) {
        /* Detach stack-local callback context before attempting cancellation */
        if (td && td->in_use && td->cb_ctx == &st) {
            td->cb        = NULL;
            td->cb_ctx    = NULL;
            td->cancelled = 1;
            xhci_cancel_td(hc, td);
        }
        if (actual_len) *actual_len = 0;
        if (comp_code)  *comp_code  = XHCI_COMP_TIMEOUT;
        return XHCI_ERR_TIMEOUT;
    }

    if (actual_len) *actual_len = st.actual_len;
    if (comp_code)  *comp_code  = st.comp_code;

    if (st.comp_code == XHCI_COMP_STALL) {
        /* Automatically recover EP0 from STALL so subsequent control requests work */
        xhci_reset_endpoint(hc, slot_id, 1);
        return XHCI_ERR_STALL;
    }
    if (st.comp_code == XHCI_COMP_SUCCESS || st.comp_code == XHCI_COMP_SHORT_PACKET) {
        return XHCI_OK;
    }
    /* Recover EP0 on other hard transfer errors too */
    xhci_reset_endpoint(hc, slot_id, 1);
    return XHCI_ERR_IO;
}

int xhci_bulk_int_xfer_sync(xhci_ctrl_t *hc, uint8_t slot_id, uint8_t dci,
                            void *data, uint32_t len, int is_in,
                            uint32_t *actual_len, uint8_t *comp_code,
                            uint32_t timeout_ms)
{
    xhci_sync_xfer_state_t st;
    xhci_td_t *td = NULL;
    uint32_t budget_us = timeout_ms * 1000u;
    uint32_t elapsed_us = 0u;
    int rc;

    memset(&st, 0, sizeof(st));
    rc = xhci_submit_transfer(hc, slot_id, dci, data, len, is_in, xhci_sync_xfer_cb, &st, &td);
    if (rc != XHCI_OK) return rc;

    while (!st.done && elapsed_us < budget_us) {
        elapsed_us += xhci_wait_step(hc, 100);
    }

    if (!st.done) {
        /* Detach stack-local callback context before attempting cancellation */
        if (td && td->in_use && td->cb_ctx == &st) {
            td->cb        = NULL;
            td->cb_ctx    = NULL;
            td->cancelled = 1;
            xhci_cancel_td(hc, td);
        }
        if (actual_len) *actual_len = 0;
        if (comp_code)  *comp_code  = XHCI_COMP_TIMEOUT;
        return XHCI_ERR_TIMEOUT;
    }

    if (actual_len) *actual_len = st.actual_len;
    if (comp_code)  *comp_code  = st.comp_code;

    if (st.comp_code == XHCI_COMP_SUCCESS || st.comp_code == XHCI_COMP_SHORT_PACKET) {
        return XHCI_OK;
    }
    if (st.comp_code == XHCI_COMP_STALL) {
        return XHCI_ERR_STALL;
    }
    return XHCI_ERR_IO;
}

/* ---- Endpoint Reset, Stop & Cancel -------------------------------------- */

int xhci_reset_endpoint(xhci_ctrl_t *hc, uint8_t slot_id, uint8_t dci) {
    xhci_device_t *dev;
    xhci_ep_t *ep;
    uint32_t state;
    uint8_t comp = 0;
    uint64_t new_deq;
    int rc;

    if (!hc || !hc->running || slot_id == 0 || slot_id > XHCI_MAX_SLOTS ||
        dci == 0 || dci > XHCI_MAX_EPS) {
        return XHCI_ERR_PARAM;
    }
    dev = hc->devs[slot_id];
    if (!dev || !dev->in_use) return XHCI_ERR_NO_DEV;
    ep = &dev->eps[dci - 1u];
    if (!ep->ring || !ep->configured) return XHCI_ERR_PARAM;

    osal_mb();
    state = out_ep_ctx(hc, dev, dci)->ep_info & EP_STATE_MASK;
    if (state == EP_STATE_DISABLED) {
        return XHCI_ERR_PARAM;
    }

    /* 1) If halted, issue Reset Endpoint; if running, Stop Endpoint first */
    if (state == EP_STATE_HALTED || ep->halted) {
        rc = xhci_cmd_sync(hc, 0, 0, 0,
                           TRB_TYPE(TRB_TYPE_RESET_EP) | ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16),
                           &comp, NULL, 1000);
        if (rc != XHCI_OK) {
            osal_mb();
            state = out_ep_ctx(hc, dev, dci)->ep_info & EP_STATE_MASK;
            if (comp == XHCI_COMP_CTX_STATE_ERR && state == EP_STATE_RUNNING) {
                /* Fall through into EP_STATE_RUNNING stop below */
            } else if (comp == XHCI_COMP_CTX_STATE_ERR &&
                       (state == EP_STATE_STOPPED || state == EP_STATE_ERROR)) {
                /* Already stopped */
            } else {
                return rc;
            }
        }
    }

    if (state == EP_STATE_RUNNING) {
        rc = xhci_cmd_sync(hc, 0, 0, 0,
                           TRB_TYPE(TRB_TYPE_STOP_EP) | ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16),
                           &comp, NULL, 1000);
        xhci_handle_events(hc);
        osal_mb();
        state = out_ep_ctx(hc, dev, dci)->ep_info & EP_STATE_MASK;
        if (state == EP_STATE_HALTED) {
            rc = xhci_cmd_sync(hc, 0, 0, 0,
                               TRB_TYPE(TRB_TYPE_RESET_EP) | ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16),
                               &comp, NULL, 1000);
            if (rc != XHCI_OK) {
                return rc;
            }
        } else if (state != EP_STATE_STOPPED && state != EP_STATE_ERROR) {
            return (rc != XHCI_OK) ? rc : XHCI_ERR_IO;
        }
    }

    /* 2) Set TR Dequeue Pointer to current enq with current pcs */
    new_deq = (ep->ring_phys + (uint64_t)ep->enq * sizeof(xhci_trb_t)) | (uint64_t)ep->pcs;
    rc = xhci_cmd_sync(hc, (uint32_t)(new_deq & 0xFFFFFFFFULL), (uint32_t)(new_deq >> 32), 0,
                       TRB_TYPE(TRB_TYPE_SET_DEQ) | ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16),
                       &comp, NULL, 1000);
    if (rc != XHCI_OK) {
        return rc;
    }

    ep->deq    = ep->enq;
    ep->halted = 0;

    /* Complete any remaining queued TDs as cancelled */
    while (ep->td_head) {
        xhci_td_t *td = ep->td_head;
        complete_td(ep, td, XHCI_COMP_CANCELLED, 0);
    }

    return XHCI_OK;
}

int xhci_stop_endpoint(xhci_ctrl_t *hc, uint8_t slot_id, uint8_t dci) {
    xhci_device_t *dev;
    xhci_ep_t *ep;
    xhci_ep_ctx_t *oep;
    uint32_t state;
    uint8_t comp = 0;
    uint64_t new_deq;
    int rc = XHCI_OK;

    if (!hc || !hc->running || slot_id == 0 || slot_id > XHCI_MAX_SLOTS ||
        dci == 0 || dci > XHCI_MAX_EPS) {
        return XHCI_ERR_PARAM;
    }
    dev = hc->devs[slot_id];
    if (!dev || !dev->in_use) return XHCI_ERR_NO_DEV;
    ep = &dev->eps[dci - 1u];
    if (!ep->ring || !ep->configured) return XHCI_ERR_PARAM;

    oep = out_ep_ctx(hc, dev, dci);
    osal_mb();
    state = oep->ep_info & EP_STATE_MASK;
    if (state == EP_STATE_DISABLED) {
        return XHCI_ERR_PARAM;
    }

    if (state == EP_STATE_HALTED || ep->halted) {
        return xhci_reset_endpoint(hc, slot_id, dci);
    }

    if (state == EP_STATE_RUNNING) {
        rc = xhci_cmd_sync(hc, 0, 0, 0,
                           TRB_TYPE(TRB_TYPE_STOP_EP) | ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16),
                           &comp, NULL, 1000);
        /* Drain any pending Stopped transfer events */
        xhci_handle_events(hc);
        osal_mb();
        state = oep->ep_info & EP_STATE_MASK;
        if (state == EP_STATE_HALTED || ep->halted) {
            return xhci_reset_endpoint(hc, slot_id, dci);
        }
        if (state != EP_STATE_STOPPED && state != EP_STATE_ERROR) {
            return (rc != XHCI_OK) ? rc : XHCI_ERR_IO;
        }
    }

    /* Advance hardware dequeue pointer to software enq */
    new_deq = (ep->ring_phys + (uint64_t)ep->enq * sizeof(xhci_trb_t)) | (uint64_t)ep->pcs;
    rc = xhci_cmd_sync(hc, (uint32_t)(new_deq & 0xFFFFFFFFULL), (uint32_t)(new_deq >> 32), 0,
                       TRB_TYPE(TRB_TYPE_SET_DEQ) | ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16),
                       &comp, NULL, 1000);
    if (rc != XHCI_OK) {
        return rc;
    }

    ep->deq    = ep->enq;
    ep->halted = 0;

    while (ep->td_head) {
        xhci_td_t *td = ep->td_head;
        complete_td(ep, td, XHCI_COMP_CANCELLED, 0);
    }

    return XHCI_OK;
}

int xhci_cancel_td(xhci_ctrl_t *hc, xhci_td_t *td) {
    xhci_device_t *dev;
    xhci_ep_t *ep;
    xhci_ep_ctx_t *oep;
    uint32_t state, idx;
    uint8_t comp = 0;
    int rc = XHCI_OK;

    if (!hc || !td || !td->in_use) return XHCI_ERR_PARAM;
    if (td->slot_id == 0 || td->slot_id > XHCI_MAX_SLOTS || td->dci == 0 || td->dci > XHCI_MAX_EPS) {
        return XHCI_ERR_PARAM;
    }
    dev = hc->devs[td->slot_id];
    if (!dev || !dev->in_use) return XHCI_ERR_NO_DEV;
    ep = &dev->eps[td->dci - 1u];
    if (!ep->ring) return XHCI_ERR_PARAM;

    /* If this is the only TD on the endpoint, stop & advance dequeue cleanly */
    if (ep->td_head == td && ep->td_tail == td) {
        return xhci_stop_endpoint(hc, td->slot_id, td->dci);
    }

    /* Multiple TDs queued: stop endpoint, turn this TD's TRBs into NOOPs */
    oep = out_ep_ctx(hc, dev, td->dci);
    osal_mb();
    state = oep->ep_info & EP_STATE_MASK;
    if (state == EP_STATE_DISABLED) {
        return XHCI_ERR_PARAM;
    }
    if (state == EP_STATE_HALTED || ep->halted) {
        return xhci_reset_endpoint(hc, td->slot_id, td->dci);
    }
    if (state == EP_STATE_RUNNING) {
        rc = xhci_cmd_sync(hc, 0, 0, 0,
                           TRB_TYPE(TRB_TYPE_STOP_EP) | ((uint32_t)td->slot_id << 24) | ((uint32_t)td->dci << 16),
                           &comp, NULL, 1000);
        xhci_handle_events(hc);
        /* Hardware may have completed this TD right before STOP_EP took effect */
        if (!td->in_use) {
            if (ep->td_head && !ep->halted) {
                xhci_ring_db(hc, dev->slot_id, ep->td_head->dci);
            }
            return XHCI_OK;
        }
        osal_mb();
        state = oep->ep_info & EP_STATE_MASK;
        if (state == EP_STATE_HALTED || ep->halted) {
            return xhci_reset_endpoint(hc, td->slot_id, td->dci);
        }
        if (state != EP_STATE_STOPPED && state != EP_STATE_ERROR) {
            return (rc != XHCI_OK) ? rc : XHCI_ERR_IO;
        }
    }

    /* Replace all TRBs of this TD with NO-OP TRBs preserving cycle bit */
    idx = td->first_idx;
    for (;;) {
        uint32_t cyc = ep->ring[idx].ctrl & TRB_CYCLE;
        ep->ring[idx].param_lo = 0;
        ep->ring[idx].param_hi = 0;
        ep->ring[idx].status   = 0;
        ep->ring[idx].ctrl     = TRB_TYPE(TRB_TYPE_TR_NOOP) | cyc;
        if (idx == td->last_idx) break;
        idx++;
        if (idx >= XHCI_RING_USABLE) idx = 0;
    }

    /* If this TD was at the head, advance hardware TR Dequeue Pointer past it */
    if (ep->td_head == td) {
        uint32_t next_idx = td->last_idx + 1u;
        uint8_t next_pcs;
        uint64_t new_deq;
        if (next_idx >= XHCI_RING_USABLE) next_idx = 0;
        /* Cycle bit expected at next_idx: same as the TRB currently stored at next_idx (next TD's first TRB) */
        next_pcs = (uint8_t)(ep->ring[next_idx].ctrl & TRB_CYCLE);
        new_deq  = (ep->ring_phys + (uint64_t)next_idx * sizeof(xhci_trb_t)) | (uint64_t)next_pcs;
        rc = xhci_cmd_sync(hc, (uint32_t)(new_deq & 0xFFFFFFFFULL), (uint32_t)(new_deq >> 32), 0,
                           TRB_TYPE(TRB_TYPE_SET_DEQ) | ((uint32_t)td->slot_id << 24) | ((uint32_t)td->dci << 16),
                           &comp, NULL, 1000);
        if (rc != XHCI_OK) {
            ep->halted = 1;
            return rc;
        }
    }

    complete_td(ep, td, XHCI_COMP_CANCELLED, 0);

    /* Restart endpoint if remaining TDs exist */
    if (ep->td_head && !ep->halted) {
        xhci_ring_db(hc, dev->slot_id, ep->td_head->dci);
    }
    return XHCI_OK;
}

/* ---- Configure Endpoint / Deconfigure ----------------------------------- */

int xhci_configure_endpoints(xhci_ctrl_t *hc, uint8_t slot_id,
                             const xhci_ep_config_t *eps, uint32_t num_eps,
                             uint32_t drop_mask)
{
    xhci_device_t *dev;
    xhci_input_ctrl_ctx_t *ctrl_ctx;
    xhci_slot_ctx_t *s_in, *s_out;
    uint32_t add_flags = SLOT_FLAG;
    uint32_t real_drop = 0;
    uint32_t i, dci;
    uint8_t  max_dci = 1;
    uint8_t  comp = 0;
    int rc;

    if (!hc || !hc->running || slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return XHCI_ERR_PARAM;
    dev = hc->devs[slot_id];
    if (!dev || !dev->in_use) return XHCI_ERR_NO_DEV;

    /* Never drop Slot (bit 0) or EP0 (bit 1) */
    drop_mask &= ~0x3u;

    /* Stop any endpoints being dropped or re-added and mark unconfigured while rebuilding rings */
    for (dci = 2; dci <= XHCI_MAX_EPS; dci++) {
        if ((drop_mask & (1u << dci)) && dev->eps[dci - 1u].configured) {
            xhci_stop_endpoint(hc, slot_id, (uint8_t)dci);
            dev->eps[dci - 1u].configured = 0;
            real_drop |= (1u << dci);
        }
    }
    for (i = 0; i < num_eps; i++) {
        uint8_t d = xhci_ep_addr_to_dci(eps[i].ep_addr);
        if (d >= 2 && d <= XHCI_MAX_EPS && dev->eps[d - 1u].configured) {
            xhci_stop_endpoint(hc, slot_id, d);
            dev->eps[d - 1u].configured = 0;
            real_drop |= (1u << d);
        }
    }

    memset(dev->in_ctx, 0, 33u * hc->ctx_size);
    ctrl_ctx = in_ctrl_ctx(hc, dev);
    s_in     = in_slot_ctx(hc, dev);
    s_out    = out_slot_ctx(hc, dev);

    /* Copy current output Slot Context */
    memcpy(s_in, s_out, sizeof(xhci_slot_ctx_t));
    s_in->dev_state = 0;

    /* Prepare each new endpoint context */
    for (i = 0; i < num_eps; i++) {
        const xhci_ep_config_t *cfg = &eps[i];
        uint8_t  d = xhci_ep_addr_to_dci(cfg->ep_addr);
        uint8_t  xfer_type = cfg->attributes & 0x3u;
        int      is_in = (cfg->ep_addr & 0x80u) != 0;
        uint32_t ep_type = xhci_ep_type_code(xfer_type, is_in);
        uint16_t raw_mps = cfg->max_packet;
        uint32_t max_pkt = raw_mps & 0x07FFu;
        uint32_t max_burst = 0;
        uint32_t mult = 0;
        uint32_t max_esit = 0;
        uint32_t interval;
        uint32_t avg_trb;
        uint32_t err_cnt = (xfer_type == USB_EP_XFER_ISOC) ? 0u : 3u;
        xhci_ep_t *ep;
        xhci_ep_ctx_t *ectx;

        if (d < 2 || d > XHCI_MAX_EPS || !ep_type) continue;
        ep = &dev->eps[d - 1u];

        /* Re-allocate ring if needed or reset existing ring */
        if (!ep->ring) {
            rc = xhci_alloc_ring(hc, &ep->ring, &ep->ring_phys);
            if (rc != XHCI_OK) return rc;
        } else {
            memset(ep->ring, 0, XHCI_RING_TRBS * sizeof(xhci_trb_t));
            ep->ring[XHCI_RING_USABLE].param_lo = (uint32_t)(ep->ring_phys & 0xFFFFFFFFULL);
            ep->ring[XHCI_RING_USABLE].param_hi = (uint32_t)(ep->ring_phys >> 32);
            ep->ring[XHCI_RING_USABLE].ctrl     = TRB_TYPE(TRB_TYPE_LINK) | TRB_TC;
        }
        ep->enq = 0;
        ep->deq = 0;
        ep->pcs = 1;
        ep->halted = 0;

        /* Max packet & burst rules (Linux xhci_endpoint_init) */
        if (xfer_type == USB_EP_XFER_BULK) {
            if (dev->speed == XHCI_SPEED_HIGH) {
                max_pkt = 512;
            } else if (dev->speed == XHCI_SPEED_FULL) {
                max_pkt = rounddown_pow2(max_pkt);
                max_pkt = clamp_u32(max_pkt, 8, 64);
            }
        }

        if (dev->speed >= XHCI_SPEED_SUPER) {
            max_burst = cfg->ss_max_burst;
            if (xfer_type == USB_EP_XFER_ISOC) {
                mult = cfg->ss_mult & 0x3u;
            }
            if (xfer_type == USB_EP_XFER_INT || xfer_type == USB_EP_XFER_ISOC) {
                max_esit = cfg->ss_bytes_per_int ? cfg->ss_bytes_per_int
                                                 : (max_pkt * (max_burst + 1u));
            }
        } else if (dev->speed == XHCI_SPEED_HIGH &&
                   (xfer_type == USB_EP_XFER_INT || xfer_type == USB_EP_XFER_ISOC)) {
            max_burst = (raw_mps >> 11) & 0x3u;
            max_esit  = max_pkt * (max_burst + 1u);
        } else if (xfer_type == USB_EP_XFER_INT || xfer_type == USB_EP_XFER_ISOC) {
            max_esit = max_pkt;
        }

        if (hc->hci_version > 0x100u && hc->lec) {
            mult = 0;
        }

        interval = xhci_calc_interval(dev->speed, xfer_type, cfg->interval);
        if (xfer_type == USB_EP_XFER_CONTROL) {
            avg_trb = 8;
        } else if (xfer_type == USB_EP_XFER_BULK) {
            avg_trb = 1024;
        } else {
            avg_trb = max_esit ? max_esit : max_pkt;
        }

        ectx = in_ep_ctx(hc, dev, d);
        ectx->ep_info  = EP_MAX_ESIT_HI(max_esit) | EP_INTERVAL(interval) | EP_MULT(mult);
        ectx->ep_info2 = EP_TYPE_FIELD(ep_type) | EP_MAX_PACKET(max_pkt) |
                         EP_MAX_BURST(max_burst) | EP_ERROR_COUNT(err_cnt);
        ectx->deq_lo   = (uint32_t)(ep->ring_phys & 0xFFFFFFFFULL) | 1u; /* DCS = 1 */
        ectx->deq_hi   = (uint32_t)(ep->ring_phys >> 32);
        ectx->tx_info  = EP_MAX_ESIT_LO(max_esit) | EP_AVG_TRB_LEN(avg_trb);

        ep->ep_addr    = cfg->ep_addr;
        ep->xfer_type  = xfer_type;
        ep->interval   = cfg->interval;
        ep->max_packet = (uint16_t)max_pkt;

        add_flags |= (1u << d);
    }

    /* Determine highest active DCI across device */
    for (dci = 2; dci <= XHCI_MAX_EPS; dci++) {
        int will_be_active = (add_flags & (1u << dci)) != 0 ||
                             (dev->eps[dci - 1u].configured && !(real_drop & (1u << dci)));
        if (will_be_active) max_dci = (uint8_t)dci;
    }

    s_in->dev_info = (s_in->dev_info & ~(0x1Fu << 27)) | LAST_CTX(max_dci);
    ctrl_ctx->drop_flags = real_drop;
    ctrl_ctx->add_flags  = add_flags;

    osal_mb();
    rc = xhci_cmd_sync(hc,
                       (uint32_t)(dev->in_ctx_phys & 0xFFFFFFFFULL),
                       (uint32_t)(dev->in_ctx_phys >> 32),
                       0,
                       TRB_TYPE(TRB_TYPE_CONFIG_EP) | ((uint32_t)slot_id << 24),
                       &comp, NULL, 2000);
    if (rc != XHCI_OK) {
        osal_log("xhci: config_ep slot %u failed comp=%u\n", slot_id, comp);
        return rc;
    }

    /* Update software configured flags and free dropped rings */
    for (dci = 2; dci <= XHCI_MAX_EPS; dci++) {
        if (add_flags & (1u << dci)) {
            dev->eps[dci - 1u].configured = 1;
        } else if (real_drop & (1u << dci)) {
            dev->eps[dci - 1u].configured = 0;
            xhci_free_ring(hc, &dev->eps[dci - 1u].ring);
        }
    }

    return XHCI_OK;
}

int xhci_deconfigure_device(xhci_ctrl_t *hc, uint8_t slot_id) {
    xhci_device_t *dev;
    uint32_t dci;
    uint8_t comp = 0;
    int rc;

    if (!hc || !hc->running || slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return XHCI_ERR_PARAM;
    dev = hc->devs[slot_id];
    if (!dev || !dev->in_use) return XHCI_ERR_NO_DEV;

    for (dci = 2; dci <= XHCI_MAX_EPS; dci++) {
        if (dev->eps[dci - 1u].configured) {
            xhci_stop_endpoint(hc, slot_id, (uint8_t)dci);
        }
    }

    rc = xhci_cmd_sync(hc, 0, 0, 0,
                       TRB_TYPE(TRB_TYPE_CONFIG_EP) | TRB_DC | ((uint32_t)slot_id << 24),
                       &comp, NULL, 2000);
    if (rc == XHCI_OK || comp == XHCI_COMP_CTX_STATE_ERR) {
        for (dci = 2; dci <= XHCI_MAX_EPS; dci++) {
            dev->eps[dci - 1u].configured = 0;
            xhci_free_ring(hc, &dev->eps[dci - 1u].ring);
        }
        dev->active_config = 0;
        return XHCI_OK;
    }
    return rc;
}

/* ---- Hub Class Helpers -------------------------------------------------- */

static int hub_get_port_status(xhci_ctrl_t *hc, uint8_t hub_slot, uint8_t port,
                               uint16_t *status_out, uint16_t *change_out)
{
    uint16_t *buf = (uint16_t *)hc->ctrl_scratch;
    int rc;

    if (!buf) return XHCI_ERR_NOMEM;
    buf[0] = 0;
    buf[1] = 0;

    rc = xhci_control_xfer_sync(hc, hub_slot, 0xA3, USB_REQ_GET_STATUS, 0, port,
                                buf, 4, NULL, NULL, 1000);
    if (rc == XHCI_OK) {
        if (status_out) *status_out = buf[0];
        if (change_out) *change_out = buf[1];
    }
    return rc;
}

static int hub_set_port_feature(xhci_ctrl_t *hc, uint8_t hub_slot, uint8_t port, uint16_t feat) {
    return xhci_control_xfer_sync(hc, hub_slot, 0x23, USB_REQ_SET_FEATURE, feat, port,
                                  NULL, 0, NULL, NULL, 1000);
}

static int hub_clear_port_feature(xhci_ctrl_t *hc, uint8_t hub_slot, uint8_t port, uint16_t feat) {
    return xhci_control_xfer_sync(hc, hub_slot, 0x23, USB_REQ_CLEAR_FEATURE, feat, port,
                                  NULL, 0, NULL, NULL, 1000);
}

static int xhci_update_hub_slot(xhci_ctrl_t *hc, xhci_device_t *dev,
                                const xhci_ep_config_t *int_ep)
{
    xhci_input_ctrl_ctx_t *ctrl_ctx;
    xhci_slot_ctx_t *s_in, *s_out;
    uint32_t add_flags = SLOT_FLAG;
    uint8_t  max_dci = 1;
    uint8_t  comp = 0;
    uint32_t cmd_type;
    int rc;

    memset(dev->in_ctx, 0, 33u * hc->ctx_size);
    ctrl_ctx = in_ctrl_ctx(hc, dev);
    s_in     = in_slot_ctx(hc, dev);
    s_out    = out_slot_ctx(hc, dev);

    memcpy(s_in, s_out, sizeof(xhci_slot_ctx_t));
    s_in->dev_state = 0;
    s_in->dev_info |= DEV_HUB;

    if (dev->hub_mtt) {
        s_in->dev_info |= DEV_MTT;
    } else if (dev->speed == XHCI_SPEED_FULL) {
        s_in->dev_info &= ~DEV_MTT;
    }

    if (hc->hci_version > 0x0095u) {
        s_in->dev_info2 = (s_in->dev_info2 & ~(0xFFu << 24)) | XHCI_MAX_PORTS_CTX(dev->hub_num_ports);
        if (hc->hci_version < 0x0100u || dev->speed == XHCI_SPEED_HIGH) {
            s_in->tt_info = (s_in->tt_info & ~(0x3u << 16)) | TT_THINK_TIME(dev->hub_tt_think_time);
        }
    }

    /* Also configure hub's Interrupt IN endpoint if present */
    if (int_ep && hc->hci_version > 0x0095u) {
        uint8_t d = xhci_ep_addr_to_dci(int_ep->ep_addr);
        if (d >= 2 && d <= XHCI_MAX_EPS) {
            xhci_ep_t *ep = &dev->eps[d - 1u];
            xhci_ep_ctx_t *ectx = in_ep_ctx(hc, dev, d);
            uint32_t max_pkt = int_ep->max_packet & 0x07FFu;
            uint32_t interval = xhci_calc_interval(dev->speed, USB_EP_XFER_INT, int_ep->interval);

            if (!ep->ring) {
                rc = xhci_alloc_ring(hc, &ep->ring, &ep->ring_phys);
                if (rc != XHCI_OK) return rc;
            }
            ep->enq = 0;
            ep->deq = 0;
            ep->pcs = 1;
            ep->halted = 0;
            ep->ep_addr = int_ep->ep_addr;
            ep->xfer_type = USB_EP_XFER_INT;
            ep->interval = int_ep->interval;
            ep->max_packet = (uint16_t)max_pkt;

            ectx->ep_info  = EP_MAX_ESIT_HI(max_pkt) | EP_INTERVAL(interval);
            ectx->ep_info2 = EP_TYPE_FIELD(XHCI_EP_INT_IN) | EP_MAX_PACKET(max_pkt) |
                             EP_MAX_BURST(0) | EP_ERROR_COUNT(3);
            ectx->deq_lo   = (uint32_t)(ep->ring_phys & 0xFFFFFFFFULL) | 1u;
            ectx->deq_hi   = (uint32_t)(ep->ring_phys >> 32);
            ectx->tx_info  = EP_MAX_ESIT_LO(max_pkt) | EP_AVG_TRB_LEN(max_pkt);

            add_flags |= (1u << d);
            max_dci = d;
        }
    }

    s_in->dev_info = (s_in->dev_info & ~(0x1Fu << 27)) | LAST_CTX(max_dci);
    ctrl_ctx->add_flags = add_flags;

    cmd_type = (hc->hci_version > 0x0095u) ? TRB_TYPE_CONFIG_EP : TRB_TYPE_EVAL_CTX;
    osal_mb();
    rc = xhci_cmd_sync(hc,
                       (uint32_t)(dev->in_ctx_phys & 0xFFFFFFFFULL),
                       (uint32_t)(dev->in_ctx_phys >> 32),
                       0,
                       TRB_TYPE(cmd_type) | ((uint32_t)dev->slot_id << 24),
                       &comp, NULL, 2000);
    if (rc == XHCI_OK && int_ep) {
        uint8_t d = xhci_ep_addr_to_dci(int_ep->ep_addr);
        if (d >= 2 && d <= XHCI_MAX_EPS) dev->eps[d - 1u].configured = 1;
    }
    return rc;
}

/* ---- Device Enumeration (Root + External Hubs) -------------------------- */

static int xhci_enumerate_device(xhci_ctrl_t *hc, uint8_t root_port,
                                 xhci_device_t *parent_hub, uint8_t parent_port,
                                 uint8_t speed, uint8_t *slot_out);

static int xhci_eval_ep0_mps(xhci_ctrl_t *hc, xhci_device_t *dev, uint16_t mps) {
    xhci_input_ctrl_ctx_t *ctrl_ctx;
    xhci_ep_ctx_t *ep0_in, *ep0_out;
    uint8_t comp = 0;
    int rc;

    memset(dev->in_ctx, 0, 33u * hc->ctx_size);
    ctrl_ctx = in_ctrl_ctx(hc, dev);
    ep0_in   = in_ep_ctx(hc, dev, 1);
    ep0_out  = out_ep_ctx(hc, dev, 1);

    memcpy(ep0_in, ep0_out, sizeof(xhci_ep_ctx_t));
    ep0_in->ep_info2 = (ep0_in->ep_info2 & ~(0xFFFFu << 16)) | EP_MAX_PACKET(mps);
    ctrl_ctx->add_flags = EP0_FLAG;

    osal_mb();
    rc = xhci_cmd_sync(hc,
                       (uint32_t)(dev->in_ctx_phys & 0xFFFFFFFFULL),
                       (uint32_t)(dev->in_ctx_phys >> 32),
                       0,
                       TRB_TYPE(TRB_TYPE_EVAL_CTX) | ((uint32_t)dev->slot_id << 24),
                       &comp, NULL, 1000);
    if (rc == XHCI_OK) {
        dev->eps[0].max_packet = mps;
    }
    return rc;
}

static int xhci_reset_hub_port(xhci_ctrl_t *hc, xhci_device_t *hub, uint8_t port, uint8_t *speed_out) {
    uint16_t ps = 0, pc = 0;
    uint32_t timeout;
    int rc;

    rc = hub_set_port_feature(hc, hub->slot_id, port, HUB_FEAT_PORT_RESET);
    if (rc != XHCI_OK) return rc;

    timeout = 500;
    while (timeout--) {
        xhci_sleep_ms(hc, 2);
        rc = hub_get_port_status(hc, hub->slot_id, port, &ps, &pc);
        if (rc != XHCI_OK) return rc;
        if ((pc & HUB_PC_RESET) && !(ps & HUB_PS_RESET)) break;
    }

    hub_clear_port_feature(hc, hub->slot_id, port, HUB_FEAT_C_PORT_RESET);
    if (pc & HUB_PC_ENABLE) {
        hub_clear_port_feature(hc, hub->slot_id, port, HUB_FEAT_C_PORT_ENABLE);
    }

    xhci_sleep_ms(hc, 10); /* TRSTRCY */

    rc = hub_get_port_status(hc, hub->slot_id, port, &ps, &pc);
    if (rc != XHCI_OK) return rc;
    if (!(ps & HUB_PS_CONNECTION) || !(ps & HUB_PS_ENABLE)) {
        return XHCI_ERR_NO_DEV;
    }

    if (hub->speed >= XHCI_SPEED_SUPER) {
        *speed_out = XHCI_SPEED_SUPER;
    } else if (ps & HUB_PS_LOW_SPEED) {
        *speed_out = XHCI_SPEED_LOW;
    } else if (ps & HUB_PS_HIGH_SPEED) {
        *speed_out = XHCI_SPEED_HIGH;
    } else {
        *speed_out = XHCI_SPEED_FULL;
    }
    return XHCI_OK;
}

static int xhci_init_hub(xhci_ctrl_t *hc, xhci_device_t *hub) {
    uint8_t *buf;
    uint8_t  cfg_val = 1;
    uint16_t hub_dt = (hub->speed >= XHCI_SPEED_SUPER) ? USB_DT_SS_HUB : USB_DT_HUB;
    uint16_t hub_dlen = (hub->speed >= XHCI_SPEED_SUPER) ? 12u : 9u;
    xhci_ep_config_t int_ep;
    int has_int_ep = 0;
    int has_mtt_alt = 0;
    uint8_t p;
    int rc;

    /* Find hub's Interrupt IN endpoint & check for Multi-TT alt setting */
    memset(&int_ep, 0, sizeof(int_ep));
    if (hub->cfg_desc && hub->cfg_desc_len >= sizeof(usb_cfg_desc_t)) {
        uint32_t off = 0;
        const usb_cfg_desc_t *cd = (const usb_cfg_desc_t *)hub->cfg_desc;
        uint8_t cur_alt = 0;
        cfg_val = cd->bConfigurationValue ? cd->bConfigurationValue : 1u;

        while (off + 2u <= hub->cfg_desc_len) {
            uint8_t blen = hub->cfg_desc[off];
            uint8_t btype = hub->cfg_desc[off + 1u];
            if (blen < 2u || off + blen > hub->cfg_desc_len) break;
            if (btype == USB_DT_INTERFACE && blen >= sizeof(usb_iface_desc_t)) {
                const usb_iface_desc_t *id = (const usb_iface_desc_t *)&hub->cfg_desc[off];
                cur_alt = id->bAlternateSetting;
                if (hub->speed == XHCI_SPEED_HIGH && hub->dev_desc.bDeviceProtocol == 2 &&
                    id->bAlternateSetting == 1 && id->bInterfaceProtocol == 2) {
                    has_mtt_alt = 1;
                }
            } else if (btype == USB_DT_ENDPOINT && blen >= sizeof(usb_ep_desc_t) &&
                       !has_int_ep && cur_alt == 0) {
                const usb_ep_desc_t *ed = (const usb_ep_desc_t *)&hub->cfg_desc[off];
                if ((ed->bmAttributes & 0x3u) == USB_EP_XFER_INT && (ed->bEndpointAddress & 0x80u)) {
                    int_ep.ep_addr    = ed->bEndpointAddress;
                    int_ep.attributes = ed->bmAttributes;
                    int_ep.max_packet = ed->wMaxPacketSize;
                    int_ep.interval   = ed->bInterval;
                    has_int_ep = 1;
                }
            }
            off += blen;
        }
    }

    /* SET_CONFIGURATION on the hub */
    rc = xhci_control_xfer_sync(hc, hub->slot_id, 0x00, USB_REQ_SET_CONFIG, cfg_val, 0,
                                NULL, 0, NULL, NULL, 1000);
    if (rc != XHCI_OK) return rc;
    hub->active_config = cfg_val;

    /* Enable Multi-TT if supported by HS hub */
    if (has_mtt_alt) {
        if (xhci_control_xfer_sync(hc, hub->slot_id, 0x01, USB_REQ_SET_INTERFACE, 1, 0,
                                   NULL, 0, NULL, NULL, 1000) == XHCI_OK) {
            hub->hub_mtt = 1;
        }
    }

    /* SuperSpeed hub requires SET_HUB_DEPTH */
    if (hub->speed >= XHCI_SPEED_SUPER) {
        xhci_control_xfer_sync(hc, hub->slot_id, 0x20, USB_REQ_SET_HUB_DEPTH, hub->tier, 0,
                               NULL, 0, NULL, NULL, 1000);
    }

    /* Fetch Hub Descriptor (using pre-allocated ctrl_scratch before downstream enum) */
    buf = (uint8_t *)hc->ctrl_scratch;
    if (!buf) return XHCI_ERR_NOMEM;
    memset(buf, 0, hub_dlen);
    rc = xhci_control_xfer_sync(hc, hub->slot_id, 0xA0, USB_REQ_GET_DESCRIPTOR,
                                (uint16_t)(hub_dt << 8), 0,
                                buf, hub_dlen, NULL, NULL, 1000);
    if (rc != XHCI_OK) {
        return rc;
    }

    hub->is_hub = 1;
    hub->hub_num_ports = buf[2];
    if (hub->hub_num_ports > 15) hub->hub_num_ports = 15;
    hub->hub_tt_think_time = (uint8_t)((((uint16_t)buf[3] | ((uint16_t)buf[4] << 8)) >> 5) & 0x3u);
    hub->hub_pwr_good_ms   = (uint16_t)buf[5] * 2u;
    if (hub->hub_pwr_good_ms < 20u) hub->hub_pwr_good_ms = 20u;

    /* Update xHCI Slot Context with Hub fields (+ Interrupt IN endpoint) */
    rc = xhci_update_hub_slot(hc, hub, has_int_ep ? &int_ep : NULL);
    if (rc != XHCI_OK) return rc;

    /* Power on all downstream ports */
    for (p = 1; p <= hub->hub_num_ports; p++) {
        hub_set_port_feature(hc, hub->slot_id, p, HUB_FEAT_PORT_POWER);
    }
    xhci_sleep_ms(hc, hub->hub_pwr_good_ms);

    /* Enumerate connected downstream devices if within max hub depth */
    if (hub->tier + 1u < XHCI_MAX_HUB_TIERS) {
        for (p = 1; p <= hub->hub_num_ports; p++) {
            uint16_t ps = 0, pc = 0;
            if (hub_get_port_status(hc, hub->slot_id, p, &ps, &pc) != XHCI_OK) continue;
            if (pc & HUB_PC_CONNECTION) {
                hub_clear_port_feature(hc, hub->slot_id, p, HUB_FEAT_C_PORT_CONNECTION);
            }
            if (ps & HUB_PS_CONNECTION) {
                uint8_t child_speed = 0;
                uint8_t child_slot  = 0;
                if (xhci_reset_hub_port(hc, hub, p, &child_speed) == XHCI_OK) {
                    if (xhci_enumerate_device(hc, hub->root_port, hub, p, child_speed, &child_slot) == XHCI_OK) {
                        hub->hub_child_slots[p] = child_slot;
                    }
                }
            }
        }
    }

    return XHCI_OK;
}

static int xhci_enumerate_device(xhci_ctrl_t *hc, uint8_t root_port,
                                 xhci_device_t *parent_hub, uint8_t parent_port,
                                 uint8_t speed, uint8_t *slot_out)
{
    uint8_t slot_id = 0, comp = 0;
    xhci_device_t *dev = NULL;
    xhci_input_ctrl_ctx_t *ctrl_ctx;
    xhci_slot_ctx_t *s_in;
    xhci_ep_ctx_t *ep0_in;
    uint16_t init_mps, real_mps;
    uint8_t *tmp_buf = NULL;
    uint32_t actual = 0;
    int rc;

    /* 1) Enable Slot */
    rc = xhci_cmd_sync(hc, 0, 0, 0, TRB_TYPE(TRB_TYPE_ENABLE_SLOT), &comp, &slot_id, 1000);
    if (rc != XHCI_OK || slot_id == 0 || slot_id > XHCI_MAX_SLOTS) {
        osal_log("xhci: enable_slot failed rc=%d comp=%u\n", rc, comp);
        return XHCI_ERR_IO;
    }

    dev = (xhci_device_t *)osal_alloc(sizeof(xhci_device_t));
    if (!dev) goto fail_slot;

    dev->in_use      = 1;
    dev->slot_id     = slot_id;
    dev->dev_gen     = ++hc->next_dev_gen;
    dev->speed       = speed;
    dev->root_port   = root_port;
    dev->parent_slot = parent_hub ? parent_hub->slot_id : 0u;
    dev->parent_port = parent_port;

    if (!parent_hub) {
        dev->tier         = 0;
        dev->route_string = 0;
        dev->port_path[0] = root_port;
    } else {
        uint8_t p_clamped = parent_port > 15u ? 15u : parent_port;
        uint32_t k;
        dev->tier = (uint8_t)(parent_hub->tier + 1u);
        for (k = 0; k <= parent_hub->tier && k < XHCI_MAX_HUB_TIERS; k++) {
            dev->port_path[k] = parent_hub->port_path[k];
        }
        dev->port_path[dev->tier] = parent_port;
        dev->route_string = parent_hub->route_string |
                            ((uint32_t)p_clamped << (4u * (uint32_t)parent_hub->tier));

        /* TT info for LS/FS devices behind an external HS hub */
        if (speed == XHCI_SPEED_LOW || speed == XHCI_SPEED_FULL) {
            if (parent_hub->speed == XHCI_SPEED_HIGH) {
                dev->tt_hub_slot = parent_hub->slot_id;
                dev->tt_port     = parent_port;
                dev->tt_mtt      = parent_hub->hub_mtt;
            } else if (parent_hub->tt_hub_slot != 0) {
                dev->tt_hub_slot = parent_hub->tt_hub_slot;
                dev->tt_port     = parent_hub->tt_port;
                dev->tt_mtt      = parent_hub->tt_mtt;
            }
        }
    }

    /* 2) Allocate Output Device Context, Input Context, and EP0 Transfer Ring */
    dev->out_ctx = xhci_dma_alloc(hc, 32u * hc->ctx_size, 64, &dev->out_ctx_phys);
    dev->in_ctx  = xhci_dma_alloc(hc, 33u * hc->ctx_size, 64, &dev->in_ctx_phys);
    if (!dev->out_ctx || !dev->in_ctx) goto fail_dev;

    if (xhci_alloc_ring(hc, &dev->eps[0].ring, &dev->eps[0].ring_phys) != XHCI_OK) goto fail_dev;
    dev->eps[0].enq        = 0;
    dev->eps[0].deq        = 0;
    dev->eps[0].pcs        = 1;
    dev->eps[0].configured = 1;
    dev->eps[0].xfer_type  = USB_EP_XFER_CONTROL;

    switch (speed) {
    case XHCI_SPEED_LOW:        init_mps = 8;   break;
    case XHCI_SPEED_FULL:       init_mps = 64;  break;
    case XHCI_SPEED_HIGH:       init_mps = 64;  break;
    case XHCI_SPEED_SUPER:
    case XHCI_SPEED_SUPER_PLUS: init_mps = 512; break;
    default:                    init_mps = 8;   break;
    }
    dev->eps[0].max_packet = init_mps;

    /* Install Output Context into DCBAA[slot_id] */
    hc->dcbaa[slot_id] = dev->out_ctx_phys;
    hc->devs[slot_id]  = dev;
    osal_mb();

    /* 3) Build Input Context for Address Device */
    ctrl_ctx = in_ctrl_ctx(hc, dev);
    s_in     = in_slot_ctx(hc, dev);
    ep0_in   = in_ep_ctx(hc, dev, 1);

    ctrl_ctx->add_flags = SLOT_FLAG | EP0_FLAG;
    s_in->dev_info  = LAST_CTX(1) | ((uint32_t)speed << 20) | (dev->route_string & 0xFFFFFu);
    if (dev->tt_hub_slot) {
        s_in->tt_info = (uint32_t)dev->tt_hub_slot | ((uint32_t)dev->tt_port << 8);
        if (dev->tt_mtt) s_in->dev_info |= DEV_MTT;
    }
    s_in->dev_info2 = ROOT_HUB_PORT(root_port);

    ep0_in->ep_info2 = EP_TYPE_FIELD(XHCI_EP_CTRL) | EP_MAX_PACKET(init_mps) |
                       EP_MAX_BURST(0) | EP_ERROR_COUNT(3);
    ep0_in->deq_lo   = (uint32_t)(dev->eps[0].ring_phys & 0xFFFFFFFFULL) | 1u;
    ep0_in->deq_hi   = (uint32_t)(dev->eps[0].ring_phys >> 32);
    ep0_in->tx_info  = EP_AVG_TRB_LEN(8);

    osal_mb();
    rc = xhci_cmd_sync(hc,
                       (uint32_t)(dev->in_ctx_phys & 0xFFFFFFFFULL),
                       (uint32_t)(dev->in_ctx_phys >> 32),
                       0,
                       TRB_TYPE(TRB_TYPE_ADDR_DEV) | ((uint32_t)slot_id << 24),
                       &comp, NULL, 2000);
    if (rc != XHCI_OK) {
        osal_log("xhci: address_device slot %u port %u route=0x%x failed comp=%u\n",
                 slot_id, root_port, dev->route_string, comp);
        goto fail_dev;
    }

    xhci_sleep_ms(hc, 5); /* SetAddress recovery */

    /* 4) Read first 8 bytes of Device Descriptor to verify EP0 MaxPacketSize */
    tmp_buf = (uint8_t *)hc->ctrl_scratch;
    if (!tmp_buf) goto fail_dev;

    rc = xhci_control_xfer_sync(hc, slot_id, 0x80, USB_REQ_GET_DESCRIPTOR,
                                (uint16_t)(USB_DT_DEVICE << 8), 0,
                                tmp_buf, 8, &actual, NULL, 1500);
    if (rc != XHCI_OK || actual < 8) {
        osal_log("xhci: get_dev_desc(8) slot %u failed rc=%d actual=%u\n", slot_id, rc, actual);
        goto fail_dev;
    }

    real_mps = (speed >= XHCI_SPEED_SUPER) ? (uint16_t)(1u << tmp_buf[7]) : (uint16_t)tmp_buf[7];
    if (real_mps >= 8 && real_mps != init_mps) {
        rc = xhci_eval_ep0_mps(hc, dev, real_mps);
        if (rc != XHCI_OK) {
            osal_log("xhci: eval_ep0_mps(%u) slot %u failed\n", real_mps, slot_id);
        }
    }

    /* 5) Read full 18-byte Device Descriptor */
    memset(tmp_buf, 0, 18);
    rc = xhci_control_xfer_sync(hc, slot_id, 0x80, USB_REQ_GET_DESCRIPTOR,
                                (uint16_t)(USB_DT_DEVICE << 8), 0,
                                tmp_buf, sizeof(usb_dev_desc_t), &actual, NULL, 1500);
    if (rc != XHCI_OK || actual < sizeof(usb_dev_desc_t)) {
        osal_log("xhci: get_dev_desc(18) slot %u failed rc=%d actual=%u\n", slot_id, rc, actual);
        goto fail_dev;
    }
    memcpy(&dev->dev_desc, tmp_buf, sizeof(usb_dev_desc_t));

    /* 6) Read Configuration Descriptor (9-byte header then full wTotalLength) */
    memset(tmp_buf, 0, 9);
    rc = xhci_control_xfer_sync(hc, slot_id, 0x80, USB_REQ_GET_DESCRIPTOR,
                                (uint16_t)(USB_DT_CONFIG << 8), 0,
                                tmp_buf, sizeof(usb_cfg_desc_t), &actual, NULL, 1500);
    if (rc == XHCI_OK && actual >= sizeof(usb_cfg_desc_t)) {
        uint16_t total_len = (uint16_t)tmp_buf[2] | ((uint16_t)tmp_buf[3] << 8);
        if (total_len >= sizeof(usb_cfg_desc_t) && total_len <= 4096u) {
            memset(tmp_buf, 0, total_len);
            rc = xhci_control_xfer_sync(hc, slot_id, 0x80, USB_REQ_GET_DESCRIPTOR,
                                        (uint16_t)(USB_DT_CONFIG << 8), 0,
                                        tmp_buf, total_len, &actual, NULL, 1500);
            if (rc == XHCI_OK && actual >= sizeof(usb_cfg_desc_t)) {
                dev->cfg_desc = (uint8_t *)osal_alloc(actual);
                if (dev->cfg_desc) {
                    memcpy(dev->cfg_desc, tmp_buf, actual);
                    dev->cfg_desc_len = (uint16_t)actual;
                }
            }
        }
    }

    tmp_buf = NULL;

    /* 7) If Hub, initialize it and recursively enumerate downstream ports */
    if (dev->dev_desc.bDeviceClass == USB_CLASS_HUB) {
        xhci_init_hub(hc, dev);
    }

    if (slot_out) *slot_out = slot_id;
    return XHCI_OK;

fail_dev:
    dev->in_use       = 0;
    hc->devs[slot_id] = NULL;
    while (dev->eps[0].td_head) {
        complete_td(&dev->eps[0], dev->eps[0].td_head, XHCI_COMP_DEV_GONE, 0);
    }
    if (hc->running) {
        xhci_cmd_sync(hc, 0, 0, 0,
                      TRB_TYPE(TRB_TYPE_DISABLE_SLOT) | ((uint32_t)slot_id << 24),
                      NULL, NULL, 1000);
    }
    hc->dcbaa[slot_id] = 0;
    osal_mb();
    xhci_free_ring(hc, &dev->eps[0].ring);
    if (dev->out_ctx)  xhci_dma_free(hc, dev->out_ctx, 32u * hc->ctx_size);
    if (dev->in_ctx)   xhci_dma_free(hc, dev->in_ctx,  33u * hc->ctx_size);
    if (dev->cfg_desc) osal_free(dev->cfg_desc);
    osal_free(dev);
    return XHCI_ERR_IO;
fail_slot:
    if (hc->running) {
        xhci_cmd_sync(hc, 0, 0, 0,
                      TRB_TYPE(TRB_TYPE_DISABLE_SLOT) | ((uint32_t)slot_id << 24),
                      NULL, NULL, 1000);
    }
    return XHCI_ERR_IO;
}

static int xhci_reset_root_port(xhci_ctrl_t *hc, uint8_t port_idx, uint8_t *speed_out) {
    uint32_t sc = osal_r32(hc->op_base, XHCI_OP_PORTSC(port_idx));
    uint32_t timeout;

    if (!(sc & PORTSC_CCS)) return XHCI_ERR_NO_DEV;

    /* Ensure port power is enabled */
    if (!(sc & PORTSC_PP)) {
        osal_w32(hc->op_base, XHCI_OP_PORTSC(port_idx), (sc & PORTSC_PRESERVE_MASK) | PORTSC_PP);
        xhci_sleep_ms(hc, 20);
        sc = osal_r32(hc->op_base, XHCI_OP_PORTSC(port_idx));
        if (!(sc & PORTSC_CCS)) return XHCI_ERR_NO_DEV;
    }

    if (hc->port_proto[port_idx] == 3) {
        /* USB3 port auto-trains to U0 on connect */
        if (!(sc & PORTSC_PED)) {
            osal_w32(hc->op_base, XHCI_OP_PORTSC(port_idx), (sc & PORTSC_PRESERVE_MASK) | PORTSC_WPR);
            timeout = 500;
            while (timeout--) {
                xhci_sleep_ms(hc, 1);
                sc = osal_r32(hc->op_base, XHCI_OP_PORTSC(port_idx));
                if ((sc & (PORTSC_WRC | PORTSC_PRC)) && !(sc & PORTSC_PR)) break;
            }
        }
        /* Clear W1C change bits */
        sc = osal_r32(hc->op_base, XHCI_OP_PORTSC(port_idx));
        osal_w32(hc->op_base, XHCI_OP_PORTSC(port_idx),
                 (sc & PORTSC_PRESERVE_MASK) | (sc & PORTSC_W1C_BITS));
    } else {
        /* USB2 port: initiate Port Reset (PR) without touching PED */
        osal_w32(hc->op_base, XHCI_OP_PORTSC(port_idx), (sc & PORTSC_PRESERVE_MASK) | PORTSC_PR);
        timeout = 500;
        while (timeout--) {
            xhci_sleep_ms(hc, 1);
            sc = osal_r32(hc->op_base, XHCI_OP_PORTSC(port_idx));
            if ((sc & PORTSC_PRC) && !(sc & PORTSC_PR)) break;
        }
        /* Clear PRC, CSC, PEC */
        osal_w32(hc->op_base, XHCI_OP_PORTSC(port_idx),
                 (sc & PORTSC_PRESERVE_MASK) | (sc & PORTSC_W1C_BITS));
        xhci_sleep_ms(hc, 10); /* TRSTRCY */
    }

    sc = osal_r32(hc->op_base, XHCI_OP_PORTSC(port_idx));
    if (!(sc & PORTSC_CCS) || !(sc & PORTSC_PED)) {
        return XHCI_ERR_NO_DEV;
    }

    *speed_out = (uint8_t)((sc & PORTSC_SPEED_MASK) >> PORTSC_SPEED_SHIFT);
    return XHCI_OK;
}

int xhci_enumerate_all(xhci_ctrl_t *hc) {
    uint8_t p;
    int count = 0;

    if (!hc || !hc->running) return XHCI_ERR_PARAM;

    for (p = 0; p < hc->max_ports; p++) {
        uint32_t sc = osal_r32(hc->op_base, XHCI_OP_PORTSC(p));
        if (!(sc & PORTSC_CCS)) {
            /* Clear any stale change bits on empty ports */
            if (sc & PORTSC_W1C_BITS) {
                osal_w32(hc->op_base, XHCI_OP_PORTSC(p),
                         (sc & PORTSC_PRESERVE_MASK) | (sc & PORTSC_W1C_BITS));
            }
            continue;
        }
        if (hc->root_port_slots[p] != 0) continue;

        {
            uint8_t speed = 0, slot_id = 0;
            if (xhci_reset_root_port(hc, p, &speed) == XHCI_OK) {
                if (xhci_enumerate_device(hc, (uint8_t)(p + 1u), NULL, (uint8_t)(p + 1u),
                                          speed, &slot_id) == XHCI_OK) {
                    hc->root_port_slots[p] = slot_id;
                    count++;
                }
            }
        }
    }

    return count;
}

void xhci_disconnect_device(xhci_ctrl_t *hc, uint8_t slot_id) {
    xhci_device_t *dev;
    uint32_t e, p;

    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return;
    dev = hc->devs[slot_id];
    if (!dev) return;

    /* Detach from software lookup before yielding inside DISABLE_SLOT / DMA free */
    dev->in_use       = 0;
    hc->devs[slot_id] = NULL;

    /* Recursively disconnect any child devices if this is a hub */
    if (dev->is_hub) {
        for (p = 1; p <= dev->hub_num_ports && p < 16u; p++) {
            uint8_t child = dev->hub_child_slots[p];
            if (child) {
                dev->hub_child_slots[p] = 0;
                xhci_disconnect_device(hc, child);
            }
        }
    }

    /* Detach from parent reference */
    if (dev->parent_slot == 0) {
        if (dev->root_port >= 1 && dev->root_port <= XHCI_MAX_PORTS &&
            hc->root_port_slots[dev->root_port - 1u] == slot_id) {
            hc->root_port_slots[dev->root_port - 1u] = 0;
        }
    } else if (dev->parent_slot <= XHCI_MAX_SLOTS) {
        xhci_device_t *parent = hc->devs[dev->parent_slot];
        if (parent && dev->parent_port < 16u &&
            parent->hub_child_slots[dev->parent_port] == slot_id) {
            parent->hub_child_slots[dev->parent_port] = 0;
        }
    }

    /* Abort all pending transfers on every endpoint */
    for (e = 0; e < XHCI_MAX_EPS; e++) {
        xhci_ep_t *ep = &dev->eps[e];
        while (ep->td_head) {
            xhci_td_t *td = ep->td_head;
            complete_td(ep, td, XHCI_COMP_DEV_GONE, 0);
        }
    }

    /* Disable Slot in hardware while DCBAA and device/ring DMA remain valid */
    if (hc->running) {
        xhci_cmd_sync(hc, 0, 0, 0,
                      TRB_TYPE(TRB_TYPE_DISABLE_SLOT) | ((uint32_t)slot_id << 24),
                      NULL, NULL, 1000);
    }

    hc->dcbaa[slot_id] = 0;
    osal_mb();

    for (e = 0; e < XHCI_MAX_EPS; e++) {
        xhci_free_ring(hc, &dev->eps[e].ring);
    }
    if (dev->out_ctx)  xhci_dma_free(hc, dev->out_ctx, 32u * hc->ctx_size);
    if (dev->in_ctx)   xhci_dma_free(hc, dev->in_ctx,  33u * hc->ctx_size);
    if (dev->cfg_desc) osal_free(dev->cfg_desc);
    osal_free(dev);
}

int xhci_poll_ports(xhci_ctrl_t *hc) {
    uint8_t p, s, tier;
    int changes = 0;

    if (!hc || !hc->running) return 0;
    hc->port_change_seen = 0;

    /* 1) Check root hub ports */
    for (p = 0; p < hc->max_ports; p++) {
        uint32_t sc = osal_r32(hc->op_base, XHCI_OP_PORTSC(p));
        int connected = (sc & PORTSC_CCS) != 0;
        int csc       = (sc & PORTSC_CSC) != 0;
        uint8_t old_slot = hc->root_port_slots[p];

        if (csc || (connected && !old_slot) || (!connected && old_slot)) {
            osal_w32(hc->op_base, XHCI_OP_PORTSC(p),
                     (sc & PORTSC_PRESERVE_MASK) | (sc & PORTSC_W1C_BITS));
            if (old_slot) {
                xhci_disconnect_device(hc, old_slot);
                changes++;
            }
            if (connected) {
                uint8_t speed = 0, slot_id = 0;
                if (xhci_reset_root_port(hc, p, &speed) == XHCI_OK) {
                    if (xhci_enumerate_device(hc, (uint8_t)(p + 1u), NULL, (uint8_t)(p + 1u),
                                              speed, &slot_id) == XHCI_OK) {
                        hc->root_port_slots[p] = slot_id;
                        changes++;
                    }
                }
            }
        }
    }

    /* 2) Check external hubs tier-by-tier (shallowest first) */
    for (tier = 0; tier < XHCI_MAX_HUB_TIERS - 1u; tier++) {
        for (s = 1; s <= XHCI_MAX_SLOTS; s++) {
            xhci_device_t *hub = hc->devs[s];
            if (!hub || !hub->in_use || !hub->is_hub || hub->tier != tier) continue;

            for (p = 1; p <= hub->hub_num_ports && p < 16u; p++) {
                uint16_t ps = 0, pc = 0;
                uint8_t old_child = hub->hub_child_slots[p];
                int connected, csc;

                if (hub_get_port_status(hc, hub->slot_id, p, &ps, &pc) != XHCI_OK) {
                    continue;
                }
                connected = (ps & HUB_PS_CONNECTION) != 0;
                csc       = (pc & HUB_PC_CONNECTION) != 0;

                if (csc || (connected && !old_child) || (!connected && old_child)) {
                    if (csc) {
                        hub_clear_port_feature(hc, hub->slot_id, p, HUB_FEAT_C_PORT_CONNECTION);
                    }
                    if (old_child) {
                        xhci_disconnect_device(hc, old_child);
                        changes++;
                    }
                    if (connected) {
                        uint8_t speed = 0, child_slot = 0;
                        if (xhci_reset_hub_port(hc, hub, p, &speed) == XHCI_OK) {
                            if (xhci_enumerate_device(hc, hub->root_port, hub, p,
                                                      speed, &child_slot) == XHCI_OK) {
                                hub->hub_child_slots[p] = child_slot;
                                changes++;
                            }
                        }
                    }
                }
            }
        }
    }

    return changes;
}

int xhci_reset_device_port(xhci_ctrl_t *hc, uint8_t slot_id) {
    xhci_device_t *dev;
    xhci_input_ctrl_ctx_t *ctrl_ctx;
    xhci_slot_ctx_t *s_in;
    xhci_ep_ctx_t *ep0_in;
    uint8_t speed = 0, comp = 0;
    uint32_t dci;
    int rc;

    if (!hc || !hc->running || slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return XHCI_ERR_PARAM;
    dev = hc->devs[slot_id];
    if (!dev || !dev->in_use) return XHCI_ERR_NO_DEV;

    /* Stop all active endpoints and mark them unconfigured before port reset */
    for (dci = 1; dci <= XHCI_MAX_EPS; dci++) {
        if (dev->eps[dci - 1u].configured) {
            xhci_stop_endpoint(hc, slot_id, (uint8_t)dci);
            dev->eps[dci - 1u].configured = 0;
        }
    }

    /* Reset upstream port */
    if (dev->parent_slot == 0) {
        rc = xhci_reset_root_port(hc, (uint8_t)(dev->root_port - 1u), &speed);
    } else {
        xhci_device_t *parent = hc->devs[dev->parent_slot];
        if (!parent) return XHCI_ERR_NO_DEV;
        rc = xhci_reset_hub_port(hc, parent, dev->parent_port, &speed);
    }
    if (rc != XHCI_OK) return rc;

    /* Reset Device Command (resets slot state to Default) */
    xhci_cmd_sync(hc, 0, 0, 0,
                  TRB_TYPE(TRB_TYPE_RESET_DEV) | ((uint32_t)slot_id << 24),
                  &comp, NULL, 1000);

    /* Free non-EP0 rings and reset EP0 ring */
    for (dci = 2; dci <= XHCI_MAX_EPS; dci++) {
        dev->eps[dci - 1u].configured = 0;
        xhci_free_ring(hc, &dev->eps[dci - 1u].ring);
    }
    memset(dev->eps[0].ring, 0, XHCI_RING_TRBS * sizeof(xhci_trb_t));
    dev->eps[0].ring[XHCI_RING_USABLE].param_lo = (uint32_t)(dev->eps[0].ring_phys & 0xFFFFFFFFULL);
    dev->eps[0].ring[XHCI_RING_USABLE].param_hi = (uint32_t)(dev->eps[0].ring_phys >> 32);
    dev->eps[0].ring[XHCI_RING_USABLE].ctrl     = TRB_TYPE(TRB_TYPE_LINK) | TRB_TC;
    dev->eps[0].enq = 0;
    dev->eps[0].deq = 0;
    dev->eps[0].pcs = 1;
    dev->eps[0].halted = 0;
    dev->active_config = 0;

    /* Re-address device */
    memset(dev->in_ctx, 0, 33u * hc->ctx_size);
    ctrl_ctx = in_ctrl_ctx(hc, dev);
    s_in     = in_slot_ctx(hc, dev);
    ep0_in   = in_ep_ctx(hc, dev, 1);

    ctrl_ctx->add_flags = SLOT_FLAG | EP0_FLAG;
    s_in->dev_info  = LAST_CTX(1) | ((uint32_t)dev->speed << 20) | (dev->route_string & 0xFFFFFu);
    if (dev->tt_hub_slot) {
        s_in->tt_info = (uint32_t)dev->tt_hub_slot | ((uint32_t)dev->tt_port << 8);
        if (dev->tt_mtt) s_in->dev_info |= DEV_MTT;
    }
    s_in->dev_info2 = ROOT_HUB_PORT(dev->root_port);

    ep0_in->ep_info2 = EP_TYPE_FIELD(XHCI_EP_CTRL) | EP_MAX_PACKET(dev->eps[0].max_packet) |
                       EP_MAX_BURST(0) | EP_ERROR_COUNT(3);
    ep0_in->deq_lo   = (uint32_t)(dev->eps[0].ring_phys & 0xFFFFFFFFULL) | 1u;
    ep0_in->deq_hi   = (uint32_t)(dev->eps[0].ring_phys >> 32);
    ep0_in->tx_info  = EP_AVG_TRB_LEN(8);

    osal_mb();
    rc = xhci_cmd_sync(hc,
                       (uint32_t)(dev->in_ctx_phys & 0xFFFFFFFFULL),
                       (uint32_t)(dev->in_ctx_phys >> 32),
                       0,
                       TRB_TYPE(TRB_TYPE_ADDR_DEV) | ((uint32_t)slot_id << 24),
                       &comp, NULL, 2000);
    if (rc == XHCI_OK) {
        dev->eps[0].configured = 1;
    }
    xhci_sleep_ms(hc, 5);
    return rc;
}

xhci_device_t *xhci_get_device(xhci_ctrl_t *hc, uint8_t slot_id) {
    if (!hc || slot_id == 0 || slot_id > XHCI_MAX_SLOTS) return NULL;
    return hc->devs[slot_id];
}

const char *xhci_speed_name(uint8_t speed) {
    switch (speed) {
    case XHCI_SPEED_LOW:        return "LS";
    case XHCI_SPEED_FULL:       return "FS";
    case XHCI_SPEED_HIGH:       return "HS";
    case XHCI_SPEED_SUPER:      return "SS";
    case XHCI_SPEED_SUPER_PLUS: return "SSP";
    default:                    return "??";
    }
}
