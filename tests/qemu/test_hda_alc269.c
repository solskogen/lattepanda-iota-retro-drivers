/*
 * test_hda_alc269.c - Bare-metal test of common/hwcore/hda_core.c against a
 * mock HDA controller MMIO + CORB/RIRB model of the LattePanda Iota
 * Realtek ALC269VC (0x10EC0269, subsys 0x1C6C1249) codec topology:
 *   - Playback HP:  DAC 0x02 -> Mixer 0x0C -> Pin 0x15 (HP, unsol + pres + EAPD)
 *   - Playback SPK: DAC 0x03 -> Mixer 0x0D -> Pin 0x14 (SPK, fixed + EAPD)
 *   - Capture MIC:  Pin 0x18 (MIC, VREF80) -> Sel 0x23 -> ADC 0x08
 */
#include "libk.h"
#include "hda_core.h"

#define MOCK_MMIO_SIZE  0x400u
#define MAX_MOCK_NIDS   0x30u

static uint8_t  g_mmio_buf[MOCK_MMIO_SIZE];
static hda_dev_t g_hda;

static uint16_t g_corb_rp = 0;
static uint16_t g_rirb_wp = 0;

/* Mock ALC269VC codec register shadow */
static uint8_t  g_pinctl[MAX_MOCK_NIDS];
static uint8_t  g_eapd[MAX_MOCK_NIDS];
static uint8_t  g_conn_sel[MAX_MOCK_NIDS];
static uint8_t  g_pwr[MAX_MOCK_NIDS];
static uint8_t  g_unsol_ctl[MAX_MOCK_NIDS];
static uint8_t  g_stream_id[MAX_MOCK_NIDS];
static uint16_t g_fmt[MAX_MOCK_NIDS];
static uint8_t  g_out_amp_l[MAX_MOCK_NIDS];
static uint8_t  g_out_amp_r[MAX_MOCK_NIDS];
static uint8_t  g_in_amp_l[MAX_MOCK_NIDS][4];
static uint8_t  g_in_amp_r[MAX_MOCK_NIDS][4];
static uint32_t g_hp_pin_sense = 0u;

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

static uint32_t alc269_handle_verb(uint8_t cad, uint8_t nid, uint16_t verb, uint16_t param) {
    if (cad != 0u || nid >= MAX_MOCK_NIDS) return 0u;

    /* 4-bit SET verbs (0x2, 0x3) */
    if (verb == HDA_VERB4_SET_STREAM_FORMAT) {
        g_fmt[nid] = param;
        return 0u;
    }
    if (verb == HDA_VERB4_SET_AMP_GAIN_MUTE) {
        uint8_t val = (uint8_t)(param & 0xFFu);
        uint8_t idx = (uint8_t)((param >> 8) & 0x0Fu);
        if (param & HDA_AMP_SET_OUTPUT) {
            if (param & HDA_AMP_SET_LEFT)  g_out_amp_l[nid] = val;
            if (param & HDA_AMP_SET_RIGHT) g_out_amp_r[nid] = val;
        }
        if ((param & HDA_AMP_SET_INPUT) && idx < 4u) {
            if (param & HDA_AMP_SET_LEFT)  g_in_amp_l[nid][idx] = val;
            if (param & HDA_AMP_SET_RIGHT) g_in_amp_r[nid][idx] = val;
        }
        return 0u;
    }

    switch (verb) {
    case HDA_VERB_PARAMETERS:
        if (nid == HDA_NODE_ROOT) {
            if (param == HDA_PAR_VENDOR_ID)  return 0x10EC0269u;
            if (param == HDA_PAR_REV_ID)     return 0x00100100u;
            if (param == HDA_PAR_NODE_COUNT) return (0x01u << 16) | 1u;
            return 0u;
        }
        if (nid == 0x01u) {
            switch (param) {
            case HDA_PAR_FUNCTION_TYPE: return HDA_GRP_AUDIO_FUNCTION;
            case HDA_PAR_NODE_COUNT:    return (0x02u << 16) | 0x22u; /* 0x02..0x23 */
            case HDA_PAR_AMP_IN_CAP:    return 0u;
            case HDA_PAR_AMP_OUT_CAP:   return (1u << 31) | (1u << 16) | (64u << 8) | 64u;
            case HDA_PAR_PCM:           return 0x000E0560u;
            case HDA_PAR_STREAM:        return 0x00000001u;
            default:                    return 0u;
            }
        }
        switch (nid) {
        case 0x02u: /* DAC HP */
        case 0x03u: /* DAC SPK */
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_AUD_OUT << HDA_WCAP_TYPE_SHIFT) |
                       HDA_WCAP_STEREO | HDA_WCAP_OUT_AMP | HDA_WCAP_AMP_OVRD | HDA_WCAP_POWER;
            if (param == HDA_PAR_AMP_OUT_CAP)
                return (1u << 31) | (1u << 16) | (64u << 8) | 64u; /* 0.5 dB step, 64=0dB */
            return 0u;
        case 0x08u: /* ADC MIC */
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_AUD_IN << HDA_WCAP_TYPE_SHIFT) |
                       HDA_WCAP_STEREO | HDA_WCAP_IN_AMP | HDA_WCAP_AMP_OVRD |
                       HDA_WCAP_CONN_LIST | HDA_WCAP_POWER;
            if (param == HDA_PAR_AMP_IN_CAP)
                return (1u << 31) | (1u << 16) | (32u << 8) | 16u;
            if (param == HDA_PAR_CONNLIST_LEN) return 1u;
            return 0u;
        case 0x0Cu: /* Mixer HP */
        case 0x0Du: /* Mixer SPK */
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_AUD_MIX << HDA_WCAP_TYPE_SHIFT) |
                       HDA_WCAP_STEREO | HDA_WCAP_IN_AMP | HDA_WCAP_AMP_OVRD | HDA_WCAP_CONN_LIST;
            if (param == HDA_PAR_AMP_IN_CAP)   return (1u << 31); /* mute-only 0dB */
            if (param == HDA_PAR_CONNLIST_LEN) return 1u;
            return 0u;
        case 0x14u: /* SPK Pin */
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_PIN << HDA_WCAP_TYPE_SHIFT) |
                       HDA_WCAP_STEREO | HDA_WCAP_OUT_AMP | HDA_WCAP_AMP_OVRD |
                       HDA_WCAP_CONN_LIST | HDA_WCAP_POWER;
            if (param == HDA_PAR_AMP_OUT_CAP)  return (1u << 31);
            if (param == HDA_PAR_PIN_CAP)      return HDA_PINCAP_OUT | HDA_PINCAP_EAPD;
            if (param == HDA_PAR_CONNLIST_LEN) return 1u;
            return 0u;
        case 0x15u: /* HP Pin */
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_PIN << HDA_WCAP_TYPE_SHIFT) |
                       HDA_WCAP_STEREO | HDA_WCAP_OUT_AMP | HDA_WCAP_AMP_OVRD |
                       HDA_WCAP_CONN_LIST | HDA_WCAP_UNSOL_CAP | HDA_WCAP_POWER;
            if (param == HDA_PAR_AMP_OUT_CAP)  return (1u << 31);
            if (param == HDA_PAR_PIN_CAP)
                return HDA_PINCAP_OUT | HDA_PINCAP_HP_DRV | HDA_PINCAP_PRES_DETECT | HDA_PINCAP_EAPD;
            if (param == HDA_PAR_CONNLIST_LEN) return 1u;
            return 0u;
        case 0x18u: /* MIC Pin */
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_PIN << HDA_WCAP_TYPE_SHIFT) |
                       HDA_WCAP_STEREO | HDA_WCAP_IN_AMP | HDA_WCAP_AMP_OVRD | HDA_WCAP_POWER;
            if (param == HDA_PAR_AMP_IN_CAP)   return (3u << 16) | (3u << 8);
            if (param == HDA_PAR_PIN_CAP)
                return HDA_PINCAP_IN |
                       ((HDA_PINCAP_VREF_80 | HDA_PINCAP_VREF_50) << HDA_PINCAP_VREF_SHIFT);
            return 0u;
        case 0x23u: /* Capture Selector */
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_AUD_SEL << HDA_WCAP_TYPE_SHIFT) |
                       HDA_WCAP_STEREO | HDA_WCAP_IN_AMP | HDA_WCAP_AMP_OVRD | HDA_WCAP_CONN_LIST;
            if (param == HDA_PAR_AMP_IN_CAP)
                return (1u << 31) | (1u << 16) | (32u << 8) | 16u;
            if (param == HDA_PAR_CONNLIST_LEN) return 1u;
            return 0u;
        default:
            if (param == HDA_PAR_AUDIO_WIDGET_CAP)
                return (HDA_WID_VENDOR << HDA_WCAP_TYPE_SHIFT);
            return 0u;
        }

    case HDA_VERB_GET_SUBSYSTEM_ID:
        return (nid == 0x01u) ? 0x1C6C1249u : 0u;

    case HDA_VERB_GET_CONFIG_DEFAULT:
        if (nid == 0x14u) return (HDA_PORT_CONN_FIXED << 30) | (HDA_JACK_SPEAKER << 20) | 0x10u;
        if (nid == 0x15u) return (HDA_PORT_CONN_JACK  << 30) | (HDA_JACK_HP_OUT  << 20) | 0x20u;
        if (nid == 0x18u) return (HDA_PORT_CONN_JACK  << 30) | (HDA_JACK_MIC_IN  << 20) | 0x30u;
        return (HDA_PORT_CONN_NONE << 30);

    case HDA_VERB_GET_CONNECT_LIST:
        if (nid == 0x0Cu) return 0x02u;
        if (nid == 0x0Du) return 0x03u;
        if (nid == 0x14u) return 0x0Du;
        if (nid == 0x15u) return 0x0Cu;
        if (nid == 0x23u) return 0x18u;
        if (nid == 0x08u) return 0x23u;
        return 0u;

    case HDA_VERB_SET_CONNECT_SEL:
        g_conn_sel[nid] = (uint8_t)param;
        return 0u;
    case HDA_VERB_SET_POWER_STATE:
        g_pwr[nid] = (uint8_t)param;
        return 0u;
    case HDA_VERB_SET_CHANNEL_STREAMID:
        g_stream_id[nid] = (uint8_t)param;
        return 0u;
    case HDA_VERB_SET_PIN_WIDGET_CONTROL:
        g_pinctl[nid] = (uint8_t)param;
        return 0u;
    case HDA_VERB_SET_UNSOLICITED_ENABLE:
        g_unsol_ctl[nid] = (uint8_t)param;
        return 0u;
    case HDA_VERB_SET_EAPD_BTLENABLE:
        g_eapd[nid] = (uint8_t)param;
        return 0u;
    case HDA_VERB_GET_PIN_SENSE:
        return (nid == 0x15u) ? g_hp_pin_sense : 0u;
    default:
        return 0u;
    }
}

static void process_corb_to(uint16_t wp) {
    uint16_t mask;
    if (!g_hda.corb || g_hda.corb_size == 0u) return;
    mask = (uint16_t)(g_hda.corb_size - 1u);
    while (g_corb_rp != wp) {
        uint32_t cmd, resp;
        uint8_t cad, nid;
        uint16_t verb, param;
        uint8_t top4;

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
        resp = alc269_handle_verb(cad, nid, verb, param);
        rirb_push(resp, cad);
    }
}

/* Mock OSAL MMIO hooks */
uint8_t osal_r8(volatile void *b, uint32_t o) {
    (void)b;
    return (o < MOCK_MMIO_SIZE) ? m_r8(o) : 0xFFu;
}
uint16_t osal_r16(volatile void *b, uint32_t o) {
    (void)b;
    return (o + 2u <= MOCK_MMIO_SIZE) ? m_r16(o) : 0xFFFFu;
}
uint32_t osal_r32(volatile void *b, uint32_t o) {
    (void)b;
    return (o + 4u <= MOCK_MMIO_SIZE) ? m_r32(o) : 0xFFFFFFFFu;
}
void osal_w8(volatile void *b, uint32_t o, uint8_t v) {
    (void)b;
    if (o >= MOCK_MMIO_SIZE) return;
    if (o == HDA_REG_RIRBSTS) {
        m_w8(o, (uint8_t)(m_r8(o) & ~v));
    } else if (o == HDA_REG_CORBSTS) {
        m_w8(o, (uint8_t)(m_r8(o) & ~v));
    } else if (o == HDA_REG_CORBSIZE || o == HDA_REG_RIRBSIZE) {
        m_w8(o, (uint8_t)(0x40u | (v & 0x03u)));
    } else {
        m_w8(o, v);
    }
}
void osal_w16(volatile void *b, uint32_t o, uint16_t v) {
    (void)b;
    if (o + 2u > MOCK_MMIO_SIZE) return;
    if (o == HDA_REG_STATESTS) {
        m_w16(o, (uint16_t)(m_r16(o) & ~v));
    } else if (o == HDA_REG_CORBRP) {
        m_w16(o, (v & HDA_CORBRP_RST) ? HDA_CORBRP_RST : 0u);
    } else if (o == HDA_REG_RIRBWP) {
        if (v & HDA_RIRBWP_RST) {
            g_rirb_wp = 0;
            m_w16(o, 0u);
        }
    } else if (o == HDA_REG_CORBWP) {
        m_w16(o, v);
        if (m_r8(HDA_REG_CORBCTL) & HDA_CORBCTL_RUN) {
            process_corb_to(v);
        }
    } else {
        m_w16(o, v);
    }
}
void osal_w32(volatile void *b, uint32_t o, uint32_t v) {
    (void)b;
    if (o + 4u > MOCK_MMIO_SIZE) return;
    if (o == HDA_REG_GCTL) {
        uint32_t prev = m_r32(HDA_REG_GCTL);
        m_w32(o, v);
        if (!(prev & HDA_GCTL_RESET) && (v & HDA_GCTL_RESET)) {
            m_w16(HDA_REG_STATESTS, 0x0001u); /* Codec at CAD 0 reports present */
        }
    } else {
        m_w32(o, v);
    }
}

void test_main(void) {
    int rc;
    uint16_t fmt;
    uint8_t *dma_buf;
    uint64_t dma_phys = 0;

    /* Initialize mock controller capability registers */
    memset(g_mmio_buf, 0, sizeof(g_mmio_buf));
    m_w16(HDA_REG_GCAP, (4u << 12) | (4u << 8) | 0x01u);
    m_w8(HDA_REG_VMIN, 0x00u);
    m_w8(HDA_REG_VMAJ, 0x01u);
    m_w8(HDA_REG_CORBSIZE, 0x42u);
    m_w8(HDA_REG_RIRBSIZE, 0x42u);

    /* Ensure muted default before codec probe */
    memset(g_out_amp_l, HDA_AMP_MUTE, sizeof(g_out_amp_l));
    memset(g_out_amp_r, HDA_AMP_MUTE, sizeof(g_out_amp_r));
    memset(g_in_amp_l, HDA_AMP_MUTE, sizeof(g_in_amp_l));
    memset(g_in_amp_r, HDA_AMP_MUTE, sizeof(g_in_amp_r));
    g_hp_pin_sense = 0u; /* HP unplugged initially */

    rc = hda_init(&g_hda, (volatile void *)g_mmio_buf, 1u);
    TEST_ASSERT(rc == 0, "hda_init failed (%d)", rc);
    TEST_ASSERT(g_hda.statests == 0x0001u && g_hda.use_corb_rirb == 1u,
                "unexpected init state statests=0x%x corb=%u", g_hda.statests, g_hda.use_corb_rirb);

    rc = hda_probe_codecs(&g_hda);
    TEST_ASSERT(rc == 0, "hda_probe_codecs failed (%d)", rc);
    hda_dump_paths(&g_hda);

    TEST_ASSERT(g_hda.codec_found && g_hda.vendor_id == 0x10EC0269u &&
                g_hda.subsys_id == 0x1C6C1249u && g_hda.afg_nid == 0x01u,
                "ALC269VC identity mismatch vid=0x%08x sub=0x%08x",
                g_hda.vendor_id, g_hda.subsys_id);
    TEST_ASSERT(g_hda.num_out_paths == 2u && g_hda.hp_path_idx >= 0 && g_hda.spk_path_idx >= 0,
                "Expected HP+SPK output paths, got count=%u hp=%d spk=%d",
                g_hda.num_out_paths, g_hda.hp_path_idx, g_hda.spk_path_idx);
    TEST_ASSERT(g_hda.in_path.valid && g_hda.in_path.conv_nid == 0x08u && g_hda.in_path.pin_nid == 0x18u,
                "Expected MIC capture path 0x18->0x08");
    TEST_ASSERT(g_hda.auto_mute_enabled == 1u, "HP auto-mute should be enabled");

    /* Verify initial routing: EAPD enabled, MIC IN+VREF80, stream tags set, SPK active, HP muted */
    TEST_ASSERT(g_eapd[0x14u] & HDA_EAPDBTL_EAPD, "SPK 0x14 EAPD not enabled");
    TEST_ASSERT(g_eapd[0x15u] & HDA_EAPDBTL_EAPD, "HP 0x15 EAPD not enabled");
    TEST_ASSERT((g_pinctl[0x18u] & (HDA_PINCTL_IN_EN | HDA_PINCTL_VREF_80)) ==
                (HDA_PINCTL_IN_EN | HDA_PINCTL_VREF_80),
                "MIC 0x18 pinctl mismatch: 0x%02x", g_pinctl[0x18u]);
    TEST_ASSERT(g_stream_id[0x02u] == 0x10u && g_stream_id[0x03u] == 0x10u &&
                g_stream_id[0x08u] == 0x20u,
                "Stream ID mismatch dac2=0x%02x dac3=0x%02x adc8=0x%02x",
                g_stream_id[0x02u], g_stream_id[0x03u], g_stream_id[0x08u]);
    TEST_ASSERT(g_hda.hp_plugged == 0u, "HP should start unplugged");
    TEST_ASSERT((g_pinctl[0x14u] & HDA_PINCTL_OUT_EN) && !(g_out_amp_l[0x14u] & HDA_AMP_MUTE),
                "SPK should be active & unmuted initially");
    TEST_ASSERT(g_pinctl[0x15u] == 0u && (g_out_amp_l[0x15u] & HDA_AMP_MUTE),
                "HP should be muted initially");

    /* Simulate Headphone plug-in via RIRB unsolicited response */
    g_hp_pin_sense = HDA_PINSENSE_PRESENCE;
    rirb_push((uint32_t)g_hda.hp_unsol_tag << HDA_UNSOL_RES_TAG_SHIFT, HDA_RIRB_EX_UNSOL | g_hda.cad);
    rc = hda_process_unsol(&g_hda);
    TEST_ASSERT(rc >= 1 && g_hda.hp_plugged == 1u,
                "Unsol plug-in failed rc=%d hp_plugged=%u", rc, g_hda.hp_plugged);
    TEST_ASSERT(g_pinctl[0x14u] == 0u && (g_out_amp_l[0x14u] & HDA_AMP_MUTE),
                "SPK not auto-muted after HP plug-in (ctl=0x%02x amp=0x%02x)",
                g_pinctl[0x14u], g_out_amp_l[0x14u]);
    TEST_ASSERT((g_pinctl[0x15u] & (HDA_PINCTL_OUT_EN | HDA_PINCTL_HP_EN)) ==
                (HDA_PINCTL_OUT_EN | HDA_PINCTL_HP_EN) &&
                !(g_out_amp_l[0x15u] & HDA_AMP_MUTE),
                "HP not activated after HP plug-in (ctl=0x%02x amp=0x%02x)",
                g_pinctl[0x15u], g_out_amp_l[0x15u]);

    /* Simulate Headphone unplug via RIRB unsolicited response */
    g_hp_pin_sense = 0u;
    rirb_push((uint32_t)g_hda.hp_unsol_tag << HDA_UNSOL_RES_TAG_SHIFT, HDA_RIRB_EX_UNSOL | g_hda.cad);
    rc = hda_process_unsol(&g_hda);
    TEST_ASSERT(rc >= 1 && g_hda.hp_plugged == 0u,
                "Unsol unplug failed rc=%d hp_plugged=%u", rc, g_hda.hp_plugged);
    TEST_ASSERT((g_pinctl[0x14u] & HDA_PINCTL_OUT_EN) && !(g_out_amp_l[0x14u] & HDA_AMP_MUTE),
                "SPK not unmuted after HP unplug (ctl=0x%02x amp=0x%02x)",
                g_pinctl[0x14u], g_out_amp_l[0x14u]);
    TEST_ASSERT(g_pinctl[0x15u] == 0u && (g_out_amp_l[0x15u] & HDA_AMP_MUTE),
                "HP not muted after HP unplug");

    /* Verify volume & mute helpers and stream BDL/setup/start/stop */
    rc = hda_set_output_volume(&g_hda, -1, -6 * 65536);
    TEST_ASSERT(rc == 0 && (g_out_amp_l[0x03u] & HDA_AMP_GAIN_MASK) < 64u,
                "hda_set_output_volume failed rc=%d amp=0x%02x", rc, g_out_amp_l[0x03u]);

    fmt = hda_encode_format(48000u, 16u, 2u);
    TEST_ASSERT(fmt == 0x0011u, "Unexpected 48k/16/2 fmt 0x%04x", fmt);
    TEST_ASSERT(hda_stream_alloc_bdl(&g_hda.out_stream) == 0, "hda_stream_alloc_bdl failed");
    dma_buf = (uint8_t *)osal_dma_alloc(4096u, 128u, &dma_phys);
    TEST_ASSERT(dma_buf != NULL, "dma alloc failed");
    TEST_ASSERT(hda_stream_setup(&g_hda, &g_hda.out_stream, dma_phys, 4096u, 4u, fmt) == 0,
                "hda_stream_setup failed");
    hda_stream_start(&g_hda, &g_hda.out_stream);
    TEST_ASSERT(g_hda.out_stream.running == 1u, "stream not marked running");
    hda_stream_stop(&g_hda, &g_hda.out_stream);
    hda_shutdown(&g_hda);

    test_pass("hda_alc269");
}
