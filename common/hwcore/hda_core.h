/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * hda_core.h - Portable Intel HD Audio (Azalia) hardware core
 *
 * Ported from Linux v6.12:
 *   include/sound/hda_register.h
 *   include/sound/hda_verbs.h
 *   sound/hda/hdac_controller.c
 *   sound/hda/hdac_stream.c
 *   sound/hda/hdac_device.c
 *   sound/pci/hda/hda_intel.c
 *   sound/pci/hda/hda_codec.c
 *   sound/pci/hda/hda_auto_parser.c
 *   sound/pci/hda/patch_realtek.c
 *   sound/pci/hda/patch_hdmi.c
 *   sound/hda/hdmi_chmap.c
 *
 * Target environments:
 *   - Bare-metal QEMU test harness (tests/qemu/)
 *   - Windows 98 / 98SE WDM PortCls driver (drivers/audio_hda/hda98.c)
 *
 * Rules: no OS headers (osal.h + stdint.h + stddef.h only), no locking,
 * no 64-bit division, no floating point.
 */
#ifndef HWCORE_HDA_CORE_H
#define HWCORE_HDA_CORE_H

#include "osal.h"
#include <stdint.h>
#include <stddef.h>

/* =========================================================================
 * Intel HDA Controller MMIO Registers
 * ========================================================================= */
#define HDA_REG_GCAP        0x00
#define HDA_REG_VMIN        0x02
#define HDA_REG_VMAJ        0x03
#define HDA_REG_OUTPAY      0x04
#define HDA_REG_INPAY       0x06
#define HDA_REG_GCTL        0x08
#define HDA_REG_WAKEEN      0x0C
#define HDA_REG_STATESTS    0x0E
#define HDA_REG_GSTS        0x10
#define HDA_REG_INTCTL      0x20
#define HDA_REG_INTSTS      0x24
#define HDA_REG_WALLCLK     0x30
#define HDA_REG_SSYNC       0x38
#define HDA_REG_CORBLBASE   0x40
#define HDA_REG_CORBUBASE   0x44
#define HDA_REG_CORBWP      0x48
#define HDA_REG_CORBRP      0x4A
#define HDA_REG_CORBCTL     0x4C
#define HDA_REG_CORBSTS     0x4D
#define HDA_REG_CORBSIZE    0x4E
#define HDA_REG_RIRBLBASE   0x50
#define HDA_REG_RIRBUBASE   0x54
#define HDA_REG_RIRBWP      0x58
#define HDA_REG_RINTCNT     0x5A
#define HDA_REG_RIRBCTL     0x5C
#define HDA_REG_RIRBSTS     0x5D
#define HDA_REG_RIRBSIZE    0x5E
#define HDA_REG_ICW         0x60
#define HDA_REG_IRR         0x64
#define HDA_REG_ICS         0x68
#define HDA_REG_DPLBASE     0x70
#define HDA_REG_DPUBASE     0x74

#define HDA_PCI_TCSEL           0x44
#define HDA_PCI_TCSEL_MASK      0x07u
#define HDA_PCI_CGCTL           0x48
#define HDA_PCI_CGCTL_MISCBDCGE (1u << 6)
#define HDA_PCI_DEVC            0x78
#define HDA_PCI_DEVC_NOSNOOP    (1u << 11)

/* Stream Descriptor Registers (offset from 0x80 + idx * 0x20) */
#define HDA_SD_CTL          0x00
#define HDA_SD_CTL_3B       0x02
#define HDA_SD_STS          0x03
#define HDA_SD_LPIB         0x04
#define HDA_SD_CBL          0x08
#define HDA_SD_LVI          0x0C
#define HDA_SD_FIFOW        0x0E
#define HDA_SD_FIFOS        0x10
#define HDA_SD_FMT          0x12
#define HDA_SD_BDPL         0x18
#define HDA_SD_BDPU         0x1C

/* Controller register bits */
#define HDA_GCTL_RESET      (1u << 0)
#define HDA_GCTL_FCNTRL     (1u << 1)
#define HDA_GCTL_UNSOL      (1u << 8)

#define HDA_INTCTL_GIE      (1u << 31)
#define HDA_INTCTL_CIE      (1u << 30)

#define HDA_INTSTS_GIS      (1u << 31)
#define HDA_INTSTS_CIS      (1u << 30)

#define HDA_CORBRP_RST      (1u << 15)
#define HDA_CORBCTL_CMEIE   (1u << 0)
#define HDA_CORBCTL_RUN     (1u << 1)

#define HDA_RIRBWP_RST      (1u << 15)
#define HDA_RIRBCTL_IRQ_EN  (1u << 0)
#define HDA_RIRBCTL_RUN     (1u << 1)
#define HDA_RIRBCTL_OIC     (1u << 2)

#define HDA_RIRBSTS_IRQ     (1u << 0)
#define HDA_RIRBSTS_OIS     (1u << 2)
#define HDA_RIRBSTS_MASK    (HDA_RIRBSTS_IRQ | HDA_RIRBSTS_OIS)

#define HDA_RIRB_EX_UNSOL   (1u << 4)

#define HDA_ICS_ICB         (1u << 0)
#define HDA_ICS_IRV         (1u << 1)

/* Stream Descriptor CTL / STS bits */
#define HDA_SD_CTL_SRST     (1u << 0)
#define HDA_SD_CTL_RUN      (1u << 1)
#define HDA_SD_CTL_IOCE     (1u << 2)
#define HDA_SD_CTL_FEIE     (1u << 3)
#define HDA_SD_CTL_DEIE     (1u << 4)
#define HDA_SD_CTL_INT_MASK (HDA_SD_CTL_IOCE | HDA_SD_CTL_FEIE | HDA_SD_CTL_DEIE)
#define HDA_SD_CTL_STRM_SHIFT 20

#define HDA_SD_STS_BCIS     (1u << 2)
#define HDA_SD_STS_FIFOE    (1u << 3)
#define HDA_SD_STS_DESE     (1u << 4)
#define HDA_SD_STS_FIFORDY  (1u << 5)
#define HDA_SD_STS_INT_MASK (HDA_SD_STS_BCIS | HDA_SD_STS_FIFOE | HDA_SD_STS_DESE)

/* =========================================================================
 * HDA Codec Verbs & Parameters (from Linux include/sound/hda_verbs.h)
 * ========================================================================= */
#define HDA_VERB(cad, nid, verb, param) \
    ((((uint32_t)(cad) & 0xFu) << 28) | (((uint32_t)(nid) & 0x7Fu) << 20) | \
     (((uint32_t)(verb) & 0xFFFu) << 8) | ((uint32_t)(param) & 0xFFu))

#define HDA_VERB16(cad, nid, verb4, param16) \
    ((((uint32_t)(cad) & 0xFu) << 28) | (((uint32_t)(nid) & 0x7Fu) << 20) | \
     (((uint32_t)(verb4) & 0xFu) << 16) | ((uint32_t)(param16) & 0xFFFFu))

#define HDA_NODE_ROOT                   0x00u

/* Function Group Types */
#define HDA_GRP_AUDIO_FUNCTION          0x01u

/* Widget Types */
#define HDA_WID_AUD_OUT                 0x0u
#define HDA_WID_AUD_IN                  0x1u
#define HDA_WID_AUD_MIX                 0x2u
#define HDA_WID_AUD_SEL                 0x3u
#define HDA_WID_PIN                     0x4u
#define HDA_WID_POWER                   0x5u
#define HDA_WID_VOL_KNB                 0x6u
#define HDA_WID_BEEP                    0x7u
#define HDA_WID_VENDOR                  0xFu

/* GET Verbs (12-bit) */
#define HDA_VERB_GET_STREAM_FORMAT      0xA00u
#define HDA_VERB_GET_AMP_GAIN_MUTE      0xB00u
#define HDA_VERB_PARAMETERS             0xF00u
#define HDA_VERB_GET_CONNECT_SEL        0xF01u
#define HDA_VERB_GET_CONNECT_LIST       0xF02u
#define HDA_VERB_GET_POWER_STATE        0xF05u
#define HDA_VERB_GET_CONV               0xF06u
#define HDA_VERB_GET_PIN_WIDGET_CONTROL 0xF07u
#define HDA_VERB_GET_UNSOL_RESPONSE     0xF08u
#define HDA_VERB_GET_PIN_SENSE          0xF09u
#define HDA_VERB_GET_EAPD_BTLENABLE     0xF0Cu
#define HDA_VERB_GET_DIGI_CONVERT_1     0xF0Du
#define HDA_VERB_GET_CONFIG_DEFAULT     0xF1Cu
#define HDA_VERB_GET_SUBSYSTEM_ID       0xF20u
#define HDA_VERB_GET_HDMI_ELDD          0xF2Fu
#define HDA_VERB_INTEL_GET_VENDOR       0xF81u

/* SET Verbs (4-bit payload16) */
#define HDA_VERB4_SET_STREAM_FORMAT     0x2u
#define HDA_VERB4_SET_AMP_GAIN_MUTE     0x3u

/* SET Verbs (12-bit payload8) */
#define HDA_VERB_SET_CONNECT_SEL        0x701u
#define HDA_VERB_SET_POWER_STATE        0x705u
#define HDA_VERB_SET_CHANNEL_STREAMID   0x706u
#define HDA_VERB_SET_PIN_WIDGET_CONTROL 0x707u
#define HDA_VERB_SET_UNSOLICITED_ENABLE 0x708u
#define HDA_VERB_SET_PIN_SENSE          0x709u
#define HDA_VERB_SET_EAPD_BTLENABLE     0x70Cu
#define HDA_VERB_SET_DIGI_CONVERT_1     0x70Du
#define HDA_VERB_SET_DIGI_CONVERT_2     0x70Eu
#define HDA_VERB_SET_CVT_CHAN_COUNT     0x72Du
#define HDA_VERB_SET_HDMI_DIP_INDEX     0x730u
#define HDA_VERB_SET_HDMI_DIP_DATA      0x731u
#define HDA_VERB_SET_HDMI_DIP_XMIT      0x732u
#define HDA_VERB_SET_ASP_CHAN_SLOT      0x734u
#define HDA_VERB_SET_DEV_SEL            0x735u
#define HDA_VERB_INTEL_SET_VENDOR       0x781u
#define HDA_VERB_SET_CODEC_RESET        0x7FFu

/* Intel HDMI Vendor Bits & Digital / DIP Constants */
#define HDA_INTEL_EN_ALL_PIN_CVTS       0x01u
#define HDA_INTEL_EN_DP12               0x02u
#define HDA_DIG1_ENABLE                 0x01u
#define HDA_DIP_XMIT_DISABLE            0x00u
#define HDA_DIP_XMIT_BEST               0xC0u

/* Parameter IDs */
#define HDA_PAR_VENDOR_ID               0x00u
#define HDA_PAR_SUBSYSTEM_ID            0x01u
#define HDA_PAR_REV_ID                  0x02u
#define HDA_PAR_NODE_COUNT              0x04u
#define HDA_PAR_FUNCTION_TYPE           0x05u
#define HDA_PAR_AUDIO_FG_CAP            0x08u
#define HDA_PAR_AUDIO_WIDGET_CAP        0x09u
#define HDA_PAR_PCM                     0x0Au
#define HDA_PAR_STREAM                  0x0Bu
#define HDA_PAR_PIN_CAP                 0x0Cu
#define HDA_PAR_AMP_IN_CAP              0x0Du
#define HDA_PAR_CONNLIST_LEN            0x0Eu
#define HDA_PAR_POWER_STATE             0x0Fu
#define HDA_PAR_AMP_OUT_CAP             0x12u
#define HDA_PAR_DEVLIST_LEN             0x15u

/* Audio Widget Capabilities */
#define HDA_WCAP_STEREO                 (1u << 0)
#define HDA_WCAP_IN_AMP                 (1u << 1)
#define HDA_WCAP_OUT_AMP                (1u << 2)
#define HDA_WCAP_AMP_OVRD               (1u << 3)
#define HDA_WCAP_FORMAT_OVRD            (1u << 4)
#define HDA_WCAP_UNSOL_CAP              (1u << 7)
#define HDA_WCAP_CONN_LIST              (1u << 8)
#define HDA_WCAP_DIGITAL                (1u << 9)
#define HDA_WCAP_POWER                  (1u << 10)
#define HDA_WCAP_TYPE_SHIFT             20
#define HDA_WCAP_TYPE_MASK              (0xFu << 20)

/* Pin Capabilities */
#define HDA_PINCAP_TRIG_REQ             (1u << 1)
#define HDA_PINCAP_PRES_DETECT          (1u << 2)
#define HDA_PINCAP_HP_DRV               (1u << 3)
#define HDA_PINCAP_OUT                  (1u << 4)
#define HDA_PINCAP_IN                   (1u << 5)
#define HDA_PINCAP_HDMI                 (1u << 7)
#define HDA_PINCAP_VREF_SHIFT           8
#define HDA_PINCAP_VREF_HIZ             (1u << 0)
#define HDA_PINCAP_VREF_50              (1u << 1)
#define HDA_PINCAP_VREF_80              (1u << 4)
#define HDA_PINCAP_VREF_100             (1u << 5)
#define HDA_PINCAP_EAPD                 (1u << 16)
#define HDA_PINCAP_DP                   (1u << 24)

/* Pin Widget Control */
#define HDA_PINCTL_VREF_HIZ             0x00u
#define HDA_PINCTL_VREF_50              0x01u
#define HDA_PINCTL_VREF_80              0x04u
#define HDA_PINCTL_VREF_100             0x05u
#define HDA_PINCTL_IN_EN                (1u << 5)
#define HDA_PINCTL_OUT_EN               (1u << 6)
#define HDA_PINCTL_HP_EN                (1u << 7)

/* Pin Sense */
#define HDA_PINSENSE_ELDV               (1u << 30)
#define HDA_PINSENSE_PRESENCE           (1u << 31)

/* EAPD/BTL */
#define HDA_EAPDBTL_EAPD                (1u << 1)

/* Unsolicited Enable */
#define HDA_UNSOL_ENABLED               (1u << 7)
#define HDA_UNSOL_RES_TAG_SHIFT         26

/* Amp Capabilities */
#define HDA_AMPCAP_OFFSET(c)            ((uint8_t)((c) & 0x7Fu))
#define HDA_AMPCAP_NUM_STEPS(c)         ((uint8_t)(((c) >> 8) & 0x7Fu))
#define HDA_AMPCAP_STEP_SIZE(c)         ((uint8_t)(((c) >> 16) & 0x7Fu))
#define HDA_AMPCAP_MUTE(c)              ((uint8_t)(((c) >> 31) & 1u))

/* Set Amp Gain/Mute payload bits */
#define HDA_AMP_MUTE                    (1u << 7)
#define HDA_AMP_GAIN_MASK               0x7Fu
#define HDA_AMP_SET_INDEX_SHIFT         8
#define HDA_AMP_SET_RIGHT               (1u << 12)
#define HDA_AMP_SET_LEFT                (1u << 13)
#define HDA_AMP_SET_INPUT               (1u << 14)
#define HDA_AMP_SET_OUTPUT              (1u << 15)

/* Configuration Default fields */
#define HDA_DEFCFG_MISC(c)              (((c) >> 8) & 0xFu)
#define HDA_DEFCFG_MISC_NO_PRESENCE     (1u << 0)
#define HDA_DEFCFG_DEVICE(c)            (((c) >> 20) & 0xFu)
#define HDA_DEFCFG_PORT_CONN(c)         (((c) >> 30) & 0x3u)

#define HDA_PORT_CONN_JACK              0u
#define HDA_PORT_CONN_NONE              1u
#define HDA_PORT_CONN_FIXED             2u
#define HDA_PORT_CONN_BOTH              3u

/* Jack device types */
#define HDA_JACK_LINE_OUT               0x0u
#define HDA_JACK_SPEAKER                0x1u
#define HDA_JACK_HP_OUT                 0x2u
#define HDA_JACK_CD                     0x3u
#define HDA_JACK_SPDIF_OUT              0x4u
#define HDA_JACK_DIG_OTHER_OUT          0x5u
#define HDA_JACK_LINE_IN                0x8u
#define HDA_JACK_AUX                    0x9u
#define HDA_JACK_MIC_IN                 0xAu

/* Stream format bits */
#define HDA_FMT_BITS_8                  (0u << 4)
#define HDA_FMT_BITS_16                 (1u << 4)
#define HDA_FMT_BITS_20                 (2u << 4)
#define HDA_FMT_BITS_24                 (3u << 4)
#define HDA_FMT_BITS_32                 (4u << 4)

/* =========================================================================
 * Core Data Structures
 * ========================================================================= */
#define HDA_MAX_CODECS          15
#define HDA_MAX_WIDGETS         64
#define HDA_MAX_CONNS           16
#define HDA_MAX_PATH_LEN        8
#define HDA_MAX_OUT_PATHS       4
#define HDA_MAX_HDMI_PATHS      9
#define HDA_UNSOL_QUEUE_SIZE    16
#define HDA_DEFAULT_HP_TAG      1u

typedef struct hda_bdl_entry {
    uint32_t addr_lo;
    uint32_t addr_hi;
    uint32_t length;
    uint32_t flags; /* bit 0 = IOC */
} __attribute__((packed)) hda_bdl_entry_t;

typedef struct hda_widget {
    uint8_t  nid;
    uint8_t  type;
    uint8_t  conn_len;
    uint8_t  conn[HDA_MAX_CONNS];
    uint32_t wcap;
    uint32_t pin_cap;
    uint32_t def_cfg;
    uint32_t amp_in_cap;
    uint32_t amp_out_cap;
} hda_widget_t;

typedef struct hda_amp_ctl {
    uint8_t valid;
    uint8_t nid;
    uint8_t is_out;     /* 1 = output amp, 0 = input amp */
    uint8_t index;      /* input amp connection index (0 for output amps) */
    uint8_t num_steps;
    uint8_t step_size;  /* in 0.25 dB - 1 units: step = (step_size + 1) * 0.25 dB */
    uint8_t offset;     /* step corresponding to 0 dB */
    uint8_t can_mute;
} hda_amp_ctl_t;

typedef struct hda_path {
    uint8_t valid;
    uint8_t is_capture;
    uint8_t conv_nid;
    uint8_t pin_nid;
    uint8_t pin_dev;
    uint8_t pin_port_conn;
    uint8_t pin_cap_eapd;
    uint8_t pin_cap_hp;
    uint8_t pin_cap_pres;
    uint8_t pin_cap_vref;
    uint8_t len;                    /* sink..source hop count */
    uint8_t nids[HDA_MAX_PATH_LEN]; /* out: [pin, ..., dac]; in: [adc, ..., pin] */
    uint8_t conn_idx[HDA_MAX_PATH_LEN];
    hda_amp_ctl_t vol_amp;
    hda_amp_ctl_t mute_amp;
    hda_amp_ctl_t pin_mute_amp;     /* output pin mute amp for jack auto-mute */
} hda_path_t;

typedef struct hda_hdmi_path {
    uint8_t valid;
    uint8_t pin_nid;
    uint8_t conv_nid;
    uint8_t conn_idx;
    uint8_t conn_len;
    uint8_t pin_cap_dp;
    uint8_t dev_list_len;
    uint8_t present;
    uint8_t eld_valid;
    uint8_t is_dp;
    hda_amp_ctl_t pin_out_amp;
} hda_hdmi_path_t;

typedef struct hda_hdmi_dev {
    uint8_t  found;
    uint8_t  cad;
    uint8_t  afg_nid;
    uint8_t  num_paths;
    uint32_t vendor_id;
    uint32_t afg_amp_out_cap;
    hda_hdmi_path_t paths[HDA_MAX_HDMI_PATHS];
} hda_hdmi_dev_t;

typedef struct hda_stream {
    uint8_t          index;      /* global SD index: 0..num_iss-1 input, num_iss.. output */
    uint8_t          tag;        /* stream tag 1..15 */
    uint8_t          is_capture;
    uint8_t          running;
    uint32_t         sd_offset;  /* 0x80 + index * 0x20 */
    uint16_t         format;
    uint32_t         buf_size;
    hda_bdl_entry_t *bdl;
    uint64_t         bdl_phys;
    uint16_t         bdl_entries;
} hda_stream_t;

typedef struct hda_dev {
    volatile void *mmio;

    /* Controller capabilities */
    uint16_t gcap;
    uint8_t  vmaj;
    uint8_t  vmin;
    uint8_t  num_iss;
    uint8_t  num_oss;
    uint8_t  num_bss;
    uint16_t statests;

    /* CORB / RIRB ring DMA */
    void     *rb_va;
    uint64_t  rb_phys;
    uint32_t *corb;
    uint32_t *rirb;
    uint16_t  corb_size;
    uint16_t  rirb_size;
    uint16_t  corb_wp;
    uint16_t  rirb_rp;
    uint8_t   use_corb_rirb;
    uint8_t   rirb_irq_en;

    /* Unsolicited response ring (filled whenever RIRB is drained) */
    uint32_t  unsol_res[HDA_UNSOL_QUEUE_SIZE];
    uint32_t  unsol_ex[HDA_UNSOL_QUEUE_SIZE];
    uint8_t   unsol_head;
    uint8_t   unsol_tail;

    /* Discovered analog codec */
    uint8_t   codec_found;
    uint8_t   cad;
    uint32_t  vendor_id;
    uint32_t  subsys_id;
    uint32_t  rev_id;
    uint8_t   afg_nid;
    uint32_t  afg_amp_in_cap;
    uint32_t  afg_amp_out_cap;
    uint32_t  afg_pcm_cap;
    uint32_t  afg_stream_cap;
    uint8_t   num_widgets;
    hda_widget_t widgets[HDA_MAX_WIDGETS];

    /* Parsed output and input paths */
    uint8_t   num_out_paths;
    hda_path_t out_paths[HDA_MAX_OUT_PATHS];
    hda_path_t in_path;
    int8_t    hp_path_idx;
    int8_t    spk_path_idx;
    uint8_t   auto_mute_enabled;
    uint8_t   hp_plugged;
    uint8_t   hp_unsol_tag;

    /* Software-mirrored KS volume (1/65536 dB) and mute state */
    int32_t   out_vol_l;
    int32_t   out_vol_r;
    uint8_t   out_mute;
    uint8_t   soft_vol_enabled;
    int32_t   in_vol_l;
    int32_t   in_vol_r;
    uint8_t   in_mute;

    /* Default primary output & input stream descriptors */
    hda_stream_t out_stream;
    hda_stream_t in_stream;

    /* Secondary HDMI/DP digital codec (simultaneous mirror playback) */
    uint8_t   disable_hdmi;
    hda_hdmi_dev_t hdmi;
} hda_dev_t;

/* =========================================================================
 * Public API
 * ========================================================================= */

/* Controller lifecycle */
int  hda_init(hda_dev_t *hda, volatile void *mmio, uint8_t enable_rirb_irq);
void hda_shutdown(hda_dev_t *hda);
int  hda_reset_controller(hda_dev_t *hda);

/* Verb transport (CORB/RIRB with automatic Immediate Command fallback) */
int  hda_verb(hda_dev_t *hda, uint8_t cad, uint8_t nid, uint16_t verb, uint8_t param, uint32_t *resp);
int  hda_verb16(hda_dev_t *hda, uint8_t cad, uint8_t nid, uint8_t verb4, uint16_t param16, uint32_t *resp);
int  hda_send_raw_verb(hda_dev_t *hda, uint32_t cmd, uint32_t *resp);

/* Codec discovery, widget graph parsing & path setup */
int  hda_probe_codecs(hda_dev_t *hda);
int  hda_probe_hdmi_late(hda_dev_t *hda);
void hda_hdmi_refresh_sense(hda_dev_t *hda);
void hda_dump_paths(const hda_dev_t *hda);

/* Jack sense & unsolicited response auto-mute */
void hda_poll_rirb(hda_dev_t *hda);
int  hda_process_unsol(hda_dev_t *hda);
int  hda_update_jack_sense(hda_dev_t *hda);

/* Stream format encoding (8/16/20/24/32-bit, 1..8 ch, 8k..192kHz). Returns 0 on invalid. */
uint16_t hda_encode_format(uint32_t sample_rate, uint16_t bits, uint16_t channels);

/* Stream descriptor setup & control */
int      hda_stream_alloc_bdl(hda_stream_t *s);
int      hda_stream_reset(hda_dev_t *hda, hda_stream_t *s);
int      hda_stream_setup(hda_dev_t *hda, hda_stream_t *s,
                          uint64_t dma_phys, uint32_t buf_size,
                          uint16_t num_frags, uint16_t hda_fmt);
void     hda_stream_start(hda_dev_t *hda, hda_stream_t *s);
void     hda_stream_stop(hda_dev_t *hda, hda_stream_t *s);
uint32_t hda_stream_get_lpib(hda_dev_t *hda, const hda_stream_t *s);
uint8_t  hda_stream_read_sts(hda_dev_t *hda, const hda_stream_t *s);
void     hda_stream_ack_sts(hda_dev_t *hda, const hda_stream_t *s, uint8_t mask);

/* Amp gain/mute helpers (Windows KS 1/65536 dB <-> HDA steps / Q15, 32-bit math only) */
void     hda_amp_get_ks_range(const hda_amp_ctl_t *amp,
                              int32_t *min_db, int32_t *max_db, uint32_t *step_db);
uint8_t  hda_amp_ks_db_to_step(const hda_amp_ctl_t *amp, int32_t db_val);
int32_t  hda_amp_step_to_ks_db(const hda_amp_ctl_t *amp, uint8_t step);
uint16_t hda_ks_db_to_q15(int32_t db_val);

/* High-level master output & capture volume/mute controls (channel: 0=L, 1=R, -1=both) */
void     hda_set_soft_vol_mode(hda_dev_t *hda, uint8_t enable);
void     hda_get_output_vol_range(const hda_dev_t *hda,
                                  int32_t *min_db, int32_t *max_db, uint32_t *step_db);
void     hda_get_input_vol_range(const hda_dev_t *hda,
                                 int32_t *min_db, int32_t *max_db, uint32_t *step_db);
int      hda_set_output_volume(hda_dev_t *hda, int channel, int32_t db_val);
int32_t  hda_get_output_volume(const hda_dev_t *hda, int channel);
int      hda_set_output_mute(hda_dev_t *hda, uint8_t mute);
uint8_t  hda_get_output_mute(const hda_dev_t *hda);
int      hda_set_input_volume(hda_dev_t *hda, int channel, int32_t db_val);
int32_t  hda_get_input_volume(const hda_dev_t *hda, int channel);
int      hda_set_input_mute(hda_dev_t *hda, uint8_t mute);
uint8_t  hda_get_input_mute(const hda_dev_t *hda);

#endif /* HWCORE_HDA_CORE_H */
