/*
 * xhci_core.h - Portable xHCI 1.0/1.1/1.2 Host Controller Core
 *
 * Ported from Linux v6.12 drivers/usb/host/xhci.{h,c}, xhci-mem.c, xhci-ring.c.
 * License: GPL-2.0
 *
 * Rules:
 *   - Includes only osal.h, <stdint.h>, <stddef.h>.
 *   - No locking inside core; caller serializes access.
 *   - No 64-bit division, no floating point.
 */
#ifndef HWCORE_XHCI_CORE_H
#define HWCORE_XHCI_CORE_H

#include "osal.h"
#include <stdint.h>
#include <stddef.h>

/* ---- Limits ------------------------------------------------------------- */
#define XHCI_MAX_SLOTS          64
#define XHCI_MAX_PORTS          32
#define XHCI_MAX_EPS            31      /* DCI 1..31 -> index 0..30 */
#define XHCI_MAX_HUB_TIERS      5       /* USB max 5 external hub tiers */
#define XHCI_RING_TRBS          256     /* 4096 bytes per ring segment */
#define XHCI_RING_USABLE        (XHCI_RING_TRBS - 1) /* last TRB is Link */
#define XHCI_EVT_TRBS           256
#define XHCI_MAX_PENDING_CMDS   16
#define XHCI_MAX_TDS_PER_EP     32

/* ---- USB speeds (match xHCI PORTSC speed field) ------------------------- */
#define XHCI_SPEED_UNKNOWN      0
#define XHCI_SPEED_FULL         1
#define XHCI_SPEED_LOW          2
#define XHCI_SPEED_HIGH         3
#define XHCI_SPEED_SUPER        4
#define XHCI_SPEED_SUPER_PLUS   5

/* ---- xHCI TRB Completion Codes (Table 6-90) ----------------------------- */
#define XHCI_COMP_INVALID               0
#define XHCI_COMP_SUCCESS               1
#define XHCI_COMP_DATA_BUF_ERR          2
#define XHCI_COMP_BABBLE                3
#define XHCI_COMP_USB_TX_ERR            4
#define XHCI_COMP_TRB_ERR               5
#define XHCI_COMP_STALL                 6
#define XHCI_COMP_RESOURCE_ERR          7
#define XHCI_COMP_BANDWIDTH_ERR         8
#define XHCI_COMP_NO_SLOTS              9
#define XHCI_COMP_INVALID_STREAM_TYPE   10
#define XHCI_COMP_SLOT_NOT_ENABLED      11
#define XHCI_COMP_EP_NOT_ENABLED        12
#define XHCI_COMP_SHORT_PACKET          13
#define XHCI_COMP_RING_UNDERRUN         14
#define XHCI_COMP_RING_OVERRUN          15
#define XHCI_COMP_VF_EVENT_RING_FULL    16
#define XHCI_COMP_PARAM_ERR             17
#define XHCI_COMP_BW_OVERRUN            18
#define XHCI_COMP_CTX_STATE_ERR         19
#define XHCI_COMP_NO_PING_RESP          20
#define XHCI_COMP_EVENT_RING_FULL       21
#define XHCI_COMP_INCOMPAT_DEV          22
#define XHCI_COMP_MISSED_SERVICE        23
#define XHCI_COMP_CMD_RING_STOPPED      24
#define XHCI_COMP_CMD_ABORTED           25
#define XHCI_COMP_STOPPED               26
#define XHCI_COMP_STOPPED_LEN_INV       27
#define XHCI_COMP_STOPPED_SHORT_PKT     28
#define XHCI_COMP_MAX_EXIT_LATENCY      29
#define XHCI_COMP_ISOCH_BUF_OVERRUN     31
#define XHCI_COMP_EVENT_LOST            32
#define XHCI_COMP_UNDEFINED             33
#define XHCI_COMP_INVALID_STREAM_ID     34
#define XHCI_COMP_SECONDARY_BW          35
#define XHCI_COMP_SPLIT_TX_ERR          36

/* Software-synthesized completion codes (>= 0xF0) */
#define XHCI_COMP_CANCELLED             0xF0
#define XHCI_COMP_DEV_GONE              0xF1
#define XHCI_COMP_TIMEOUT               0xF2

/* Core API return codes */
#define XHCI_OK                 0
#define XHCI_ERR_PARAM          (-1)
#define XHCI_ERR_NOMEM          (-2)
#define XHCI_ERR_TIMEOUT        (-3)
#define XHCI_ERR_IO             (-4)
#define XHCI_ERR_STALL          (-5)
#define XHCI_ERR_RING_FULL      (-6)
#define XHCI_ERR_NO_DEV         (-7)
#define XHCI_ERR_HW             (-8)

/* USB standard constants */
#define USB_DT_DEVICE           0x01
#define USB_DT_CONFIG           0x02
#define USB_DT_STRING           0x03
#define USB_DT_INTERFACE        0x04
#define USB_DT_ENDPOINT         0x05
#define USB_DT_SS_EP_COMP       0x30
#define USB_DT_HUB              0x29
#define USB_DT_SS_HUB           0x2A

#define USB_REQ_GET_STATUS      0x00
#define USB_REQ_CLEAR_FEATURE   0x01
#define USB_REQ_SET_FEATURE     0x03
#define USB_REQ_SET_ADDRESS     0x05
#define USB_REQ_GET_DESCRIPTOR  0x06
#define USB_REQ_GET_CONFIG      0x08
#define USB_REQ_SET_CONFIG      0x09
#define USB_REQ_GET_INTERFACE   0x0A
#define USB_REQ_SET_INTERFACE   0x0B
#define USB_REQ_SET_HUB_DEPTH   0x0C

#define USB_CLASS_HUB           0x09

#define USB_EP_XFER_CONTROL     0
#define USB_EP_XFER_ISOC        1
#define USB_EP_XFER_BULK        2
#define USB_EP_XFER_INT         3

/* ---- Hardware structures ------------------------------------------------ */
typedef struct __attribute__((packed)) xhci_trb {
    uint32_t param_lo;
    uint32_t param_hi;
    uint32_t status;
    uint32_t ctrl;
} xhci_trb_t;

typedef struct __attribute__((packed)) xhci_erst_entry {
    uint32_t seg_addr_lo;
    uint32_t seg_addr_hi;
    uint32_t seg_size;
    uint32_t reserved;
} xhci_erst_entry_t;

typedef struct __attribute__((packed)) usb_setup_pkt {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} usb_setup_pkt_t;

typedef struct __attribute__((packed)) usb_dev_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t bcdUSB;
    uint8_t  bDeviceClass;
    uint8_t  bDeviceSubClass;
    uint8_t  bDeviceProtocol;
    uint8_t  bMaxPacketSize0;
    uint16_t idVendor;
    uint16_t idProduct;
    uint16_t bcdDevice;
    uint8_t  iManufacturer;
    uint8_t  iProduct;
    uint8_t  iSerialNumber;
    uint8_t  bNumConfigurations;
} usb_dev_desc_t;

typedef struct __attribute__((packed)) usb_cfg_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t wTotalLength;
    uint8_t  bNumInterfaces;
    uint8_t  bConfigurationValue;
    uint8_t  iConfiguration;
    uint8_t  bmAttributes;
    uint8_t  bMaxPower;
} usb_cfg_desc_t;

typedef struct __attribute__((packed)) usb_iface_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bInterfaceNumber;
    uint8_t  bAlternateSetting;
    uint8_t  bNumEndpoints;
    uint8_t  bInterfaceClass;
    uint8_t  bInterfaceSubClass;
    uint8_t  bInterfaceProtocol;
    uint8_t  iInterface;
} usb_iface_desc_t;

typedef struct __attribute__((packed)) usb_ep_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bEndpointAddress;
    uint8_t  bmAttributes;
    uint16_t wMaxPacketSize;
    uint8_t  bInterval;
} usb_ep_desc_t;

/* Endpoint configuration parameter passed to xhci_configure_endpoints */
typedef struct xhci_ep_config {
    uint8_t  ep_addr;            /* bEndpointAddress (e.g. 0x81, 0x02) */
    uint8_t  attributes;         /* bmAttributes (bits 1:0 = type) */
    uint16_t max_packet;         /* raw wMaxPacketSize from descriptor */
    uint8_t  interval;           /* raw bInterval from descriptor */
    uint8_t  ss_max_burst;       /* SuperSpeed companion bMaxBurst (0 if none) */
    uint8_t  ss_mult;            /* SuperSpeed companion bmAttributes (0 if none) */
    uint16_t ss_bytes_per_int;   /* SuperSpeed companion wBytesPerInterval */
} xhci_ep_config_t;

/* Forward declarations */
struct xhci_ctrl;
struct xhci_td;

/* Async transfer completion callback (called from xhci_handle_events or abort) */
typedef void (*xhci_xfer_cb_t)(void *ctx, uint8_t comp_code, uint32_t actual_len);

/* Async command completion callback */
typedef void (*xhci_cmd_cb_t)(void *ctx, uint8_t comp_code, uint8_t slot_id);

/* Optional yield callback for sync helpers (returns actual elapsed us, >= us) */
typedef uint32_t (*xhci_yield_cb_t)(void *ctx, uint32_t us);

/* Optional DMA lock-drop hooks so OS wrappers never allocate DMA under spinlock */
typedef void (*xhci_alloc_unlock_cb_t)(void *ctx, uintptr_t *saved_state);
typedef void (*xhci_alloc_relock_cb_t)(void *ctx, uintptr_t saved_state);

/* Transfer Descriptor tracking an in-flight transfer */
typedef struct xhci_td {
    struct xhci_td *next;
    uint32_t        first_idx;
    uint32_t        last_idx;
    uint32_t        trb_count;
    uint32_t        total_len;
    uint32_t        xfer_len;
    uint8_t         in_use;
    uint8_t         is_ctrl;
    uint8_t         short_pkt_seen;
    uint8_t         cancelled;
    uint8_t         dci;
    uint8_t         slot_id;
    xhci_xfer_cb_t  cb;
    void           *cb_ctx;
} xhci_td_t;

/* Per-endpoint state (indexed by ep_idx = dci - 1, 0..30) */
typedef struct xhci_ep {
    xhci_trb_t     *ring;
    uint64_t        ring_phys;
    uint32_t        enq;
    uint32_t        deq;
    uint8_t         pcs;
    uint8_t         configured;
    uint8_t         halted;
    uint8_t         ep_addr;
    uint8_t         xfer_type;   /* USB_EP_XFER_* */
    uint8_t         interval;    /* raw bInterval */
    uint16_t        max_packet;
    xhci_td_t      *td_head;
    xhci_td_t      *td_tail;
    xhci_td_t       td_pool[XHCI_MAX_TDS_PER_EP];
} xhci_ep_t;

/* Per-slot USB device state */
typedef struct xhci_device {
    uint8_t         in_use;
    uint8_t         slot_id;
    uint32_t        dev_gen;         /* unique monotonic generation ID */
    uint8_t         speed;           /* XHCI_SPEED_* */
    uint8_t         root_port;       /* 1-based root hub port number */
    uint8_t         parent_slot;     /* 0 = directly on root hub */
    uint8_t         parent_port;     /* 1-based port on parent hub (or root_port) */
    uint8_t         tier;            /* 0 = root port, 1..5 = behind hubs */
    uint8_t         port_path[XHCI_MAX_HUB_TIERS + 1]; /* [0]=root_port, [1]=hub1_port... */
    uint32_t        route_string;    /* xHCI 20-bit route string */

    /* TT info for LS/FS devices behind an external HS hub */
    uint8_t         tt_hub_slot;
    uint8_t         tt_port;
    uint8_t         tt_mtt;

    /* Hub properties (when is_hub != 0) */
    uint8_t         is_hub;
    uint8_t         hub_num_ports;
    uint8_t         hub_tt_think_time;
    uint8_t         hub_mtt;
    uint16_t        hub_pwr_good_ms;
    uint8_t         hub_child_slots[16]; /* 1-based port -> child slot_id (max 15 ports per hub) */

    /* Descriptors */
    usb_dev_desc_t  dev_desc;
    uint8_t        *cfg_desc;        /* full cached configuration descriptor */
    uint16_t        cfg_desc_len;
    uint8_t         active_config;   /* currently selected bConfigurationValue */

    /* xHCI contexts */
    void           *out_ctx;
    uint64_t        out_ctx_phys;
    void           *in_ctx;
    uint64_t        in_ctx_phys;

    /* Endpoints (index 0 = DCI 1 = EP0; index dci-1 = DCI dci) */
    xhci_ep_t       eps[XHCI_MAX_EPS];
} xhci_device_t;

typedef struct xhci_pending_cmd {
    uint8_t         in_use;
    uint64_t        trb_phys;
    xhci_cmd_cb_t   cb;
    void           *cb_ctx;
} xhci_pending_cmd_t;

/* Host controller instance */
typedef struct xhci_ctrl {
    volatile void  *mmio;
    uint32_t        mmio_len;
    volatile uint8_t *op_base;
    volatile uint8_t *rt_base;
    volatile uint8_t *db_base;

    /* Capabilities */
    uint16_t        hci_version;
    uint8_t         max_slots;
    uint8_t         max_ports;
    uint8_t         ctx_size;        /* 32 or 64 (from HCCPARAMS1.CSZ) */
    uint8_t         lec;             /* Large ESIT Payload Capability (HCCPARAMS2.LEC) */
    uint16_t        max_scratchpads;
    uint8_t         port_proto[XHCI_MAX_PORTS]; /* 2 = USB2, 3 = USB3 */
    uint8_t         root_port_slots[XHCI_MAX_PORTS]; /* 0-based port -> slot_id */

    /* DMA rings & tables */
    uint64_t       *dcbaa;
    uint64_t        dcbaa_phys;
    uint64_t       *scratch_array;
    uint64_t        scratch_array_phys;
    void          **scratch_pages;
    uint32_t        scratch_count;
    void           *ctrl_scratch;    /* Pre-allocated 4KB DMA scratch for control/hub queries */
    uint64_t        ctrl_scratch_phys;

    xhci_trb_t     *cmd_ring;
    uint64_t        cmd_ring_phys;
    uint32_t        cmd_enq;
    uint8_t         cmd_pcs;

    xhci_trb_t     *evt_ring;
    uint64_t        evt_ring_phys;
    uint32_t        evt_deq;
    uint8_t         evt_ccs;

    xhci_erst_entry_t *erst;
    uint64_t        erst_phys;

    /* Pending commands */
    xhci_pending_cmd_t pending_cmds[XHCI_MAX_PENDING_CMDS];

    /* Runtime state */
    uint8_t         initialized;
    uint8_t         running;
    uint8_t         irq_enabled;
    uint8_t         port_change_seen;
    uint8_t         hse_seen;
    uint32_t        events_processed;
    uint32_t        next_dev_gen;

    /* Yield hook for synchronous helpers */
    xhci_yield_cb_t yield_cb;
    void           *yield_ctx;

    /* Optional DMA lock-drop hooks */
    xhci_alloc_unlock_cb_t alloc_unlock_cb;
    xhci_alloc_relock_cb_t alloc_relock_cb;
    void           *alloc_lock_ctx;

    /* Device table (index 1..XHCI_MAX_SLOTS) */
    xhci_device_t  *devs[XHCI_MAX_SLOTS + 1];
} xhci_ctrl_t;

/* ---- Core API ----------------------------------------------------------- */

/* Helper: convert USB endpoint address (e.g. 0x00, 0x81, 0x02) to xHCI DCI (1..31) */
static inline uint8_t xhci_ep_addr_to_dci(uint8_t ep_addr) {
    uint8_t ep_num = ep_addr & 0x0Fu;
    if (ep_num == 0) return 1;
    return (uint8_t)((ep_num * 2u) + ((ep_addr & 0x80u) ? 1u : 0u));
}

/* Initialization & lifecycle */
int      xhci_init(xhci_ctrl_t *hc, volatile void *mmio, uint32_t mmio_len);
int      xhci_start(xhci_ctrl_t *hc, int enable_irq);
void     xhci_stop(xhci_ctrl_t *hc);
void     xhci_destroy(xhci_ctrl_t *hc);

/* Register optional yield callback for synchronous waits */
void     xhci_set_yield_cb(xhci_ctrl_t *hc, xhci_yield_cb_t cb, void *ctx);

/* Register optional DMA lock-drop callbacks around runtime DMA alloc/free */
void     xhci_set_dma_lock_cb(xhci_ctrl_t *hc,
                              xhci_alloc_unlock_cb_t unlock_cb,
                              xhci_alloc_relock_cb_t relock_cb,
                              void *ctx);

/* Interrupt / event ring processing */
int      xhci_ack_irq(xhci_ctrl_t *hc);          /* ISR: returns 1 if our IRQ, masks IE */
uint32_t xhci_handle_events(xhci_ctrl_t *hc);    /* DPC or polling: processes events, re-enables IE */
uint32_t xhci_get_frame_number(xhci_ctrl_t *hc); /* MFINDEX >> 3 (1ms USB frame number) */
uint32_t xhci_read_portsc(xhci_ctrl_t *hc, uint8_t port_idx);

/* Async transfer submission */
int      xhci_submit_control(xhci_ctrl_t *hc, uint8_t slot_id,
                             const usb_setup_pkt_t *setup,
                             void *data, uint32_t len,
                             xhci_xfer_cb_t cb, void *cb_ctx,
                             xhci_td_t **out_td);

int      xhci_submit_transfer(xhci_ctrl_t *hc, uint8_t slot_id, uint8_t dci,
                              void *data, uint32_t len, int is_in,
                              xhci_xfer_cb_t cb, void *cb_ctx,
                              xhci_td_t **out_td);

/* Synchronous transfer helpers (built on async + polling/yield) */
int      xhci_control_xfer_sync(xhci_ctrl_t *hc, uint8_t slot_id,
                                uint8_t bmRequestType, uint8_t bRequest,
                                uint16_t wValue, uint16_t wIndex,
                                void *data, uint16_t wLength,
                                uint32_t *actual_len, uint8_t *comp_code,
                                uint32_t timeout_ms);

int      xhci_bulk_int_xfer_sync(xhci_ctrl_t *hc, uint8_t slot_id, uint8_t dci,
                                 void *data, uint32_t len, int is_in,
                                 uint32_t *actual_len, uint8_t *comp_code,
                                 uint32_t timeout_ms);

/* Endpoint management & recovery */
int      xhci_configure_endpoints(xhci_ctrl_t *hc, uint8_t slot_id,
                                  const xhci_ep_config_t *eps, uint32_t num_eps,
                                  uint32_t drop_mask);
int      xhci_deconfigure_device(xhci_ctrl_t *hc, uint8_t slot_id);
int      xhci_reset_endpoint(xhci_ctrl_t *hc, uint8_t slot_id, uint8_t dci);
int      xhci_stop_endpoint(xhci_ctrl_t *hc, uint8_t slot_id, uint8_t dci);
int      xhci_cancel_td(xhci_ctrl_t *hc, xhci_td_t *td);

/* Enumeration, port reset & hot-plug */
int      xhci_enumerate_all(xhci_ctrl_t *hc);
int      xhci_poll_ports(xhci_ctrl_t *hc);       /* returns count of topology changes */
int      xhci_reset_device_port(xhci_ctrl_t *hc, uint8_t slot_id);
void     xhci_disconnect_device(xhci_ctrl_t *hc, uint8_t slot_id);
xhci_device_t *xhci_get_device(xhci_ctrl_t *hc, uint8_t slot_id);

/* Debug helper */
const char *xhci_speed_name(uint8_t speed);

#endif /* HWCORE_XHCI_CORE_H */
