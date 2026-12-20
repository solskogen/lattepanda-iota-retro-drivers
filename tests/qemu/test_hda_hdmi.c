/*
 * test_hda_hdmi.c - Bare-metal test of common/hwcore/hda_core.c against a
 * dual-codec HDA topology (LattePanda Iota):
 *   - CAD 0: Realtek ALC269VC (0x10EC0269) analog HP + SPK + MIC
 *   - CAD 2: Intel AlderLake-P HDMI/DP (0x8086281C) with hidden pins unlocked by 0x781
 */
#include "libk.h"
#include "hda_core.h"

#define MOCK_MMIO_SIZE  0x400u
#define MAX_MOCK_NIDS   0x30u

static uint8_t  g_mmio_buf[MOCK_MMIO_SIZE];
static hda_dev_t g_hda;

static uint16_t g_corb_rp = 0;
static uint16_t g_rirb_wp = 0;

/* Mock ALC269VC (CAD 0) shadow registers */
static uint8_t  g_alc_pinctl[MAX_MOCK_NIDS];
static uint8_t  g_alc_eapd[MAX_MOCK_NIDS];
static uint8_t  g_alc_stream[MAX_MOCK_NIDS];
static uint16_t g_alc_fmt[MAX_MOCK_NIDS];
static uint8_t  g_alc_out_l[MAX_MOCK_NIDS];
static uint8_t  g_alc_out_r[MAX_MOCK_NIDS];
static uint32_t g_hp_pin_sense = 0u;

/* Mock Intel HDMI (CAD 2) shadow registers */
static uint16_t g_mock_statests = 0x0005u; /* CAD 0 (ALC269VC) + CAD 2 (Intel HDMI) */
static uint32_t g_hdmi_pin_sense[MAX_MOCK_NIDS];
static uint32_t g_hdmi_eldd[MAX_MOCK_NIDS];
static uint8_t  g_hdmi_unwired_pin = 0u; /* When non-zero, nid 0x08 reports conn_len=0 */

static uint8_t  g_hdmi_vendor_reg = 0u;
static uint8_t  g_hdmi_pinctl[MAX_MOCK_NIDS];
static uint8_t  g_hdmi_stream[MAX_MOCK_NIDS];
static uint16_t g_hdmi_fmt[MAX_MOCK_NIDS];
static uint8_t  g_hdmi_digi1[MAX_MOCK_NIDS];
static uint8_t  g_hdmi_chcnt[MAX_MOCK_NIDS];
static uint8_t  g_hdmi_conn_sel[MAX_MOCK_NIDS];
static uint8_t  g_hdmi_dev_sel[MAX_MOCK_NIDS];
static uint8_t  g_hdmi_out_l[MAX_MOCK_NIDS];
static uint8_t  g_hdmi_slot[MAX_MOCK_NIDS][8];
static uint8_t  g_hdmi_dip_idx[MAX_MOCK_NIDS];
static uint8_t  g_hdmi_dip_xmit[MAX_MOCK_NIDS];
static uint8_t  g_hdmi_dip_buf[MAX_MOCK_NIDS][32];
static uint8_t  g_hdmi_dip_len[MAX_MOCK_NIDS];

static inline uint8_t  m_r8 (uint32_t o) { return g_mmio_buf[o]; }
static inline uint16_t m_r16(uint32_t o) { return *(volatile uint16_t *)(g_mmio_buf + o); }
static inline uint32_t m_r32(uint32_t o) { return *(volatile uint32_t *)(g_mmio_buf + o); }
static inline void m_w8 (uint32_t o, uint8_t  v) { g_mmio_buf[o] = v; }
static inline void m_w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(g_mmio_buf + o) = v; }
static inline void m_w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(g_mmio_buf + o) = v; }

static void rirb_push(uint32_t resp, uint32_t ex) {
    if (!g_hda.rirb || g_hda.rirb_size == 0u) return;
    g_rirb_wp = (uint16_t)((g_rirb_wp + 1u) & (g_hda.rirb_size - 1u));
    g_hda.rirb[(uint32_t)g_rirb_wp * 2u]      = resp;
    g_hda.rirb[(uint32_t)g_rirb_wp * 2u + 1u] = ex;
    m_w16(HDA_REG_RIRBWP, g_rirb_wp);
    if (m_r8(HDA_REG_RIRBCTL) & HDA_RIRBCTL_IRQ_EN) {
        m_w8(HDA_REG_RIRBSTS, (uint8_t)(m_r8(HDA_REG_RIRBSTS) | HDA_RIRBSTS_IRQ));
    }
}

static uint32_t alc269_verb(uint8_t nid, uint16_t verb, uint16_t param) {
    if (nid >= MAX_MOCK_NIDS) return 0u;
    if (verb == HDA_VERB4_SET_STREAM_FORMAT) { g_alc_fmt[nid] = param; return 0u; }
    if (verb == HDA_VERB4_SET_AMP_GAIN_MUTE) {
        uint8_t val = (uint8_t)(param & 0xFFu);
        if (param & HDA_AMP_SET_OUTPUT) {
            if (param & HDA_AMP_SET_LEFT)  g_alc_out_l[nid] = val;
            if (param & HDA_AMP_SET_RIGHT) g_alc_out_r[nid] = val;
        }
        return 0u;
    }
    switch (verb) {
    case HDA_VERB_PARAMETERS:
        if (nid == HDA_NODE_ROOT) {
            if (param == HDA_PAR_VENDOR_ID)  return 0x10EC0269u;
            if (param == HDA_PAR_NODE_COUNT) return (0x01u << 16) | 1u;
            return 0u;
        }
        if (nid == 0x01u) {
            if (param == HDA_PAR_FUNCTION_TYPE) return HDA_GRP_AUDIO_FUNCTION;
            if (param == HDA_PAR_NODE_COUNT)    return (0x02u << 16) | 0x22u;
            if (param == HDA_PAR_AMP_OUT_CAP)   return (1u << 31) | (1u << 16) | (64u << 8) | 64u;
            return 0u;
        }
        switch (nid) {
        case 0x02u:
        case 0x03u:
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_AUD_OUT << HDA_WCAP_TYPE_SHIFT) | HDA_WCAP_STEREO | HDA_WCAP_OUT_AMP | HDA_WCAP_AMP_OVRD | HDA_WCAP_POWER;
            if (param == HDA_PAR_AMP_OUT_CAP) return (1u << 31) | (1u << 16) | (64u << 8) | 64u;
            return 0u;
        case 0x08u:
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_AUD_IN << HDA_WCAP_TYPE_SHIFT) | HDA_WCAP_STEREO | HDA_WCAP_CONN_LIST | HDA_WCAP_POWER;
            if (param == HDA_PAR_CONNLIST_LEN) return 1u;
            return 0u;
        case 0x0Cu:
        case 0x0Du:
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_AUD_MIX << HDA_WCAP_TYPE_SHIFT) | HDA_WCAP_STEREO | HDA_WCAP_CONN_LIST;
            if (param == HDA_PAR_CONNLIST_LEN) return 1u;
            return 0u;
        case 0x14u:
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_PIN << HDA_WCAP_TYPE_SHIFT) | HDA_WCAP_STEREO | HDA_WCAP_OUT_AMP | HDA_WCAP_AMP_OVRD | HDA_WCAP_CONN_LIST | HDA_WCAP_POWER;
            if (param == HDA_PAR_AMP_OUT_CAP)  return (1u << 31);
            if (param == HDA_PAR_PIN_CAP)      return HDA_PINCAP_OUT | HDA_PINCAP_EAPD;
            if (param == HDA_PAR_CONNLIST_LEN) return 1u;
            return 0u;
        case 0x15u:
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_PIN << HDA_WCAP_TYPE_SHIFT) | HDA_WCAP_STEREO | HDA_WCAP_OUT_AMP | HDA_WCAP_AMP_OVRD | HDA_WCAP_CONN_LIST | HDA_WCAP_UNSOL_CAP | HDA_WCAP_POWER;
            if (param == HDA_PAR_AMP_OUT_CAP)  return (1u << 31);
            if (param == HDA_PAR_PIN_CAP)      return HDA_PINCAP_OUT | HDA_PINCAP_HP_DRV | HDA_PINCAP_PRES_DETECT | HDA_PINCAP_EAPD;
            if (param == HDA_PAR_CONNLIST_LEN) return 1u;
            return 0u;
        case 0x18u:
            if (param == HDA_PAR_AUDIO_WIDGET_CAP) return (HDA_WID_PIN << HDA_WCAP_TYPE_SHIFT) | HDA_WCAP_POWER;
            if (param == HDA_PAR_PIN_CAP) return HDA_PINCAP_IN | (HDA_PINCAP_VREF_80 << HDA_PINCAP_VREF_SHIFT);
            return 0u;
        default:
            if (param == HDA_PAR_AUDIO_WIDGET_CAP) return (HDA_WID_VENDOR << HDA_WCAP_TYPE_SHIFT);
            return 0u;
        }
    case HDA_VERB_GET_SUBSYSTEM_ID:       return (nid == 0x01u) ? 0x1C6C1249u : 0u;
    case HDA_VERB_GET_CONFIG_DEFAULT:
        if (nid == 0x14u) return (HDA_PORT_CONN_FIXED << 30) | (HDA_JACK_SPEAKER << 20);
        if (nid == 0x15u) return (HDA_PORT_CONN_JACK  << 30) | (HDA_JACK_HP_OUT  << 20);
        if (nid == 0x18u) return (HDA_PORT_CONN_JACK  << 30) | (HDA_JACK_MIC_IN  << 20);
        return (HDA_PORT_CONN_NONE << 30);
    case HDA_VERB_GET_CONNECT_LIST:
        if (nid == 0x0Cu) return 0x02u;
        if (nid == 0x0Du) return 0x03u;
        if (nid == 0x14u) return 0x0Du;
        if (nid == 0x15u) return 0x0Cu;
        if (nid == 0x08u) return 0x18u;
        return 0u;
    case HDA_VERB_SET_CHANNEL_STREAMID:   g_alc_stream[nid] = (uint8_t)param; return 0u;
    case HDA_VERB_SET_PIN_WIDGET_CONTROL: g_alc_pinctl[nid] = (uint8_t)param; return 0u;
    case HDA_VERB_SET_EAPD_BTLENABLE:     g_alc_eapd[nid]   = (uint8_t)param; return 0u;
    case HDA_VERB_GET_PIN_SENSE:          return (nid == 0x15u) ? g_hp_pin_sense : 0u;
    default: return 0u;
    }
}

static uint32_t intel_hdmi_verb(uint8_t nid, uint16_t verb, uint16_t param) {
    if (nid >= MAX_MOCK_NIDS) return 0u;
    if (verb == HDA_VERB4_SET_STREAM_FORMAT) { g_hdmi_fmt[nid] = param; return 0u; }
    if (verb == HDA_VERB4_SET_AMP_GAIN_MUTE) {
        if ((param & HDA_AMP_SET_OUTPUT) && (param & HDA_AMP_SET_LEFT))
            g_hdmi_out_l[nid] = (uint8_t)(param & 0xFFu);
        return 0u;
    }
    switch (verb) {
    case HDA_VERB_PARAMETERS:
        if (nid == HDA_NODE_ROOT) {
            if (param == HDA_PAR_VENDOR_ID)  return 0x8086281Cu; /* Intel AlderLake-P HDMI */
            if (param == HDA_PAR_NODE_COUNT) return (0x01u << 16) | 1u;
            return 0u;
        }
        if (nid == 0x01u) {
            if (param == HDA_PAR_FUNCTION_TYPE) return HDA_GRP_AUDIO_FUNCTION;
            if (param == HDA_PAR_NODE_COUNT) {
                /* Hide pins/converters 0x05..0x08 until vendor verb 0x781 enables bit 0x01 */
                uint8_t cnt = (g_hdmi_vendor_reg & HDA_INTEL_EN_ALL_PIN_CVTS) ? 7u : 3u;
                return (0x02u << 16) | cnt;
            }
            if (param == HDA_PAR_AMP_OUT_CAP) return (1u << 31);
            return 0u;
        }
        if (nid == 0x02u) {
            if (param == HDA_PAR_AUDIO_WIDGET_CAP) return (HDA_WID_VENDOR << HDA_WCAP_TYPE_SHIFT);
            return 0u;
        }
        if (nid == 0x03u || nid == 0x05u || nid == 0x07u) {
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_AUD_OUT << HDA_WCAP_TYPE_SHIFT) | HDA_WCAP_DIGITAL | HDA_WCAP_POWER | (1u << 0);
            return 0u;
        }
        if (nid == 0x04u || nid == 0x06u || nid == 0x08u) {
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_PIN << HDA_WCAP_TYPE_SHIFT) | HDA_WCAP_STEREO | HDA_WCAP_OUT_AMP |
                       HDA_WCAP_AMP_OVRD | HDA_WCAP_CONN_LIST | HDA_WCAP_DIGITAL | HDA_WCAP_POWER;
            if (param == HDA_PAR_AMP_OUT_CAP)  return (1u << 31);
            if (param == HDA_PAR_PIN_CAP)      return HDA_PINCAP_OUT | HDA_PINCAP_HDMI | HDA_PINCAP_DP | HDA_PINCAP_PRES_DETECT;
            if (param == HDA_PAR_CONNLIST_LEN) return (g_hdmi_unwired_pin && nid == 0x08u) ? 0u : 3u;
            if (param == HDA_PAR_DEVLIST_LEN)  return 3u;
            return 0u;
        }
        return 0u;

    case HDA_VERB_INTEL_GET_VENDOR:
        return (nid == 0x02u) ? (uint32_t)g_hdmi_vendor_reg : 0u;
    case HDA_VERB_INTEL_SET_VENDOR:
        if (nid == 0x02u) g_hdmi_vendor_reg = (uint8_t)param;
        return 0u;
    case HDA_VERB_GET_CONFIG_DEFAULT:
        if (nid == 0x04u || nid == 0x06u || nid == 0x08u)
            return (HDA_PORT_CONN_JACK << 30) | (HDA_JACK_DIG_OTHER_OUT << 20);
        return (HDA_PORT_CONN_NONE << 30);
    case HDA_VERB_GET_CONNECT_LIST:
        if (g_hdmi_unwired_pin && nid == 0x08u)
            return 0u;
        if (nid == 0x04u || nid == 0x06u || nid == 0x08u)
            return (0x07u << 16) | (0x05u << 8) | 0x03u;
        return 0u;
    case HDA_VERB_GET_PIN_SENSE:
        if (g_hdmi_pin_sense[nid] != 0u)
            return g_hdmi_pin_sense[nid];
        return (nid == 0x04u) ? (HDA_PINSENSE_PRESENCE | HDA_PINSENSE_ELDV) : 0u;
    case HDA_VERB_GET_HDMI_ELDD:
        return (param == 0x05u) ? g_hdmi_eldd[nid] : 0u;
    case HDA_VERB_SET_CONNECT_SEL:        g_hdmi_conn_sel[nid] = (uint8_t)param; return 0u;
    case HDA_VERB_SET_DEV_SEL:            g_hdmi_dev_sel[nid]  = (uint8_t)param; return 0u;
    case HDA_VERB_SET_CHANNEL_STREAMID:   g_hdmi_stream[nid]   = (uint8_t)param; return 0u;
    case HDA_VERB_SET_PIN_WIDGET_CONTROL: g_hdmi_pinctl[nid]   = (uint8_t)param; return 0u;
    case HDA_VERB_SET_DIGI_CONVERT_1:     g_hdmi_digi1[nid]    = (uint8_t)param; return 0u;
    case HDA_VERB_SET_CVT_CHAN_COUNT:     g_hdmi_chcnt[nid]    = (uint8_t)param; return 0u;
    case HDA_VERB_SET_ASP_CHAN_SLOT:
        g_hdmi_slot[nid][param & 0x07u] = (uint8_t)param;
        return 0u;
    case HDA_VERB_SET_HDMI_DIP_INDEX:
        g_hdmi_dip_idx[nid] = (uint8_t)(param & 0x1Fu);
        return 0u;
    case HDA_VERB_SET_HDMI_DIP_DATA:
        if (g_hdmi_dip_idx[nid] < 32u) {
            uint8_t idx = g_hdmi_dip_idx[nid]++;
            g_hdmi_dip_buf[nid][idx] = (uint8_t)param;
            if ((uint8_t)(idx + 1u) > g_hdmi_dip_len[nid])
                g_hdmi_dip_len[nid] = (uint8_t)(idx + 1u);
        }
        return 0u;
    case HDA_VERB_SET_HDMI_DIP_XMIT:
        g_hdmi_dip_xmit[nid] = (uint8_t)param;
        return 0u;
    default:
        return 0u;
    }
}

static void process_corb_to(uint16_t wp) {
    uint16_t mask;
    if (!g_hda.corb || g_hda.corb_size == 0u) return;
    mask = (uint16_t)(g_hda.corb_size - 1u);
    while (g_corb_rp != wp) {
        uint32_t cmd, resp = 0u;
        uint8_t cad, nid, top4;
        uint16_t verb, param;

        g_corb_rp = (uint16_t)((g_corb_rp + 1u) & mask);
        cmd = g_hda.corb[g_corb_rp];
        cad = (uint8_t)((cmd >> 28) & 0x0Fu);
        nid = (uint8_t)((cmd >> 20) & 0x7Fu);
        top4 = (uint8_t)((cmd >> 16) & 0x0Fu);
        if (top4 == HDA_VERB4_SET_STREAM_FORMAT || top4 == HDA_VERB4_SET_AMP_GAIN_MUTE) {
            verb  = top4;
            param = (uint16_t)(cmd & 0xFFFFu);
        } else {
            verb  = (uint16_t)((cmd >> 8) & 0xFFFu);
            param = (uint16_t)(cmd & 0xFFu);
        }
        if (cad == 0u)
            resp = alc269_verb(nid, verb, param);
        else if (cad == 2u)
            resp = intel_hdmi_verb(nid, verb, param);
        rirb_push(resp, cad);
    }
}

/* Mock OSAL MMIO hooks */
uint8_t  osal_r8 (volatile void *b, uint32_t o) { (void)b; return (o < MOCK_MMIO_SIZE) ? m_r8(o) : 0xFFu; }
uint16_t osal_r16(volatile void *b, uint32_t o) { (void)b; return (o + 2u <= MOCK_MMIO_SIZE) ? m_r16(o) : 0xFFFFu; }
uint32_t osal_r32(volatile void *b, uint32_t o) { (void)b; return (o + 4u <= MOCK_MMIO_SIZE) ? m_r32(o) : 0xFFFFFFFFu; }
void osal_w8 (volatile void *b, uint32_t o, uint8_t v) {
    (void)b;
    if (o >= MOCK_MMIO_SIZE) return;
    if (o == HDA_REG_RIRBSTS || o == HDA_REG_CORBSTS) m_w8(o, (uint8_t)(m_r8(o) & ~v));
    else if (o == HDA_REG_CORBSIZE || o == HDA_REG_RIRBSIZE) m_w8(o, (uint8_t)(0x40u | (v & 0x03u)));
    else m_w8(o, v);
}
void osal_w16(volatile void *b, uint32_t o, uint16_t v) {
    (void)b;
    if (o + 2u > MOCK_MMIO_SIZE) return;
    if (o == HDA_REG_STATESTS) m_w16(o, (uint16_t)(m_r16(o) & ~v));
    else if (o == HDA_REG_CORBRP) m_w16(o, (v & HDA_CORBRP_RST) ? HDA_CORBRP_RST : 0u);
    else if (o == HDA_REG_RIRBWP) { if (v & HDA_RIRBWP_RST) { g_rirb_wp = 0; m_w16(o, 0u); } }
    else if (o == HDA_REG_CORBWP) { m_w16(o, v); if (m_r8(HDA_REG_CORBCTL) & HDA_CORBCTL_RUN) process_corb_to(v); }
    else m_w16(o, v);
}
void osal_w32(volatile void *b, uint32_t o, uint32_t v) {
    (void)b;
    if (o + 4u > MOCK_MMIO_SIZE) return;
    if (o == HDA_REG_GCTL) {
        uint32_t prev = m_r32(HDA_REG_GCTL);
        m_w32(o, v);
        if (!(prev & HDA_GCTL_RESET) && (v & HDA_GCTL_RESET)) {
            m_w16(HDA_REG_STATESTS, g_mock_statests);
        }
    } else m_w32(o, v);
}

void test_main(void) {
    int rc, i;
    uint8_t sum;
    uint16_t fmt44;
    uint8_t *dma_buf;
    uint64_t dma_phys = 0;

    memset(g_mmio_buf, 0, sizeof(g_mmio_buf));
    m_w16(HDA_REG_GCAP, (4u << 12) | (4u << 8) | 0x01u);
    m_w8(HDA_REG_VMAJ, 0x01u);
    m_w8(HDA_REG_CORBSIZE, 0x42u);
    m_w8(HDA_REG_RIRBSIZE, 0x42u);

    memset(g_alc_out_l, HDA_AMP_MUTE, sizeof(g_alc_out_l));
    memset(g_alc_out_r, HDA_AMP_MUTE, sizeof(g_alc_out_r));
    memset(g_hdmi_out_l, HDA_AMP_MUTE, sizeof(g_hdmi_out_l));
    memset(g_hdmi_slot, 0xAAu, sizeof(g_hdmi_slot));
    g_hp_pin_sense = 0u;
    g_hdmi_vendor_reg = 0u;

    rc = hda_init(&g_hda, (volatile void *)g_mmio_buf, 1u);
    TEST_ASSERT(rc == 0, "hda_init failed (%d)", rc);
    TEST_ASSERT(g_hda.statests == 0x0005u, "Expected STATESTS=0x0005, got 0x%04x", g_hda.statests);

    rc = hda_probe_codecs(&g_hda);
    TEST_ASSERT(rc == 0, "hda_probe_codecs failed (%d)", rc);
    hda_dump_paths(&g_hda);

    /* Both analog ALC269VC (CAD 0) and Intel HDMI (CAD 2) must be active */
    TEST_ASSERT(g_hda.codec_found && g_hda.cad == 0u && g_hda.vendor_id == 0x10EC0269u,
                "Expected ALC269VC at CAD 0, got cad=%u vid=0x%08x", g_hda.cad, g_hda.vendor_id);
    TEST_ASSERT(g_hda.hdmi.found && g_hda.hdmi.cad == 2u && g_hda.hdmi.vendor_id == 0x8086281Cu,
                "Expected Intel HDMI at CAD 2, got found=%u cad=%u vid=0x%08x",
                g_hda.hdmi.found, g_hda.hdmi.cad, g_hda.hdmi.vendor_id);
    TEST_ASSERT((g_hdmi_vendor_reg & 0x03u) == 0x03u,
                "Intel vendor verb 0x781 not applied (reg=0x%02x)", g_hdmi_vendor_reg);
    TEST_ASSERT(g_hda.hdmi.num_paths == 3u,
                "Expected 3 HDMI paths after 0x781 unlock, got %u", g_hda.hdmi.num_paths);
    TEST_ASSERT(g_hda.hdmi.paths[0].present == 1u && g_hda.hdmi.paths[0].eld_valid == 1u,
                "Pin 0x04 should report present+ELDV");

    /* Verify unique converters, stream tag 1, DIG1 enable, channel count & ASP slots */
    TEST_ASSERT(g_hdmi_stream[0x03u] == 0x10u && g_hdmi_stream[0x05u] == 0x10u &&
                g_hdmi_stream[0x07u] == 0x10u,
                "HDMI converters did not receive stream tag 1");
    TEST_ASSERT(g_hdmi_digi1[0x03u] == HDA_DIG1_ENABLE && g_hdmi_chcnt[0x03u] == 1u,
                "Converter 0x03 DIG1=0x%02x chcnt=%u", g_hdmi_digi1[0x03u], g_hdmi_chcnt[0x03u]);
    TEST_ASSERT(g_hdmi_pinctl[0x04u] == HDA_PINCTL_OUT_EN && !(g_hdmi_out_l[0x04u] & HDA_AMP_MUTE),
                "HDMI Pin 0x04 not enabled/unmuted (ctl=0x%02x amp=0x%02x)",
                g_hdmi_pinctl[0x04u], g_hdmi_out_l[0x04u]);
    TEST_ASSERT(g_hdmi_slot[0x04u][0] == 0x00u && g_hdmi_slot[0x04u][1] == 0x11u &&
                g_hdmi_slot[0x04u][2] == 0xF2u && g_hdmi_slot[0x04u][7] == 0xF7u,
                "HDMI ASP channel slots mismatch: 0=0x%02x 1=0x%02x 2=0x%02x 7=0x%02x",
                g_hdmi_slot[0x04u][0], g_hdmi_slot[0x04u][1],
                g_hdmi_slot[0x04u][2], g_hdmi_slot[0x04u][7]);

    /* Verify Audio InfoFrame DIP header, length & CEA-861 checksum */
    TEST_ASSERT(g_hdmi_dip_xmit[0x04u] == HDA_DIP_XMIT_BEST && g_hdmi_dip_len[0x04u] >= 9u,
                "HDMI DIP xmit=0x%02x len=%u", g_hdmi_dip_xmit[0x04u], g_hdmi_dip_len[0x04u]);
    TEST_ASSERT(g_hdmi_dip_buf[0x04u][0] == 0x84u && g_hdmi_dip_buf[0x04u][1] == 0x01u &&
                g_hdmi_dip_buf[0x04u][2] == 0x0Au && g_hdmi_dip_buf[0x04u][4] == 0x01u,
                "Audio InfoFrame header mismatch");
    sum = 0;
    for (i = 0; i < 9; i++) sum = (uint8_t)(sum + g_hdmi_dip_buf[0x04u][i]);
    TEST_ASSERT(sum == 0u, "Audio InfoFrame checksum failed (sum=0x%02x)", sum);

    /* Verify mirror stream setup at 44.1 kHz programs BOTH ALC269VC DACs and HDMI converters */
    fmt44 = hda_encode_format(44100u, 16u, 2u);
    TEST_ASSERT(fmt44 == 0x4011u, "Unexpected 44.1k fmt 0x%04x", fmt44);
    TEST_ASSERT(hda_stream_alloc_bdl(&g_hda.out_stream) == 0, "BDL alloc failed");
    dma_buf = (uint8_t *)osal_dma_alloc(4096u, 128u, &dma_phys);
    TEST_ASSERT(dma_buf != NULL, "DMA alloc failed");
    TEST_ASSERT(hda_stream_setup(&g_hda, &g_hda.out_stream, dma_phys, 4096u, 4u, fmt44) == 0,
                "hda_stream_setup failed");
    TEST_ASSERT(g_alc_fmt[0x02u] == 0x4011u && g_alc_fmt[0x03u] == 0x4011u &&
                g_hdmi_fmt[0x03u] == 0x4011u && g_hdmi_fmt[0x05u] == 0x4011u && g_hdmi_fmt[0x07u] == 0x4011u,
                "Stream format 0x4011 not mirrored across analog + HDMI converters");

    /* Verify analog HP auto-mute does NOT mute HDMI */
    g_hp_pin_sense = HDA_PINSENSE_PRESENCE;
    rirb_push((uint32_t)g_hda.hp_unsol_tag << HDA_UNSOL_RES_TAG_SHIFT, HDA_RIRB_EX_UNSOL | 0u);
    TEST_ASSERT(hda_process_unsol(&g_hda) >= 1 && g_hda.hp_plugged == 1u, "HP plug failed");
    TEST_ASSERT(g_alc_pinctl[0x14u] == 0u && g_hdmi_pinctl[0x04u] == HDA_PINCTL_OUT_EN,
                "HP plug should mute SPK only, leaving HDMI active");

    /* Verify global output mute/unmute controls HDMI pins too */
    hda_set_output_mute(&g_hda, 1u);
    TEST_ASSERT(g_hdmi_pinctl[0x04u] == 0u && (g_hdmi_out_l[0x04u] & HDA_AMP_MUTE),
                "Global mute did not mute HDMI pin 0x04");
    hda_set_output_mute(&g_hda, 0u);
    TEST_ASSERT(g_hdmi_pinctl[0x04u] == HDA_PINCTL_OUT_EN && !(g_hdmi_out_l[0x04u] & HDA_AMP_MUTE),
                "Global unmute did not unmute HDMI pin 0x04");

    hda_shutdown(&g_hda);

    /*
     * Scenario 2: Late HDMI probe + skipping unwired pin (conn_len=0) + sense/ELD refresh.
     * Simulate boot with only ALC269VC (CAD 0) in STATESTS and Pin 0x08 unwired,
     * then discover Intel HDMI (CAD 2) via hda_probe_hdmi_late() and refresh sense/ELD.
     */
    memset(g_mmio_buf, 0, sizeof(g_mmio_buf));
    memset(&g_hda, 0, sizeof(g_hda));
    g_corb_rp = 0;
    g_rirb_wp = 0;
    m_w16(HDA_REG_GCAP, (4u << 12) | (4u << 8) | 0x01u);
    m_w8(HDA_REG_VMAJ, 0x01u);
    m_w8(HDA_REG_CORBSIZE, 0x42u);
    m_w8(HDA_REG_RIRBSIZE, 0x42u);

    memset(g_hdmi_pinctl, 0, sizeof(g_hdmi_pinctl));
    memset(g_hdmi_out_l, HDA_AMP_MUTE, sizeof(g_hdmi_out_l));
    memset(g_hdmi_pin_sense, 0, sizeof(g_hdmi_pin_sense));
    memset(g_hdmi_eldd, 0, sizeof(g_hdmi_eldd));
    g_hdmi_vendor_reg = 0u;
    g_hdmi_unwired_pin = 1u;
    g_mock_statests = 0x0001u; /* Initially only CAD 0 present */

    rc = hda_init(&g_hda, (volatile void *)g_mmio_buf, 1u);
    TEST_ASSERT(rc == 0, "late hda_init failed (%d)", rc);
    rc = hda_probe_codecs(&g_hda);
    TEST_ASSERT(rc == 0 && g_hda.codec_found && !g_hda.hdmi.found,
                "Expected analog-only initial probe, got codec=%u hdmi=%u",
                g_hda.codec_found, g_hda.hdmi.found);

    /* Simulate GPU wake pulse bringing CAD 2 online; only wired pins (0x04, 0x06) selected */
    rc = hda_probe_hdmi_late(&g_hda);
    TEST_ASSERT(rc == 0 && g_hda.hdmi.found && g_hda.hdmi.cad == 2u,
                "hda_probe_hdmi_late failed (rc=%d found=%u)", rc, g_hda.hdmi.found);
    TEST_ASSERT(g_hda.hdmi.num_paths == 2u &&
                g_hda.hdmi.paths[0].pin_nid == 0x04u &&
                g_hda.hdmi.paths[1].pin_nid == 0x06u,
                "Expected only wired pins 0x04+0x06, got num=%u", g_hda.hdmi.num_paths);

    /* Update Pin 0x06 sense to DP + ELDV and refresh */
    g_hdmi_pin_sense[0x06u] = HDA_PINSENSE_PRESENCE | HDA_PINSENSE_ELDV;
    g_hdmi_eldd[0x06u] = 0x80000004u; /* Valid + byte 5 conn_type=DisplayPort (0x04) */
    hda_hdmi_refresh_sense(&g_hda);
    TEST_ASSERT(g_hda.hdmi.paths[1].present == 1u &&
                g_hda.hdmi.paths[1].eld_valid == 1u &&
                g_hda.hdmi.paths[1].is_dp == 1u,
                "hda_hdmi_refresh_sense did not update pin 0x06 DP state");

    /* Verify software master volume Q15 table & soft-vol mode (no analog double-attenuation) */
    {
        int32_t min_db = 0, max_db = 0;
        uint32_t step_db = 0;
        uint16_t prev = 32768u;
        int32_t db;

        TEST_ASSERT(hda_ks_db_to_q15(6 * 65536) == 32768u, "q15(+6dB)");
        TEST_ASSERT(hda_ks_db_to_q15(0) == 32768u, "q15(0dB)");
        TEST_ASSERT(hda_ks_db_to_q15(-6 * 65536) == 16423u, "q15(-6dB)");
        TEST_ASSERT(hda_ks_db_to_q15(-12 * 65536) == 8231u, "q15(-12dB)");
        TEST_ASSERT(hda_ks_db_to_q15(-24 * 65536) == 2068u, "q15(-24dB)");
        TEST_ASSERT(hda_ks_db_to_q15(-48 * 65536) == 130u, "q15(-48dB)");
        TEST_ASSERT(hda_ks_db_to_q15(-96 * 65536) == 0u, "q15(-96dB)");
        TEST_ASSERT(hda_ks_db_to_q15((int32_t)0x80000000u) == 0u, "q15(INT32_MIN)");
        for (db = 0; db >= -96 * 65536; db -= 32768) {
            uint16_t g = hda_ks_db_to_q15(db);
            TEST_ASSERT(g <= prev, "q15 table not monotonic at db=%d", db);
            prev = g;
        }

        hda_set_soft_vol_mode(&g_hda, 1u);
        hda_get_output_vol_range(&g_hda, &min_db, &max_db, &step_db);
        TEST_ASSERT(min_db == -64 * 65536 && max_db == 0 && step_db == 32768u,
                    "soft vol range mismatch: min=%d max=%d step=%u", min_db, max_db, step_db);

        hda_set_output_volume(&g_hda, -1, -12 * 65536);
        TEST_ASSERT(hda_get_output_volume(&g_hda, 0) == -12 * 65536 &&
                    hda_get_output_volume(&g_hda, 1) == -12 * 65536,
                    "soft vol did not store -12 dB");
        TEST_ASSERT((g_alc_out_l[0x02u] & HDA_AMP_GAIN_MASK) == 64u &&
                    (g_alc_out_l[0x03u] & HDA_AMP_GAIN_MASK) == 64u,
                    "soft vol should keep analog DACs at unity 0 dB (64)");

        hda_set_output_mute(&g_hda, 1u);
        TEST_ASSERT((g_alc_out_l[0x02u] & HDA_AMP_MUTE) &&
                    g_hdmi_pinctl[0x04u] == 0u &&
                    (g_hdmi_out_l[0x04u] & HDA_AMP_MUTE),
                    "soft vol mute did not mute analog + HDMI");
        hda_set_output_mute(&g_hda, 0u);
        TEST_ASSERT(!(g_alc_out_l[0x02u] & HDA_AMP_MUTE) &&
                    (g_alc_out_l[0x02u] & HDA_AMP_GAIN_MASK) == 64u &&
                    g_hdmi_pinctl[0x04u] == HDA_PINCTL_OUT_EN &&
                    !(g_hdmi_out_l[0x04u] & HDA_AMP_MUTE),
                    "soft vol unmute did not restore analog unity + HDMI");
        hda_set_soft_vol_mode(&g_hda, 0u);
    }

    hda_shutdown(&g_hda);
    test_pass("hda_hdmi");
}
