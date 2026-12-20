/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * hda_core.c - Portable Intel HD Audio (Azalia) hardware core
 *
 * Ported from Linux v6.12:
 *   sound/hda/hdac_controller.c  (controller reset, CORB/RIRB, PIO fallback, RIRB/unsol)
 *   sound/hda/hdac_stream.c      (stream descriptor reset/setup/start/stop/LPIB)
 *   sound/hda/hdac_device.c      (stream format encoding)
 *   sound/pci/hda/hda_intel.c    (Azalia init sequence)
 *   sound/pci/hda/hda_codec.c    (connection list parsing, amp control)
 *   sound/pci/hda/hda_auto_parser.c (dynamic pin/path discovery, auto-mute)
 *   sound/pci/hda/patch_realtek.c (ALC269VC EAPD, VREF80, jack sense auto-mute)
 *   sound/pci/hda/patch_hdmi.c    (Intel HDMI/DP vendor verbs, InfoFrame, DIP, routing)
 *   sound/hda/hdmi_chmap.c        (HDMI channel count & ASP slot mapping)
 */

#include "hda_core.h"

/* =========================================================================
 * Internal Helpers
 * ========================================================================= */

static const char *hda_wid_type_name(uint8_t type) {
    switch (type) {
    case HDA_WID_AUD_OUT: return "DAC";
    case HDA_WID_AUD_IN:  return "ADC";
    case HDA_WID_AUD_MIX: return "MIX";
    case HDA_WID_AUD_SEL: return "SEL";
    case HDA_WID_PIN:     return "PIN";
    case HDA_WID_POWER:   return "PWR";
    case HDA_WID_VOL_KNB: return "KNB";
    case HDA_WID_BEEP:    return "BEEP";
    default:              return "VEND";
    }
}

static const char *hda_jack_dev_name(uint8_t dev) {
    switch (dev) {
    case HDA_JACK_LINE_OUT: return "LineOut";
    case HDA_JACK_SPEAKER:  return "Speaker";
    case HDA_JACK_HP_OUT:   return "Headphone";
    case HDA_JACK_CD:       return "CD";
    case HDA_JACK_SPDIF_OUT:return "SPDIFOut";
    case HDA_JACK_LINE_IN:  return "LineIn";
    case HDA_JACK_AUX:      return "Aux";
    case HDA_JACK_MIC_IN:   return "MicIn";
    default:                return "Other";
    }
}

static const hda_widget_t *hda_find_widget_const(const hda_dev_t *hda, uint8_t nid) {
    uint8_t i;
    for (i = 0; i < hda->num_widgets; i++) {
        if (hda->widgets[i].nid == nid)
            return &hda->widgets[i];
    }
    return NULL;
}

static void hda_queue_unsol(hda_dev_t *hda, uint32_t res, uint32_t ex) {
    uint8_t next = (uint8_t)((hda->unsol_head + 1u) & (HDA_UNSOL_QUEUE_SIZE - 1u));
    if (next == hda->unsol_tail) {
        /* Drop oldest on overflow */
        hda->unsol_tail = (uint8_t)((hda->unsol_tail + 1u) & (HDA_UNSOL_QUEUE_SIZE - 1u));
    }
    hda->unsol_res[hda->unsol_head] = res;
    hda->unsol_ex[hda->unsol_head] = ex;
    hda->unsol_head = next;
}

/* =========================================================================
 * CORB / RIRB Engine + Immediate Command Fallback (Linux hdac_controller.c)
 * ========================================================================= */

static uint16_t hda_pick_ring_size(uint8_t cap_reg, uint8_t *sel_out) {
    /* Bits [7:4]: 0x40=256, 0x20=16, 0x10=2 */
    if (cap_reg & 0x40u) {
        *sel_out = 0x02u;
        return 256u;
    }
    if (cap_reg & 0x20u) {
        *sel_out = 0x01u;
        return 16u;
    }
    *sel_out = 0x00u;
    return 2u;
}

static void hda_stop_corb_rirb(hda_dev_t *hda) {
    uint32_t timeout;

    osal_w8(hda->mmio, HDA_REG_CORBCTL, 0);
    osal_w8(hda->mmio, HDA_REG_RIRBCTL, 0);

    timeout = 1000;
    while ((osal_r8(hda->mmio, HDA_REG_CORBCTL) & HDA_CORBCTL_RUN) && timeout--)
        osal_udelay(10);

    timeout = 1000;
    while ((osal_r8(hda->mmio, HDA_REG_RIRBCTL) & HDA_RIRBCTL_RUN) && timeout--)
        osal_udelay(10);
}

static int hda_init_corb_rirb(hda_dev_t *hda) {
    uint8_t corb_sz_sel, rirb_sz_sel;
    uint32_t timeout;
    uint64_t rirb_phys;
    uint8_t rirb_ctl;

    if (!hda->rb_va) {
        hda->rb_va = osal_dma_alloc(4096, 4096, &hda->rb_phys);
        if (!hda->rb_va) {
            hda->use_corb_rirb = 0;
            return -1;
        }
    }
    memset(hda->rb_va, 0, 4096);

    hda->corb = (uint32_t *)hda->rb_va;
    hda->rirb = (uint32_t *)((uint8_t *)hda->rb_va + 2048);
    rirb_phys = hda->rb_phys + 2048u;

    hda_stop_corb_rirb(hda);

    /* Configure CORB size & base address */
    hda->corb_size = hda_pick_ring_size(osal_r8(hda->mmio, HDA_REG_CORBSIZE), &corb_sz_sel);
    osal_w8(hda->mmio, HDA_REG_CORBSIZE, corb_sz_sel);
    osal_w32(hda->mmio, HDA_REG_CORBLBASE, (uint32_t)hda->rb_phys);
    osal_w32(hda->mmio, HDA_REG_CORBUBASE, (uint32_t)(hda->rb_phys >> 32));

    /* Reset CORBWP to 0 */
    hda->corb_wp = 0;
    osal_w16(hda->mmio, HDA_REG_CORBWP, 0);

    /* Mandatory CORBRP reset handshake (HDA spec 3.3.21 / azx_clear_corbrp) */
    osal_w16(hda->mmio, HDA_REG_CORBRP, HDA_CORBRP_RST);
    timeout = 1000;
    while (!(osal_r16(hda->mmio, HDA_REG_CORBRP) & HDA_CORBRP_RST) && timeout--)
        osal_udelay(1);

    osal_w16(hda->mmio, HDA_REG_CORBRP, 0);
    timeout = 1000;
    while ((osal_r16(hda->mmio, HDA_REG_CORBRP) & HDA_CORBRP_RST) && timeout--)
        osal_udelay(1);

    /* Configure RIRB size & base address */
    hda->rirb_size = hda_pick_ring_size(osal_r8(hda->mmio, HDA_REG_RIRBSIZE), &rirb_sz_sel);
    osal_w8(hda->mmio, HDA_REG_RIRBSIZE, rirb_sz_sel);
    osal_w32(hda->mmio, HDA_REG_RIRBLBASE, (uint32_t)rirb_phys);
    osal_w32(hda->mmio, HDA_REG_RIRBUBASE, (uint32_t)(rirb_phys >> 32));

    /* Reset RIRBWP and set interrupt count */
    osal_w16(hda->mmio, HDA_REG_RIRBWP, HDA_RIRBWP_RST);
    osal_w16(hda->mmio, HDA_REG_RINTCNT, 1);
    hda->rirb_rp = 0;
    hda->unsol_head = 0;
    hda->unsol_tail = 0;

    /* Clear sticky status bits */
    osal_w8(hda->mmio, HDA_REG_CORBSTS, 0x01u);
    osal_w8(hda->mmio, HDA_REG_RIRBSTS, HDA_RIRBSTS_MASK);

    /* Start CORB & RIRB DMA.
     * Note: Always set RIRBCTL_IRQ_EN so RIRBSTS.RINTFL latches (PCI IRQ delivery
     * is still gated by INTCTL.GIE/CIE). QEMU's ich9-intel-hda stalls CORB after
     * RINTCNT responses unless RIRBSTS.RINTFL latches and is cleared via W1C. */
    osal_mb();
    osal_w8(hda->mmio, HDA_REG_CORBCTL, HDA_CORBCTL_RUN);
    rirb_ctl = HDA_RIRBCTL_RUN | HDA_RIRBCTL_IRQ_EN;
    osal_w8(hda->mmio, HDA_REG_RIRBCTL, rirb_ctl);

    /* Enable accepting unsolicited responses only when controller/RIRB IRQs are active */
    if (hda->rirb_irq_en) {
        osal_w32(hda->mmio, HDA_REG_GCTL, osal_r32(hda->mmio, HDA_REG_GCTL) | HDA_GCTL_UNSOL);
    }

    osal_udelay(100);
    hda->use_corb_rirb = 1;
    return 0;
}

static int hda_send_verb_pio(hda_dev_t *hda, uint32_t cmd, uint32_t *resp) {
    uint32_t timeout;

    timeout = 5000;
    while ((osal_r16(hda->mmio, HDA_REG_ICS) & HDA_ICS_ICB) && timeout--)
        osal_udelay(5);
    if (osal_r16(hda->mmio, HDA_REG_ICS) & HDA_ICS_ICB)
        return -1;

    /* Clear IRV (W1C) */
    osal_w16(hda->mmio, HDA_REG_ICS, HDA_ICS_IRV);
    osal_w32(hda->mmio, HDA_REG_ICW, cmd);
    osal_w16(hda->mmio, HDA_REG_ICS, HDA_ICS_ICB);

    timeout = 5000;
    while (!(osal_r16(hda->mmio, HDA_REG_ICS) & HDA_ICS_IRV) && timeout--)
        osal_udelay(5);
    if (!(osal_r16(hda->mmio, HDA_REG_ICS) & HDA_ICS_IRV))
        return -1;

    if (resp)
        *resp = osal_r32(hda->mmio, HDA_REG_IRR);
    osal_w16(hda->mmio, HDA_REG_ICS, HDA_ICS_IRV);
    return 0;
}

void hda_poll_rirb(hda_dev_t *hda) {
    uint16_t wp, mask;

    if (!hda->use_corb_rirb || !hda->rirb)
        return;

    wp = osal_r16(hda->mmio, HDA_REG_RIRBWP);
    if (wp == 0xFFFFu)
        return;
    mask = (uint16_t)(hda->rirb_size - 1u);
    wp &= mask;

    if (hda->rirb_rp != wp || (osal_r8(hda->mmio, HDA_REG_RIRBSTS) & HDA_RIRBSTS_MASK)) {
        /* Unconditionally ack RIRBSTS (W1C) to reset RINTCNT counter in HW/QEMU */
        osal_w8(hda->mmio, HDA_REG_RIRBSTS, HDA_RIRBSTS_MASK);
    }

    while (hda->rirb_rp != wp) {
        uint32_t r, ex;
        hda->rirb_rp = (uint16_t)((hda->rirb_rp + 1u) & mask);
        osal_mb();
        r  = hda->rirb[(uint32_t)hda->rirb_rp * 2u];
        ex = hda->rirb[(uint32_t)hda->rirb_rp * 2u + 1u];
        if (ex & HDA_RIRB_EX_UNSOL) {
            hda_queue_unsol(hda, r, ex);
        }
    }
}

int hda_send_raw_verb(hda_dev_t *hda, uint32_t cmd, uint32_t *resp) {
    uint8_t cad = (uint8_t)((cmd >> 28) & 0x0Fu);

    if (hda->use_corb_rirb && hda->corb && hda->rirb) {
        uint16_t corb_mask = (uint16_t)(hda->corb_size - 1u);
        uint16_t rirb_mask = (uint16_t)(hda->rirb_size - 1u);
        uint16_t next_wp = (uint16_t)((hda->corb_wp + 1u) & corb_mask);
        uint32_t timeout;

        /* Drain any stale/unsolicited entries before issuing command */
        hda_poll_rirb(hda);

        hda->corb[next_wp] = cmd;
        hda->corb_wp = next_wp;
        osal_mb();
        osal_w16(hda->mmio, HDA_REG_CORBWP, next_wp);

        timeout = 5000;
        while (timeout--) {
            uint16_t wp = osal_r16(hda->mmio, HDA_REG_RIRBWP);
            if (wp == 0xFFFFu)
                return -1;
            wp &= rirb_mask;
            if (hda->rirb_rp != wp) {
                /* Unconditionally ack RIRBSTS (W1C) so HW/QEMU resets RINTCNT */
                osal_w8(hda->mmio, HDA_REG_RIRBSTS, HDA_RIRBSTS_MASK);
            }
            while (hda->rirb_rp != wp) {
                uint32_t r, ex;
                hda->rirb_rp = (uint16_t)((hda->rirb_rp + 1u) & rirb_mask);
                osal_mb();
                r  = hda->rirb[(uint32_t)hda->rirb_rp * 2u];
                ex = hda->rirb[(uint32_t)hda->rirb_rp * 2u + 1u];
                if (ex & HDA_RIRB_EX_UNSOL) {
                    hda_queue_unsol(hda, r, ex);
                    continue;
                }
                if ((ex & 0x0Fu) == cad) {
                    if (resp)
                        *resp = r;
                    return 0;
                }
            }
            osal_udelay(5);
        }
        return -1;
    }

    return hda_send_verb_pio(hda, cmd, resp);
}

int hda_verb(hda_dev_t *hda, uint8_t cad, uint8_t nid, uint16_t verb, uint8_t param, uint32_t *resp) {
    return hda_send_raw_verb(hda, HDA_VERB(cad, nid, verb, param), resp);
}

int hda_verb16(hda_dev_t *hda, uint8_t cad, uint8_t nid, uint8_t verb4, uint16_t param16, uint32_t *resp) {
    return hda_send_raw_verb(hda, HDA_VERB16(cad, nid, verb4, param16), resp);
}

/* =========================================================================
 * Controller Reset & Lifecycle
 * ========================================================================= */

int hda_reset_controller(hda_dev_t *hda) {
    uint32_t gctl, timeout;

    /* Clear STATESTS before reset (W1C) */
    osal_w16(hda->mmio, HDA_REG_STATESTS, 0x7FFFu);

    /* Assert controller reset (CRST = 0) */
    gctl = osal_r32(hda->mmio, HDA_REG_GCTL);
    osal_w32(hda->mmio, HDA_REG_GCTL, gctl & ~HDA_GCTL_RESET);
    timeout = 1000;
    while ((osal_r32(hda->mmio, HDA_REG_GCTL) & HDA_GCTL_RESET) && timeout--)
        osal_udelay(100);
    if (osal_r32(hda->mmio, HDA_REG_GCTL) & HDA_GCTL_RESET)
        return -1;

    osal_udelay(500);

    /* Deassert controller reset (CRST = 1) */
    osal_w32(hda->mmio, HDA_REG_GCTL, HDA_GCTL_RESET);
    timeout = 1000;
    while (!(osal_r32(hda->mmio, HDA_REG_GCTL) & HDA_GCTL_RESET) && timeout--)
        osal_udelay(100);
    if (!(osal_r32(hda->mmio, HDA_REG_GCTL) & HDA_GCTL_RESET))
        return -1;

    /* Wait for codecs to enumerate on the link (>= 521 us per HDA spec 4.3);
     * poll STATESTS up to 50 ms so slow codecs after cold boot/D3 don't miss the window. */
    osal_mdelay(1);
    {
        uint32_t polls = 0;
        uint16_t st = 0;
        for (polls = 0; polls < 50u; polls++) {
            st = osal_r16(hda->mmio, HDA_REG_STATESTS) & 0x7FFFu;
            if (st != 0)
                break;
            osal_mdelay(1);
        }
        if (st != 0) {
            osal_mdelay(2);
            st = osal_r16(hda->mmio, HDA_REG_STATESTS) & 0x7FFFu;
        }
        hda->statests = st;
    }

    hda->gcap    = osal_r16(hda->mmio, HDA_REG_GCAP);
    hda->vmin    = osal_r8(hda->mmio, HDA_REG_VMIN);
    hda->vmaj    = osal_r8(hda->mmio, HDA_REG_VMAJ);
    hda->num_bss = (uint8_t)((hda->gcap >> 3) & 0x1Fu);
    hda->num_iss = (uint8_t)((hda->gcap >> 8) & 0x0Fu);
    hda->num_oss = (uint8_t)((hda->gcap >> 12) & 0x0Fu);

    /* Initialize default input (SDI0) and output (SDO0) stream descriptors */
    hda->in_stream.index = 0;
    hda->in_stream.tag = 2;
    hda->in_stream.is_capture = 1;
    hda->in_stream.sd_offset = 0x80u;
    hda->in_stream.format = 0x0011u;

    hda->out_stream.index = hda->num_iss;
    hda->out_stream.tag = 1;
    hda->out_stream.is_capture = 0;
    hda->out_stream.sd_offset = 0x80u + (uint32_t)hda->num_iss * 0x20u;
    hda->out_stream.format = 0x0011u;

    /* Clear any stale BIOS DMA position buffer before CORB/RIRB or stream init */
    osal_w32(hda->mmio, HDA_REG_DPLBASE, 0u);
    osal_w32(hda->mmio, HDA_REG_DPUBASE, 0u);

    return 0;
}

int hda_init(hda_dev_t *hda, volatile void *mmio, uint8_t enable_rirb_irq) {
    memset(hda, 0, sizeof(*hda));
    hda->mmio = mmio;
    hda->rirb_irq_en = enable_rirb_irq ? 1u : 0u;
    hda->hp_path_idx = -1;
    hda->spk_path_idx = -1;
    hda->hp_unsol_tag = HDA_DEFAULT_HP_TAG;

    if (hda_reset_controller(hda) != 0)
        return -1;

    /* Disable all interrupts during init */
    osal_w32(hda->mmio, HDA_REG_INTCTL, 0);

    /* Bring up CORB/RIRB (falls back to PIO if DMA alloc fails) */
    hda_init_corb_rirb(hda);

    return 0;
}

void hda_shutdown(hda_dev_t *hda) {
    if (!hda)
        return;

    if (hda->mmio) {
        hda_stream_stop(hda, &hda->out_stream);
        hda_stream_stop(hda, &hda->in_stream);
        osal_w32(hda->mmio, HDA_REG_INTCTL, 0);
        hda_stop_corb_rirb(hda);
        osal_w32(hda->mmio, HDA_REG_GCTL,
                 osal_r32(hda->mmio, HDA_REG_GCTL) & ~HDA_GCTL_UNSOL);
    }

    if (hda->out_stream.bdl) {
        osal_dma_free(hda->out_stream.bdl, 4096);
        hda->out_stream.bdl = NULL;
    }
    if (hda->in_stream.bdl) {
        osal_dma_free(hda->in_stream.bdl, 4096);
        hda->in_stream.bdl = NULL;
    }
    if (hda->rb_va) {
        osal_dma_free(hda->rb_va, 4096);
        hda->rb_va = NULL;
        hda->corb = NULL;
        hda->rirb = NULL;
    }
}

/* =========================================================================
 * Amp Gain / Mute Math (Windows KS 1/65536 dB <-> HDA steps, 32-bit only)
 * ========================================================================= */

static void hda_fill_amp_ctl(hda_amp_ctl_t *ctl, uint8_t nid, uint8_t is_out,
                             uint8_t index, uint32_t cap) {
    ctl->valid     = 1;
    ctl->nid       = nid;
    ctl->is_out    = is_out;
    ctl->index     = is_out ? 0u : index;
    ctl->offset    = HDA_AMPCAP_OFFSET(cap);
    ctl->num_steps = HDA_AMPCAP_NUM_STEPS(cap);
    ctl->step_size = HDA_AMPCAP_STEP_SIZE(cap);
    ctl->can_mute  = HDA_AMPCAP_MUTE(cap);
}

void hda_amp_get_ks_range(const hda_amp_ctl_t *amp,
                          int32_t *min_db, int32_t *max_db, uint32_t *step_db) {
    if (!amp || !amp->valid || amp->num_steps == 0) {
        if (min_db)  *min_db  = -96 * 65536;
        if (max_db)  *max_db  = 0;
        if (step_db) *step_db = 65536u;
        return;
    }

    /* 1 HDA quarter-dB unit = 0.25 dB = 16384 in 1/65536 dB */
    uint32_t s = ((uint32_t)amp->step_size + 1u) * 16384u;
    int32_t lo = -((int32_t)amp->offset * (int32_t)s);
    int32_t hi = ((int32_t)amp->num_steps - (int32_t)amp->offset) * (int32_t)s;

    if (min_db)  *min_db  = lo;
    if (max_db)  *max_db  = hi;
    if (step_db) *step_db = s;
}

uint8_t hda_amp_ks_db_to_step(const hda_amp_ctl_t *amp, int32_t db_val) {
    int32_t lo, hi;
    uint32_t step_db, delta, step;

    if (!amp || !amp->valid || amp->num_steps == 0)
        return 0;

    hda_amp_get_ks_range(amp, &lo, &hi, &step_db);
    if (db_val <= lo)
        return 0;
    if (db_val >= hi)
        return amp->num_steps;

    /* Pure 32-bit unsigned division (delta <= 266,338,304) */
    delta = (uint32_t)(db_val - lo);
    step = (delta + (step_db >> 1)) / step_db;
    if (step > amp->num_steps)
        step = amp->num_steps;
    return (uint8_t)step;
}

int32_t hda_amp_step_to_ks_db(const hda_amp_ctl_t *amp, uint8_t step) {
    uint32_t step_db;
    if (!amp || !amp->valid || amp->num_steps == 0)
        return 0;
    if (step > amp->num_steps)
        step = amp->num_steps;
    step_db = ((uint32_t)amp->step_size + 1u) * 16384u;
    return ((int32_t)step - (int32_t)amp->offset) * (int32_t)step_db;
}

static int hda_write_amp_cad(hda_dev_t *hda, uint8_t cad, const hda_amp_ctl_t *amp,
                             uint8_t set_left, uint8_t set_right,
                             uint8_t gain, uint8_t mute) {
    uint16_t payload = 0;

    if (!amp || !amp->valid)
        return 0;

    if (amp->is_out)
        payload |= HDA_AMP_SET_OUTPUT;
    else
        payload |= HDA_AMP_SET_INPUT | (((uint16_t)amp->index & 0x0Fu) << HDA_AMP_SET_INDEX_SHIFT);

    if (set_left)
        payload |= HDA_AMP_SET_LEFT;
    if (set_right)
        payload |= HDA_AMP_SET_RIGHT;

    if (gain > amp->num_steps)
        gain = amp->num_steps;
    payload |= (uint16_t)(gain & HDA_AMP_GAIN_MASK);
    if (mute && amp->can_mute)
        payload |= HDA_AMP_MUTE;

    return hda_verb16(hda, cad, amp->nid, HDA_VERB4_SET_AMP_GAIN_MUTE, payload, NULL);
}

static int hda_write_amp(hda_dev_t *hda, const hda_amp_ctl_t *amp,
                         uint8_t set_left, uint8_t set_right,
                         uint8_t gain, uint8_t mute) {
    return hda_write_amp_cad(hda, hda->cad, amp, set_left, set_right, gain, mute);
}

/* =========================================================================
 * Codec Discovery & Connection List Parser (Linux hda_codec.c)
 * ========================================================================= */

static void hda_read_conn_list(hda_dev_t *hda, uint8_t cad, hda_widget_t *w) {
    uint32_t val = 0;
    uint8_t raw_len, is_long, i, out_len = 0;
    uint8_t prev = 0;

    if (!(w->wcap & HDA_WCAP_CONN_LIST)) {
        w->conn_len = 0;
        return;
    }

    if (hda_verb(hda, cad, w->nid, HDA_VERB_PARAMETERS, HDA_PAR_CONNLIST_LEN, &val) != 0) {
        w->conn_len = 0;
        return;
    }

    raw_len = (uint8_t)(val & 0x7Fu);
    is_long = (uint8_t)((val & 0x80u) != 0);

    for (i = 0; i < raw_len && out_len < HDA_MAX_CONNS; ) {
        uint32_t resp = 0;
        uint8_t shift_step = is_long ? 16u : 8u;
        uint8_t per_word = is_long ? 2u : 4u;
        uint8_t j;

        if (hda_verb(hda, cad, w->nid, HDA_VERB_GET_CONNECT_LIST, i, &resp) != 0)
            break;

        for (j = 0; j < per_word && i < raw_len && out_len < HDA_MAX_CONNS; j++, i++) {
            uint16_t entry = (uint16_t)((resp >> (j * shift_step)) & (is_long ? 0xFFFFu : 0xFFu));
            uint8_t is_range = is_long ? ((entry & 0x8000u) != 0) : ((entry & 0x80u) != 0);
            uint8_t nid = (uint8_t)(entry & 0x7Fu);

            if (is_range && prev > 0 && nid >= prev) {
                uint8_t k;
                for (k = (uint8_t)(prev + 1u); k <= nid && out_len < HDA_MAX_CONNS; k++) {
                    w->conn[out_len++] = k;
                }
                prev = nid;
            } else if (nid != 0) {
                w->conn[out_len++] = nid;
                prev = nid;
            }
        }
    }

    w->conn_len = out_len;
}

static int hda_is_analog_out_pin(const hda_widget_t *w) {
    uint8_t dev, pconn;
    if (w->type != HDA_WID_PIN)
        return 0;
    if (w->wcap & HDA_WCAP_DIGITAL)
        return 0;
    if (w->pin_cap & (HDA_PINCAP_HDMI | HDA_PINCAP_DP))
        return 0;
    if (!(w->pin_cap & HDA_PINCAP_OUT))
        return 0;
    pconn = (uint8_t)HDA_DEFCFG_PORT_CONN(w->def_cfg);
    if (pconn == HDA_PORT_CONN_NONE)
        return 0;
    dev = (uint8_t)HDA_DEFCFG_DEVICE(w->def_cfg);
    return (dev == HDA_JACK_HP_OUT || dev == HDA_JACK_SPEAKER || dev == HDA_JACK_LINE_OUT);
}

static int hda_is_analog_in_pin(const hda_widget_t *w) {
    uint8_t dev, pconn;
    if (w->type != HDA_WID_PIN)
        return 0;
    if (w->wcap & HDA_WCAP_DIGITAL)
        return 0;
    if (w->pin_cap & (HDA_PINCAP_HDMI | HDA_PINCAP_DP))
        return 0;
    if (!(w->pin_cap & HDA_PINCAP_IN))
        return 0;
    pconn = (uint8_t)HDA_DEFCFG_PORT_CONN(w->def_cfg);
    if (pconn == HDA_PORT_CONN_NONE)
        return 0;
    dev = (uint8_t)HDA_DEFCFG_DEVICE(w->def_cfg);
    return (dev == HDA_JACK_MIC_IN || dev == HDA_JACK_LINE_IN ||
            dev == HDA_JACK_AUX || dev == HDA_JACK_CD);
}

static int hda_is_hdmi_out_pin(const hda_widget_t *w, uint8_t allow_unconnected) {
    uint8_t pconn;
    if (w->type != HDA_WID_PIN)
        return 0;
    if (!(w->pin_cap & (HDA_PINCAP_HDMI | HDA_PINCAP_DP)))
        return 0;
    if (!(w->pin_cap & HDA_PINCAP_OUT))
        return 0;
    pconn = (uint8_t)HDA_DEFCFG_PORT_CONN(w->def_cfg);
    if (!allow_unconnected && pconn == HDA_PORT_CONN_NONE)
        return 0;
    return 1;
}

static int hda_scan_single_codec(hda_dev_t *hda, uint8_t cad, uint8_t *afg_out,
                                 int *analog_score_out, int *hdmi_score_out) {
    uint32_t vendor = 0, nc = 0;
    uint8_t start, count, i, afg = 0;
    int score = 0;
    int hdmi_score = 0;

    if (hda_verb(hda, cad, HDA_NODE_ROOT, HDA_VERB_PARAMETERS, HDA_PAR_VENDOR_ID, &vendor) != 0)
        return -1;
    if (vendor == 0 || vendor == 0xFFFFFFFFu)
        return -1;

    if (hda_verb(hda, cad, HDA_NODE_ROOT, HDA_VERB_PARAMETERS, HDA_PAR_NODE_COUNT, &nc) != 0)
        return -1;
    start = (uint8_t)((nc >> 16) & 0xFFu);
    count = (uint8_t)(nc & 0xFFu);

    for (i = 0; i < count; i++) {
        uint32_t ftype = 0;
        uint8_t nid = (uint8_t)(start + i);
        if (hda_verb(hda, cad, nid, HDA_VERB_PARAMETERS, HDA_PAR_FUNCTION_TYPE, &ftype) == 0) {
            if ((ftype & 0xFFu) == HDA_GRP_AUDIO_FUNCTION) {
                afg = nid;
                break;
            }
        }
    }
    if (!afg)
        return -1;

    /* Score codec by analog pins vs HDMI/DP digital display pins */
    score = 1;
    if (hda_verb(hda, cad, afg, HDA_VERB_PARAMETERS, HDA_PAR_NODE_COUNT, &nc) == 0) {
        uint8_t wstart = (uint8_t)((nc >> 16) & 0xFFu);
        uint8_t wcount = (uint8_t)(nc & 0xFFu);
        for (i = 0; i < wcount && i < HDA_MAX_WIDGETS; i++) {
            hda_widget_t tmp;
            memset(&tmp, 0, sizeof(tmp));
            tmp.nid = (uint8_t)(wstart + i);
            if (hda_verb(hda, cad, tmp.nid, HDA_VERB_PARAMETERS, HDA_PAR_AUDIO_WIDGET_CAP, &tmp.wcap) != 0)
                continue;
            tmp.type = (uint8_t)((tmp.wcap & HDA_WCAP_TYPE_MASK) >> HDA_WCAP_TYPE_SHIFT);
            if (tmp.type == HDA_WID_PIN) {
                hda_verb(hda, cad, tmp.nid, HDA_VERB_PARAMETERS, HDA_PAR_PIN_CAP, &tmp.pin_cap);
                hda_verb(hda, cad, tmp.nid, HDA_VERB_GET_CONFIG_DEFAULT, 0, &tmp.def_cfg);
                if (hda_is_analog_out_pin(&tmp))
                    score += 100;
                else if (hda_is_analog_in_pin(&tmp))
                    score += 10;
                else if (hda_is_hdmi_out_pin(&tmp, 0))
                    hdmi_score += 100;
                else if (hda_is_hdmi_out_pin(&tmp, 1))
                    hdmi_score += 10;
            }
        }
    }

    *afg_out = afg;
    *analog_score_out = score;
    if (hdmi_score == 0 && (vendor >> 16) == 0x8086u)
        hdmi_score = 1;
    *hdmi_score_out = hdmi_score;
    return 0;
}

/* =========================================================================
 * Dynamic Widget Graph Path Finder (Linux hda_auto_parser.c / hda_generic.c)
 * ========================================================================= */

static int hda_dfs_to_dac(const hda_dev_t *hda, uint8_t cur_nid, uint8_t depth,
                          uint8_t max_depth, uint32_t visited_lo, uint32_t visited_hi,
                          const uint8_t *dac_used, uint8_t allow_shared,
                          hda_path_t *path) {
    const hda_widget_t *w = hda_find_widget_const(hda, cur_nid);
    uint8_t i;

    if (!w || depth >= max_depth || depth >= HDA_MAX_PATH_LEN)
        return 0;

    path->nids[depth] = cur_nid;

    /* Check if we reached an analog DAC */
    if (w->type == HDA_WID_AUD_OUT && !(w->wcap & HDA_WCAP_DIGITAL)) {
        if (!allow_shared && dac_used[cur_nid & 0x7Fu])
            return 0;
        path->conv_nid = cur_nid;
        path->len = (uint8_t)(depth + 1u);
        return 1;
    }

    /* Only recurse from starting pin or intermediate MIX / SEL nodes */
    if (depth > 0 && w->type != HDA_WID_AUD_MIX && w->type != HDA_WID_AUD_SEL)
        return 0;

    if (cur_nid < 32u)
        visited_lo |= (1u << cur_nid);
    else if (cur_nid < 64u)
        visited_hi |= (1u << (cur_nid - 32u));

    for (i = 0; i < w->conn_len; i++) {
        uint8_t next = w->conn[i];
        if (next < 32u && (visited_lo & (1u << next)))
            continue;
        if (next >= 32u && next < 64u && (visited_hi & (1u << (next - 32u))))
            continue;
        path->conn_idx[depth] = i;
        if (hda_dfs_to_dac(hda, next, (uint8_t)(depth + 1u), max_depth,
                           visited_lo, visited_hi, dac_used, allow_shared, path))
            return 1;
    }

    return 0;
}

static int hda_dfs_to_pin(const hda_dev_t *hda, uint8_t cur_nid, uint8_t target_pin,
                          uint8_t depth, uint8_t max_depth,
                          uint32_t visited_lo, uint32_t visited_hi,
                          hda_path_t *path) {
    const hda_widget_t *w = hda_find_widget_const(hda, cur_nid);
    uint8_t i;

    if (!w || depth >= max_depth || depth >= HDA_MAX_PATH_LEN)
        return 0;

    path->nids[depth] = cur_nid;

    if (cur_nid == target_pin) {
        path->pin_nid = target_pin;
        path->len = (uint8_t)(depth + 1u);
        return 1;
    }

    /* Only recurse from starting ADC or intermediate MIX / SEL nodes */
    if (depth > 0 && w->type != HDA_WID_AUD_MIX && w->type != HDA_WID_AUD_SEL)
        return 0;

    if (cur_nid < 32u)
        visited_lo |= (1u << cur_nid);
    else if (cur_nid < 64u)
        visited_hi |= (1u << (cur_nid - 32u));

    for (i = 0; i < w->conn_len; i++) {
        uint8_t next = w->conn[i];
        if (next < 32u && (visited_lo & (1u << next)))
            continue;
        if (next >= 32u && next < 64u && (visited_hi & (1u << (next - 32u))))
            continue;
        path->conn_idx[depth] = i;
        if (hda_dfs_to_pin(hda, next, target_pin, (uint8_t)(depth + 1u), max_depth,
                           visited_lo, visited_hi, path))
            return 1;
    }

    return 0;
}

static void hda_select_path_amps(const hda_dev_t *hda, hda_path_t *p) {
    uint8_t i;
    uint8_t best_vol_steps = 0;

    memset(&p->vol_amp, 0, sizeof(p->vol_amp));
    memset(&p->mute_amp, 0, sizeof(p->mute_amp));
    memset(&p->pin_mute_amp, 0, sizeof(p->pin_mute_amp));

    for (i = 0; i < p->len; i++) {
        const hda_widget_t *w = hda_find_widget_const(hda, p->nids[i]);
        uint8_t in_idx = (i + 1u < p->len) ? p->conn_idx[i] : 0u;
        if (!w)
            continue;

        /* Check OUT amp */
        if (w->wcap & HDA_WCAP_OUT_AMP) {
            hda_amp_ctl_t cand;
            hda_fill_amp_ctl(&cand, w->nid, 1u, 0u, w->amp_out_cap);

            /* Prefer converter/higher step count for volume */
            if (cand.num_steps > best_vol_steps ||
                (cand.num_steps > 0 && cand.num_steps == best_vol_steps &&
                 (w->type == HDA_WID_AUD_OUT || w->type == HDA_WID_AUD_IN))) {
                best_vol_steps = cand.num_steps;
                p->vol_amp = cand;
            }
            if (cand.can_mute) {
                if (!p->mute_amp.valid || w->type == HDA_WID_AUD_OUT || w->type == HDA_WID_PIN)
                    p->mute_amp = cand;
                if (!p->is_capture && w->nid == p->pin_nid)
                    p->pin_mute_amp = cand;
            }
        }

        /* Check IN amp */
        if (w->wcap & HDA_WCAP_IN_AMP) {
            hda_amp_ctl_t cand;
            hda_fill_amp_ctl(&cand, w->nid, 0u, in_idx, w->amp_in_cap);

            if (cand.num_steps > best_vol_steps ||
                (cand.num_steps > 0 && cand.num_steps == best_vol_steps &&
                 (w->type == HDA_WID_AUD_OUT || w->type == HDA_WID_AUD_IN))) {
                best_vol_steps = cand.num_steps;
                p->vol_amp = cand;
            }
            if (cand.can_mute) {
                if (!p->mute_amp.valid ||
                    (p->is_capture && w->type == HDA_WID_AUD_IN) ||
                    (!p->is_capture && !p->mute_amp.valid)) {
                    p->mute_amp = cand;
                }
                if (!p->is_capture && !p->pin_mute_amp.valid && w->type == HDA_WID_AUD_MIX)
                    p->pin_mute_amp = cand;
            }
        }
    }
}

static uint8_t hda_out_pin_prio(uint8_t dev) {
    switch (dev) {
    case HDA_JACK_HP_OUT:  return 1;
    case HDA_JACK_SPEAKER: return 2;
    case HDA_JACK_LINE_OUT:return 3;
    default:               return 9;
    }
}

static uint8_t hda_in_pin_prio(uint8_t dev) {
    switch (dev) {
    case HDA_JACK_MIC_IN:  return 1;
    case HDA_JACK_LINE_IN: return 2;
    case HDA_JACK_AUX:     return 3;
    case HDA_JACK_CD:      return 4;
    default:               return 9;
    }
}

static void hda_parse_paths(hda_dev_t *hda) {
    uint8_t out_pins[HDA_MAX_WIDGETS];
    uint8_t in_pins[HDA_MAX_WIDGETS];
    uint8_t num_out_pins = 0, num_in_pins = 0;
    uint8_t dac_used[128];
    uint8_t i, j;

    memset(dac_used, 0, sizeof(dac_used));
    hda->num_out_paths = 0;
    memset(&hda->in_path, 0, sizeof(hda->in_path));
    hda->hp_path_idx = -1;
    hda->spk_path_idx = -1;

    /* Collect analog output and input pins */
    for (i = 0; i < hda->num_widgets; i++) {
        if (hda_is_analog_out_pin(&hda->widgets[i]))
            out_pins[num_out_pins++] = hda->widgets[i].nid;
        if (hda_is_analog_in_pin(&hda->widgets[i]))
            in_pins[num_in_pins++] = hda->widgets[i].nid;
    }

    /* Sort output pins by priority: HP_OUT -> SPEAKER -> LINE_OUT */
    for (i = 0; i < num_out_pins; i++) {
        for (j = (uint8_t)(i + 1u); j < num_out_pins; j++) {
            const hda_widget_t *wi = hda_find_widget_const(hda, out_pins[i]);
            const hda_widget_t *wj = hda_find_widget_const(hda, out_pins[j]);
            if (hda_out_pin_prio((uint8_t)HDA_DEFCFG_DEVICE(wj->def_cfg)) <
                hda_out_pin_prio((uint8_t)HDA_DEFCFG_DEVICE(wi->def_cfg))) {
                uint8_t tmp = out_pins[i];
                out_pins[i] = out_pins[j];
                out_pins[j] = tmp;
            }
        }
    }

    /* Trace shortest path from each output pin to a DAC (preferring exclusive DAC) */
    for (i = 0; i < num_out_pins && hda->num_out_paths < HDA_MAX_OUT_PATHS; i++) {
        const hda_widget_t *pin = hda_find_widget_const(hda, out_pins[i]);
        hda_path_t path;
        uint8_t max_d;
        int found = 0;

        memset(&path, 0, sizeof(path));
        path.pin_nid = pin->nid;
        path.pin_dev = (uint8_t)HDA_DEFCFG_DEVICE(pin->def_cfg);
        path.pin_port_conn = (uint8_t)HDA_DEFCFG_PORT_CONN(pin->def_cfg);
        path.pin_cap_eapd = (uint8_t)((pin->pin_cap & HDA_PINCAP_EAPD) != 0);
        path.pin_cap_hp   = (uint8_t)((pin->pin_cap & HDA_PINCAP_HP_DRV) != 0);
        path.pin_cap_pres = (uint8_t)(((pin->pin_cap & HDA_PINCAP_PRES_DETECT) != 0) &&
                                      !(HDA_DEFCFG_MISC(pin->def_cfg) & HDA_DEFCFG_MISC_NO_PRESENCE));

        /* Iterative deepening: shortest path to an unused DAC first */
        for (max_d = 2; max_d <= HDA_MAX_PATH_LEN && !found; max_d++) {
            found = hda_dfs_to_dac(hda, pin->nid, 0, max_d, 0, 0, dac_used, 0, &path);
        }
        /* Fallback: allow sharing an already-assigned DAC */
        for (max_d = 2; max_d <= HDA_MAX_PATH_LEN && !found; max_d++) {
            found = hda_dfs_to_dac(hda, pin->nid, 0, max_d, 0, 0, dac_used, 1, &path);
        }

        if (found) {
            path.valid = 1;
            path.is_capture = 0;
            dac_used[path.conv_nid & 0x7Fu] = 1;
            hda_select_path_amps(hda, &path);
            if (path.pin_dev == HDA_JACK_HP_OUT && hda->hp_path_idx < 0)
                hda->hp_path_idx = (int8_t)hda->num_out_paths;
            if (path.pin_dev == HDA_JACK_SPEAKER && hda->spk_path_idx < 0)
                hda->spk_path_idx = (int8_t)hda->num_out_paths;
            hda->out_paths[hda->num_out_paths++] = path;
        }
    }

    /* Sort input pins by priority: MIC_IN -> LINE_IN -> AUX -> CD */
    for (i = 0; i < num_in_pins; i++) {
        for (j = (uint8_t)(i + 1u); j < num_in_pins; j++) {
            const hda_widget_t *wi = hda_find_widget_const(hda, in_pins[i]);
            const hda_widget_t *wj = hda_find_widget_const(hda, in_pins[j]);
            if (hda_in_pin_prio((uint8_t)HDA_DEFCFG_DEVICE(wj->def_cfg)) <
                hda_in_pin_prio((uint8_t)HDA_DEFCFG_DEVICE(wi->def_cfg))) {
                uint8_t tmp = in_pins[i];
                in_pins[i] = in_pins[j];
                in_pins[j] = tmp;
            }
        }
    }

    /* Trace shortest path from any analog ADC to the highest-priority input pin */
    for (i = 0; i < num_in_pins && !hda->in_path.valid; i++) {
        const hda_widget_t *pin = hda_find_widget_const(hda, in_pins[i]);
        uint8_t max_d;

        for (max_d = 2; max_d <= HDA_MAX_PATH_LEN && !hda->in_path.valid; max_d++) {
            for (j = 0; j < hda->num_widgets && !hda->in_path.valid; j++) {
                const hda_widget_t *w = &hda->widgets[j];
                hda_path_t path;
                if (w->type != HDA_WID_AUD_IN || (w->wcap & HDA_WCAP_DIGITAL))
                    continue;
                memset(&path, 0, sizeof(path));
                if (hda_dfs_to_pin(hda, w->nid, pin->nid, 0, max_d, 0, 0, &path)) {
                    path.valid = 1;
                    path.is_capture = 1;
                    path.conv_nid = w->nid;
                    path.pin_dev = (uint8_t)HDA_DEFCFG_DEVICE(pin->def_cfg);
                    path.pin_port_conn = (uint8_t)HDA_DEFCFG_PORT_CONN(pin->def_cfg);
                    path.pin_cap_vref = (uint8_t)((pin->pin_cap >> HDA_PINCAP_VREF_SHIFT) & 0x3Fu);
                    hda_select_path_amps(hda, &path);
                    hda->in_path = path;
                }
            }
        }
    }
}

/* =========================================================================
 * Path Activation & Jack Sense Auto-Mute
 * ========================================================================= */

static int hda_is_mixer_input_used_by_outputs(const hda_dev_t *hda, uint8_t mix_nid, uint8_t idx) {
    uint8_t p, h;
    for (p = 0; p < hda->num_out_paths; p++) {
        const hda_path_t *path = &hda->out_paths[p];
        for (h = 0; h + 1u < path->len; h++) {
            if (path->nids[h] == mix_nid && path->conn_idx[h] == idx)
                return 1;
        }
    }
    return 0;
}

static void hda_power_up_widget(hda_dev_t *hda, const hda_widget_t *w) {
    if (w && (w->wcap & HDA_WCAP_POWER))
        hda_verb(hda, hda->cad, w->nid, HDA_VERB_SET_POWER_STATE, 0x00u, NULL);
}

static void hda_apply_pin_output_state(hda_dev_t *hda, const hda_path_t *p, uint8_t active) {
    uint8_t pinctl = 0;
    if (active) {
        pinctl = HDA_PINCTL_OUT_EN;
        if (p->pin_dev == HDA_JACK_HP_OUT && p->pin_cap_hp)
            pinctl |= HDA_PINCTL_HP_EN;
    }
    hda_verb(hda, hda->cad, p->pin_nid, HDA_VERB_SET_PIN_WIDGET_CONTROL, pinctl, NULL);

    if (p->pin_mute_amp.valid) {
        uint8_t mute = active ? 0u : 1u;
        hda_write_amp(hda, &p->pin_mute_amp, 1u, 1u, p->pin_mute_amp.offset, mute);
    }
}

static void hda_apply_output_routing_and_mute(hda_dev_t *hda) {
    uint8_t i;
    for (i = 0; i < hda->num_out_paths; i++) {
        const hda_path_t *p = &hda->out_paths[i];
        uint8_t path_active = hda->out_mute ? 0u : 1u;

        if (hda->auto_mute_enabled) {
            if ((int8_t)i == hda->hp_path_idx)
                path_active = (!hda->out_mute && hda->hp_plugged) ? 1u : 0u;
            else if ((int8_t)i == hda->spk_path_idx)
                path_active = (!hda->out_mute && !hda->hp_plugged) ? 1u : 0u;
        }

        hda_apply_pin_output_state(hda, p, path_active);

        /* If mute_amp is distinct from pin_mute_amp (e.g. DAC mute), update it too */
        if (p->mute_amp.valid &&
            (!p->pin_mute_amp.valid || p->mute_amp.nid != p->pin_mute_amp.nid ||
             p->mute_amp.is_out != p->pin_mute_amp.is_out)) {
            uint8_t step_l, step_r;
            if (hda->soft_vol_enabled || p->mute_amp.num_steps == 0) {
                uint8_t unity = (p->mute_amp.offset <= p->mute_amp.num_steps)
                                ? p->mute_amp.offset : p->mute_amp.num_steps;
                step_l = step_r = unity;
            } else {
                step_l = hda_amp_ks_db_to_step(&p->mute_amp, hda->out_vol_l);
                step_r = hda_amp_ks_db_to_step(&p->mute_amp, hda->out_vol_r);
            }
            hda_write_amp(hda, &p->mute_amp, 1u, 0u, step_l, hda->out_mute);
            hda_write_amp(hda, &p->mute_amp, 0u, 1u, step_r, hda->out_mute);
        }
    }
}

static void hda_activate_codec(hda_dev_t *hda) {
    uint8_t i, h;

    /* Power up AFG to D0 */
    hda_verb(hda, hda->cad, hda->afg_nid, HDA_VERB_SET_POWER_STATE, 0x00u, NULL);
    osal_mdelay(10);

    /* Configure all output paths */
    for (i = 0; i < hda->num_out_paths; i++) {
        const hda_path_t *p = &hda->out_paths[i];
        const hda_widget_t *dac = hda_find_widget_const(hda, p->conv_nid);

        for (h = 0; h < p->len; h++) {
            const hda_widget_t *w = hda_find_widget_const(hda, p->nids[h]);
            if (!w)
                continue;
            hda_power_up_widget(hda, w);

            if (h + 1u < p->len) {
                if (w->type != HDA_WID_AUD_MIX && w->conn_len > 1u) {
                    hda_verb(hda, hda->cad, w->nid, HDA_VERB_SET_CONNECT_SEL, p->conn_idx[h], NULL);
                }
                if (w->wcap & HDA_WCAP_IN_AMP) {
                    if (w->type == HDA_WID_AUD_MIX) {
                        uint8_t k;
                        for (k = 0; k < w->conn_len; k++) {
                            hda_amp_ctl_t a;
                            uint8_t used = (uint8_t)hda_is_mixer_input_used_by_outputs(hda, w->nid, k);
                            hda_fill_amp_ctl(&a, w->nid, 0u, k, w->amp_in_cap);
                            hda_write_amp(hda, &a, 1u, 1u, a.offset, used ? 0u : 1u);
                        }
                    } else {
                        hda_amp_ctl_t a;
                        hda_fill_amp_ctl(&a, w->nid, 0u, p->conn_idx[h], w->amp_in_cap);
                        hda_write_amp(hda, &a, 1u, 1u, a.offset, 0u);
                    }
                }
            }
            if (w->wcap & HDA_WCAP_OUT_AMP) {
                hda_amp_ctl_t a;
                hda_fill_amp_ctl(&a, w->nid, 1u, 0u, w->amp_out_cap);
                hda_write_amp(hda, &a, 1u, 1u, a.offset, 0u);
            }
        }

        /* Configure DAC stream tag & default format (48kHz, 16-bit, stereo) */
        if (dac) {
            hda_verb(hda, hda->cad, dac->nid, HDA_VERB_SET_CHANNEL_STREAMID,
                     (uint8_t)(hda->out_stream.tag << 4), NULL);
            hda_verb16(hda, hda->cad, dac->nid, HDA_VERB4_SET_STREAM_FORMAT,
                       hda->out_stream.format, NULL);
        }

        /* Enable EAPD if pin supports it (e.g. ALC269VC pins 0x14 & 0x15) */
        if (p->pin_cap_eapd) {
            hda_verb(hda, hda->cad, p->pin_nid, HDA_VERB_SET_EAPD_BTLENABLE,
                     HDA_EAPDBTL_EAPD, NULL);
        }
    }

    /* Configure input path */
    if (hda->in_path.valid) {
        const hda_path_t *p = &hda->in_path;
        const hda_widget_t *adc = hda_find_widget_const(hda, p->conv_nid);
        uint8_t pinctl;

        for (h = 0; h < p->len; h++) {
            const hda_widget_t *w = hda_find_widget_const(hda, p->nids[h]);
            if (!w)
                continue;
            hda_power_up_widget(hda, w);

            if (h + 1u < p->len) {
                if (w->type != HDA_WID_AUD_MIX && w->conn_len > 1u) {
                    hda_verb(hda, hda->cad, w->nid, HDA_VERB_SET_CONNECT_SEL, p->conn_idx[h], NULL);
                }
                if (w->wcap & HDA_WCAP_IN_AMP) {
                    if (w->type == HDA_WID_AUD_MIX) {
                        uint8_t k;
                        for (k = 0; k < w->conn_len; k++) {
                            hda_amp_ctl_t a;
                            hda_fill_amp_ctl(&a, w->nid, 0u, k, w->amp_in_cap);
                            hda_write_amp(hda, &a, 1u, 1u, a.offset, (k == p->conn_idx[h]) ? 0u : 1u);
                        }
                    } else {
                        hda_amp_ctl_t a;
                        hda_fill_amp_ctl(&a, w->nid, 0u, p->conn_idx[h], w->amp_in_cap);
                        hda_write_amp(hda, &a, 1u, 1u, a.offset, 0u);
                    }
                }
            }
            if (w->wcap & HDA_WCAP_OUT_AMP) {
                hda_amp_ctl_t a;
                hda_fill_amp_ctl(&a, w->nid, 1u, 0u, w->amp_out_cap);
                hda_write_amp(hda, &a, 1u, 1u, a.offset, 0u);
            }
            if (w->nid == p->pin_nid && (w->wcap & HDA_WCAP_IN_AMP)) {
                hda_amp_ctl_t a;
                hda_fill_amp_ctl(&a, w->nid, 0u, 0u, w->amp_in_cap);
                hda_write_amp(hda, &a, 1u, 1u, a.offset, 0u);
            }
        }

        /* Configure input pin (IN_EN + VREF80 for mic if supported) */
        pinctl = HDA_PINCTL_IN_EN;
        if (p->pin_dev == HDA_JACK_MIC_IN) {
            if (p->pin_cap_vref & HDA_PINCAP_VREF_80)
                pinctl |= HDA_PINCTL_VREF_80;
            else if (p->pin_cap_vref & HDA_PINCAP_VREF_50)
                pinctl |= HDA_PINCTL_VREF_50;
        }
        hda_verb(hda, hda->cad, p->pin_nid, HDA_VERB_SET_PIN_WIDGET_CONTROL, pinctl, NULL);

        /* Configure ADC stream tag & default format */
        if (adc) {
            hda_verb(hda, hda->cad, adc->nid, HDA_VERB_SET_CHANNEL_STREAMID,
                     (uint8_t)(hda->in_stream.tag << 4), NULL);
            hda_verb16(hda, hda->cad, adc->nid, HDA_VERB4_SET_STREAM_FORMAT,
                       hda->in_stream.format, NULL);
        }
    }

    /* Initialize default software volume (0 dB clamped to hardware range) & unmuted */
    {
        int32_t lo, hi;
        uint32_t step;
        hda_get_output_vol_range(hda, &lo, &hi, &step);
        hda->out_vol_l = (0 > hi) ? hi : (0 < lo ? lo : 0);
        hda->out_vol_r = hda->out_vol_l;
        hda->out_mute = 0;

        hda_get_input_vol_range(hda, &lo, &hi, &step);
        hda->in_vol_l = (0 > hi) ? hi : (0 < lo ? lo : 0);
        hda->in_vol_r = hda->in_vol_l;
        hda->in_mute = 0;
    }

    /* Enable headphone jack-sense auto-mute if both HP and Speaker paths exist */
    hda->auto_mute_enabled = 0;
    hda->hp_plugged = 0;
    if (hda->hp_path_idx >= 0 && hda->spk_path_idx >= 0) {
        const hda_path_t *hp = &hda->out_paths[hda->hp_path_idx];
        const hda_widget_t *hp_w = hda_find_widget_const(hda, hp->pin_nid);
        if (hp->pin_cap_pres) {
            hda->auto_mute_enabled = 1;
            if (hda->rirb_irq_en && hp_w && (hp_w->wcap & HDA_WCAP_UNSOL_CAP)) {
                hda_verb(hda, hda->cad, hp->pin_nid, HDA_VERB_SET_UNSOLICITED_ENABLE,
                         (uint8_t)(HDA_UNSOL_ENABLED | (hda->hp_unsol_tag & 0x3Fu)), NULL);
            }
        }
    }

    /* Apply initial volume & routing (including jack sense read if enabled) */
    hda_set_output_volume(hda, -1, hda->out_vol_l);
    hda_set_input_volume(hda, -1, hda->in_vol_l);
    if (hda->auto_mute_enabled)
        hda_update_jack_sense(hda);
    else
        hda_apply_output_routing_and_mute(hda);
}

/* =========================================================================
 * HDMI / DisplayPort Codec Discovery & Configuration (Linux patch_hdmi.c)
 * ========================================================================= */

static uint8_t hda_intel_hdmi_vendor_nid(uint32_t vendor_id) {
    if ((vendor_id >> 16) != 0x8086u)
        return 0u;
    if (vendor_id >= 0x8086280Fu && vendor_id <= 0x8086287Fu)
        return 0x02u; /* IceLake / TigerLake / AlderLake / RaptorLake / MeteorLake */
    if (vendor_id == 0x8086280Cu || vendor_id == 0x8086280Du)
        return 0x0Bu; /* CannonLake / GeminiLake */
    if (vendor_id >= 0x80862807u && vendor_id <= 0x8086280Bu)
        return 0x08u; /* Haswell / Broadwell / Skylake / Broxton / Kabylake */
    return 0u;
}

static int hda_hdmi_write_infoframe(hda_dev_t *hda, uint8_t pin_nid, uint8_t channels, uint8_t is_dp) {
    uint8_t frame[14];
    uint8_t len;
    uint8_t i;
    uint8_t cc = (channels > 0u) ? (uint8_t)(channels - 1u) : 1u;

    memset(frame, 0, sizeof(frame));
    if (is_dp) {
        /* DisplayPort Audio InfoFrame: 3-byte SDP header (no checksum byte) + payload */
        frame[0] = 0x84u; /* Audio InfoFrame type */
        frame[1] = 0x1Bu; /* DP payload/packet len */
        frame[2] = 0x44u; /* DP version (0x11 << 2) */
        frame[3] = (uint8_t)(cc & 0x07u); /* CC in [2:0], CT=0 (stream header) */
        frame[6] = 0x00u; /* CA = 0x00 (FL/FR stereo) */
        len = 8u;
    } else {
        uint8_t sum = 0;
        frame[0] = 0x84u; /* Audio InfoFrame type */
        frame[1] = 0x01u; /* Version 1 */
        frame[2] = 0x0Au; /* Payload length = 10 */
        frame[3] = 0x00u; /* Checksum placeholder */
        frame[4] = (uint8_t)(cc & 0x07u); /* CC in [2:0], CT=0 (stream header) */
        frame[7] = 0x00u; /* CA = 0x00 (FL/FR stereo) */
        for (i = 0; i < 9u; i++)
            sum = (uint8_t)(sum + frame[i]);
        frame[3] = (uint8_t)(0u - sum);
        len = (uint8_t)sizeof(frame);
    }

    if (hda_verb(hda, hda->hdmi.cad, pin_nid, HDA_VERB_SET_HDMI_DIP_INDEX, 0x00u, NULL) != 0)
        return -1;
    if (hda_verb(hda, hda->hdmi.cad, pin_nid, HDA_VERB_SET_HDMI_DIP_XMIT, HDA_DIP_XMIT_DISABLE, NULL) != 0)
        return -1;
    if (hda_verb(hda, hda->hdmi.cad, pin_nid, HDA_VERB_SET_HDMI_DIP_INDEX, 0x00u, NULL) != 0)
        return -1;
    for (i = 0; i < len; i++) {
        if (hda_verb(hda, hda->hdmi.cad, pin_nid, HDA_VERB_SET_HDMI_DIP_DATA, frame[i], NULL) != 0)
            return -1;
    }
    if (hda_verb(hda, hda->hdmi.cad, pin_nid, HDA_VERB_SET_HDMI_DIP_INDEX, 0x00u, NULL) != 0)
        return -1;
    if (hda_verb(hda, hda->hdmi.cad, pin_nid, HDA_VERB_SET_HDMI_DIP_XMIT, HDA_DIP_XMIT_BEST, NULL) != 0)
        return -1;
    return 0;
}

static int hda_hdmi_apply_pin_mute(hda_dev_t *hda, const hda_hdmi_path_t *p, uint8_t mute) {
    uint8_t pinctl = mute ? 0x00u : HDA_PINCTL_OUT_EN;

    if (p->dev_list_len > 0) {
        if (hda_verb(hda, hda->hdmi.cad, p->pin_nid, HDA_VERB_SET_DEV_SEL, 0x00u, NULL) != 0)
            return -1;
    }

    if (p->pin_out_amp.valid) {
        if (hda_write_amp_cad(hda, hda->hdmi.cad, &p->pin_out_amp, 1u, 1u, p->pin_out_amp.offset, mute) != 0)
            return -1;
    }

    return hda_verb(hda, hda->hdmi.cad, p->pin_nid, HDA_VERB_SET_PIN_WIDGET_CONTROL, pinctl, NULL);
}

static void hda_hdmi_program_stream(hda_dev_t *hda, uint8_t tag, uint16_t hda_fmt) {
    uint8_t i, s;
    uint8_t channels = (uint8_t)((hda_fmt & 0x0Fu) + 1u);
    uint32_t cvt_done[4];

    if (!hda->hdmi.found || hda->hdmi.num_paths == 0)
        return;

    memset(cvt_done, 0, sizeof(cvt_done));

    for (i = 0; i < hda->hdmi.num_paths; i++) {
        const hda_hdmi_path_t *p = &hda->hdmi.paths[i];
        uint8_t cvt_bits = (channels > 0u) ? (uint8_t)(channels - 1u) : 1u;
        uint8_t cnid;
        if (!p->valid)
            continue;

        cnid = (uint8_t)(p->conv_nid & 0x7Fu);
        /* Program digital converter once per converter NID */
        if (!(cvt_done[cnid >> 5] & (1u << (cnid & 31u)))) {
            cvt_done[cnid >> 5] |= (1u << (cnid & 31u));
            if (hda_verb(hda, hda->hdmi.cad, p->conv_nid, HDA_VERB_SET_POWER_STATE, 0x00u, NULL) != 0 ||
                hda_verb(hda, hda->hdmi.cad, p->conv_nid, HDA_VERB_SET_CHANNEL_STREAMID,
                         (uint8_t)((tag & 0x0Fu) << 4), NULL) != 0 ||
                hda_verb16(hda, hda->hdmi.cad, p->conv_nid, HDA_VERB4_SET_STREAM_FORMAT, hda_fmt, NULL) != 0 ||
                hda_verb(hda, hda->hdmi.cad, p->conv_nid, HDA_VERB_SET_DIGI_CONVERT_1,
                         HDA_DIG1_ENABLE, NULL) != 0 ||
                hda_verb(hda, hda->hdmi.cad, p->conv_nid, HDA_VERB_SET_CVT_CHAN_COUNT,
                         cvt_bits, NULL) != 0)
                continue;
        }

        if (hda_verb(hda, hda->hdmi.cad, p->pin_nid, HDA_VERB_SET_POWER_STATE, 0x00u, NULL) != 0)
            continue;
        if (p->dev_list_len > 0) {
            if (hda_verb(hda, hda->hdmi.cad, p->pin_nid, HDA_VERB_SET_DEV_SEL, 0x00u, NULL) != 0)
                continue;
        }
        if (p->conn_len > 1u) {
            if (hda_verb(hda, hda->hdmi.cad, p->pin_nid, HDA_VERB_SET_CONNECT_SEL, p->conn_idx, NULL) != 0)
                continue;
        }

        /* ASP slot mapping: map active channels cleanly (for mono, mirror ch0 to slot 0 & 1? No, keep 1:1 matching CVT_CHAN_COUNT) */
        for (s = 0; s < 8u; s++) {
            uint8_t ch = (s < channels) ? s : 0x0Fu;
            if (hda_verb(hda, hda->hdmi.cad, p->pin_nid, HDA_VERB_SET_ASP_CHAN_SLOT,
                         (uint8_t)((ch << 4) | s), NULL) != 0)
                break;
        }
        if (s < 8u)
            continue;

        if (hda_hdmi_apply_pin_mute(hda, p, hda->out_mute) != 0)
            continue;
        (void)hda_hdmi_write_infoframe(hda, p->pin_nid, channels, p->is_dp);
    }
}

static int hda_probe_hdmi_codec(hda_dev_t *hda, uint8_t cad, uint8_t afg) {
    uint32_t vendor_id = 0, nc = 0, afg_out_cap = 0;
    uint8_t vendor_nid;
    uint8_t wstart = 0, wcount = 0, i;
    uint8_t cvt_nids[16];
    uint8_t cvt_used[16];
    uint8_t num_cvts = 0;
    uint8_t allow_unconn;

    memset(&hda->hdmi, 0, sizeof(hda->hdmi));
    memset(cvt_nids, 0, sizeof(cvt_nids));
    memset(cvt_used, 0, sizeof(cvt_used));

    if (hda_verb(hda, cad, HDA_NODE_ROOT, HDA_VERB_PARAMETERS, HDA_PAR_VENDOR_ID, &vendor_id) != 0)
        return -1;

    vendor_nid = hda_intel_hdmi_vendor_nid(vendor_id);
    if (vendor_nid != 0) {
        uint32_t vparam = 0;
        if (hda_verb(hda, cad, vendor_nid, HDA_VERB_INTEL_GET_VENDOR, 0x00u, &vparam) == 0) {
            uint8_t new_param = (uint8_t)((vparam & 0xFFu) |
                                          HDA_INTEL_EN_ALL_PIN_CVTS |
                                          HDA_INTEL_EN_DP12);
            hda_verb(hda, cad, vendor_nid, HDA_VERB_INTEL_SET_VENDOR, new_param, NULL);
        }
    }

    /* Power up AFG before enumerating hidden pins/converters */
    hda_verb(hda, cad, afg, HDA_VERB_SET_POWER_STATE, 0x00u, NULL);
    osal_mdelay(2);

    hda_verb(hda, cad, afg, HDA_VERB_PARAMETERS, HDA_PAR_AMP_OUT_CAP, &afg_out_cap);
    if (hda_verb(hda, cad, afg, HDA_VERB_PARAMETERS, HDA_PAR_NODE_COUNT, &nc) != 0)
        return -1;

    wstart = (uint8_t)((nc >> 16) & 0xFFu);
    wcount = (uint8_t)(nc & 0xFFu);

    /* Pass 1: collect digital output converters */
    for (i = 0; i < wcount && num_cvts < (uint8_t)sizeof(cvt_nids); i++) {
        uint8_t nid = (uint8_t)(wstart + i);
        uint32_t wcap = 0;
        uint8_t type;
        if (hda_verb(hda, cad, nid, HDA_VERB_PARAMETERS, HDA_PAR_AUDIO_WIDGET_CAP, &wcap) != 0)
            continue;
        type = (uint8_t)((wcap & HDA_WCAP_TYPE_MASK) >> HDA_WCAP_TYPE_SHIFT);
        if (type == HDA_WID_AUD_OUT && (wcap & HDA_WCAP_DIGITAL)) {
            cvt_nids[num_cvts++] = nid;
        }
    }
    if (num_cvts == 0)
        return -1;

    hda->hdmi.cad = cad;
    hda->hdmi.afg_nid = afg;
    hda->hdmi.vendor_id = vendor_id;
    hda->hdmi.afg_amp_out_cap = afg_out_cap;

    /* Pass 2: collect connected HDMI/DP pins (fallback to all HDMI/DP pins if none marked) */
    for (allow_unconn = 0; allow_unconn < 2u && hda->hdmi.num_paths == 0; allow_unconn++) {
        for (i = 0; i < wcount && hda->hdmi.num_paths < HDA_MAX_HDMI_PATHS; i++) {
            hda_widget_t w;
            uint32_t devlist_len = 0;
            uint32_t sense = 0;
            uint8_t c, k;
            int chosen_idx = -1;
            uint8_t chosen_cvt = 0;

            memset(&w, 0, sizeof(w));
            w.nid = (uint8_t)(wstart + i);
            if (hda_verb(hda, cad, w.nid, HDA_VERB_PARAMETERS, HDA_PAR_AUDIO_WIDGET_CAP, &w.wcap) != 0)
                continue;
            w.type = (uint8_t)((w.wcap & HDA_WCAP_TYPE_MASK) >> HDA_WCAP_TYPE_SHIFT);
            if (w.type != HDA_WID_PIN)
                continue;

            hda_verb(hda, cad, w.nid, HDA_VERB_PARAMETERS, HDA_PAR_PIN_CAP, &w.pin_cap);
            hda_verb(hda, cad, w.nid, HDA_VERB_GET_CONFIG_DEFAULT, 0x00u, &w.def_cfg);
            if (!hda_is_hdmi_out_pin(&w, allow_unconn))
                continue;

            hda_verb(hda, cad, w.nid, HDA_VERB_PARAMETERS, HDA_PAR_DEVLIST_LEN, &devlist_len);
            if ((devlist_len & 0x3Fu) > 0)
                hda_verb(hda, cad, w.nid, HDA_VERB_SET_DEV_SEL, 0x00u, NULL);

            hda_read_conn_list(hda, cad, &w);
            if (allow_unconn == 0u && w.conn_len == 0u)
                continue;

            /* Prefer an unassigned converter in the pin's connection list */
            for (c = 0; c < w.conn_len && chosen_idx < 0; c++) {
                for (k = 0; k < num_cvts; k++) {
                    if (cvt_nids[k] == w.conn[c] && !cvt_used[k]) {
                        chosen_idx = (int)c;
                        chosen_cvt = cvt_nids[k];
                        cvt_used[k] = 1u;
                        break;
                    }
                }
            }
            /* Fallback: share an already-assigned digital converter in connection list */
            if (chosen_idx < 0) {
                for (c = 0; c < w.conn_len && chosen_idx < 0; c++) {
                    for (k = 0; k < num_cvts; k++) {
                        if (cvt_nids[k] == w.conn[c]) {
                            chosen_idx = (int)c;
                            chosen_cvt = cvt_nids[k];
                            break;
                        }
                    }
                }
            }
            if (chosen_idx < 0) {
                chosen_idx = 0;
                chosen_cvt = cvt_nids[0];
            }

            {
                hda_hdmi_path_t *hp = &hda->hdmi.paths[hda->hdmi.num_paths++];
                memset(hp, 0, sizeof(*hp));
                hp->valid        = 1u;
                hp->pin_nid      = w.nid;
                hp->conv_nid     = chosen_cvt;
                hp->conn_idx     = (uint8_t)chosen_idx;
                hp->conn_len     = w.conn_len;
                hp->pin_cap_dp   = (uint8_t)((w.pin_cap & HDA_PINCAP_DP) != 0);
                hp->dev_list_len = (uint8_t)(devlist_len & 0x3Fu);

                if (w.wcap & HDA_WCAP_OUT_AMP) {
                    uint32_t amp_cap = afg_out_cap;
                    if (w.wcap & HDA_WCAP_AMP_OVRD)
                        hda_verb(hda, cad, w.nid, HDA_VERB_PARAMETERS, HDA_PAR_AMP_OUT_CAP, &amp_cap);
                    hda_fill_amp_ctl(&hp->pin_out_amp, w.nid, 1u, 0u, amp_cap);
                }

                if (w.pin_cap & HDA_PINCAP_TRIG_REQ) {
                    hda_verb(hda, cad, w.nid, HDA_VERB_SET_PIN_SENSE, 0x00u, NULL);
                    osal_udelay(100);
                }
                if (hda_verb(hda, cad, w.nid, HDA_VERB_GET_PIN_SENSE, 0x00u, &sense) == 0) {
                    hp->present   = (uint8_t)((sense & HDA_PINSENSE_PRESENCE) != 0);
                    hp->eld_valid = (uint8_t)((sense & HDA_PINSENSE_ELDV) != 0);
                    if (hp->eld_valid) {
                        uint32_t eldd = 0;
                        if (hda_verb(hda, cad, w.nid, HDA_VERB_GET_HDMI_ELDD, 0x05u, &eldd) == 0 &&
                            (eldd & 0x80000000u)) {
                            /* CEA ELD byte 5 bits [3:2]: 00 = HDMI, 01 = DisplayPort */
                            hp->is_dp = (uint8_t)(((eldd & 0x0Cu) == 0x04u) ? 1u : 0u);
                        }
                    }
                }
            }
        }
    }

    if (hda->hdmi.num_paths == 0)
        return -1;

    hda->hdmi.found = 1u;
    hda_hdmi_program_stream(hda, hda->out_stream.tag, hda->out_stream.format);
    return 0;
}

int hda_probe_codecs(hda_dev_t *hda) {
    uint8_t cad, best_cad = 0, best_afg = 0, i;
    uint8_t best_hdmi_cad = 0, best_hdmi_afg = 0;
    int best_score = 0;
    int best_hdmi_score = 0;
    uint32_t nc = 0;

    if (hda->statests == 0) {
        hda->statests = osal_r16(hda->mmio, HDA_REG_STATESTS) & 0x7FFFu;
    }
    if (hda->statests == 0)
        return -1;

    for (cad = 0; cad < HDA_MAX_CODECS; cad++) {
        uint8_t afg = 0;
        int analog_score = 0, hdmi_score = 0;
        if (!(hda->statests & (1u << cad)))
            continue;

        if (hda_scan_single_codec(hda, cad, &afg, &analog_score, &hdmi_score) != 0) {
            /* If CORB/RIRB failed on first codec, try PIO fallback once */
            if (hda->use_corb_rirb && best_score == 0 && best_hdmi_score == 0) {
                hda->use_corb_rirb = 0;
                if (hda_scan_single_codec(hda, cad, &afg, &analog_score, &hdmi_score) != 0) {
                    hda->use_corb_rirb = 1;
                    continue;
                }
                osal_log("[hda] CORB/RIRB unresponsive, fell back to PIO\n");
            } else {
                continue;
            }
        }

        if (analog_score > best_score) {
            best_score = analog_score;
            best_cad = cad;
            best_afg = afg;
        }
        if (hdmi_score > best_hdmi_score) {
            best_hdmi_score = hdmi_score;
            best_hdmi_cad = cad;
            best_hdmi_afg = afg;
        }
    }

    /* Require at least one analog codec (score > 1) or one enabled HDMI/DP codec */
    if (best_score <= 1 && (hda->disable_hdmi || best_hdmi_score == 0))
        return -1;

    if (best_score > 1 && best_afg != 0) {
        hda->codec_found = 1;
        hda->cad = best_cad;
        hda->afg_nid = best_afg;

        hda_verb(hda, best_cad, HDA_NODE_ROOT, HDA_VERB_PARAMETERS, HDA_PAR_VENDOR_ID, &hda->vendor_id);
        hda_verb(hda, best_cad, HDA_NODE_ROOT, HDA_VERB_PARAMETERS, HDA_PAR_REV_ID, &hda->rev_id);
        hda_verb(hda, best_cad, best_afg, HDA_VERB_GET_SUBSYSTEM_ID, 0, &hda->subsys_id);
        hda_verb(hda, best_cad, best_afg, HDA_VERB_PARAMETERS, HDA_PAR_AMP_IN_CAP, &hda->afg_amp_in_cap);
        hda_verb(hda, best_cad, best_afg, HDA_VERB_PARAMETERS, HDA_PAR_AMP_OUT_CAP, &hda->afg_amp_out_cap);
        hda_verb(hda, best_cad, best_afg, HDA_VERB_PARAMETERS, HDA_PAR_PCM, &hda->afg_pcm_cap);
        hda_verb(hda, best_cad, best_afg, HDA_VERB_PARAMETERS, HDA_PAR_STREAM, &hda->afg_stream_cap);

        /* Walk AFG subordinate widgets */
        hda->num_widgets = 0;
        if (hda_verb(hda, best_cad, best_afg, HDA_VERB_PARAMETERS, HDA_PAR_NODE_COUNT, &nc) == 0) {
            uint8_t wstart = (uint8_t)((nc >> 16) & 0xFFu);
            uint8_t wcount = (uint8_t)(nc & 0xFFu);

            for (i = 0; i < wcount && hda->num_widgets < HDA_MAX_WIDGETS; i++) {
                hda_widget_t *w = &hda->widgets[hda->num_widgets];
                memset(w, 0, sizeof(*w));
                w->nid = (uint8_t)(wstart + i);

                if (hda_verb(hda, best_cad, w->nid, HDA_VERB_PARAMETERS,
                             HDA_PAR_AUDIO_WIDGET_CAP, &w->wcap) != 0)
                    continue;
                w->type = (uint8_t)((w->wcap & HDA_WCAP_TYPE_MASK) >> HDA_WCAP_TYPE_SHIFT);

                if (w->type == HDA_WID_PIN) {
                    hda_verb(hda, best_cad, w->nid, HDA_VERB_PARAMETERS, HDA_PAR_PIN_CAP, &w->pin_cap);
                    hda_verb(hda, best_cad, w->nid, HDA_VERB_GET_CONFIG_DEFAULT, 0, &w->def_cfg);
                }

                if (w->wcap & HDA_WCAP_IN_AMP) {
                    if (w->wcap & HDA_WCAP_AMP_OVRD)
                        hda_verb(hda, best_cad, w->nid, HDA_VERB_PARAMETERS, HDA_PAR_AMP_IN_CAP, &w->amp_in_cap);
                    else
                        w->amp_in_cap = hda->afg_amp_in_cap;
                }
                if (w->wcap & HDA_WCAP_OUT_AMP) {
                    if (w->wcap & HDA_WCAP_AMP_OVRD)
                        hda_verb(hda, best_cad, w->nid, HDA_VERB_PARAMETERS, HDA_PAR_AMP_OUT_CAP, &w->amp_out_cap);
                    else
                        w->amp_out_cap = hda->afg_amp_out_cap;
                }

                hda_read_conn_list(hda, best_cad, w);
                hda->num_widgets++;
            }
        }

        hda_parse_paths(hda);
        hda_activate_codec(hda);
    }

    if (!hda->disable_hdmi && best_hdmi_score > 0 && best_hdmi_afg != 0) {
        hda_probe_hdmi_codec(hda, best_hdmi_cad, best_hdmi_afg);
    }

    return (hda->codec_found || hda->hdmi.found) ? 0 : -1;
}

int hda_probe_hdmi_late(hda_dev_t *hda) {
    uint16_t mask;
    uint8_t cad, best_hdmi_cad = 0, best_hdmi_afg = 0;
    int best_hdmi_score = 0;

    if (!hda || hda->disable_hdmi)
        return -1;
    if (hda->hdmi.found)
        return 0;

    mask = (uint16_t)((osal_r16(hda->mmio, HDA_REG_STATESTS) & 0x7FFFu) | hda->statests | (1u << 2));
    for (cad = 0; cad < HDA_MAX_CODECS; cad++) {
        uint8_t afg = 0;
        int analog_score = 0, hdmi_score = 0;
        if (!(mask & (1u << cad)))
            continue;
        if (hda->codec_found && cad == hda->cad)
            continue;
        if (hda_scan_single_codec(hda, cad, &afg, &analog_score, &hdmi_score) != 0)
            continue;
        if (hdmi_score > best_hdmi_score) {
            best_hdmi_score = hdmi_score;
            best_hdmi_cad = cad;
            best_hdmi_afg = afg;
        }
    }

    if (best_hdmi_score > 0 && best_hdmi_afg != 0) {
        hda_probe_hdmi_codec(hda, best_hdmi_cad, best_hdmi_afg);
    }

    return hda->hdmi.found ? 0 : -1;
}

void hda_hdmi_refresh_sense(hda_dev_t *hda) {
    uint8_t i;

    if (!hda || !hda->hdmi.found || hda->hdmi.num_paths == 0)
        return;

    for (i = 0; i < hda->hdmi.num_paths; i++) {
        hda_hdmi_path_t *hp = &hda->hdmi.paths[i];
        uint32_t sense = 0;
        if (!hp->valid)
            continue;
        if (hp->dev_list_len > 0) {
            hda_verb(hda, hda->hdmi.cad, hp->pin_nid, HDA_VERB_SET_DEV_SEL, 0x00u, NULL);
        }
        if (hda_verb(hda, hda->hdmi.cad, hp->pin_nid, HDA_VERB_GET_PIN_SENSE, 0x00u, &sense) == 0) {
            hp->present   = (uint8_t)((sense & HDA_PINSENSE_PRESENCE) != 0);
            hp->eld_valid = (uint8_t)((sense & HDA_PINSENSE_ELDV) != 0);
            if (hp->eld_valid) {
                uint32_t eldd = 0;
                if (hda_verb(hda, hda->hdmi.cad, hp->pin_nid, HDA_VERB_GET_HDMI_ELDD, 0x05u, &eldd) == 0 &&
                    (eldd & 0x80000000u)) {
                    /* CEA ELD byte 5 bits [3:2]: 00 = HDMI, 01 = DisplayPort */
                    hp->is_dp = (uint8_t)(((eldd & 0x0Cu) == 0x04u) ? 1u : 0u);
                }
            }
        }
    }
}

void hda_dump_paths(const hda_dev_t *hda) {
    uint8_t i, h;

    osal_log("[hda] Codec #%u: vendor=0x%08x subsys=0x%08x afg=0x%02x widgets=%u (via %s)\n",
             hda->cad, hda->vendor_id, hda->subsys_id, hda->afg_nid, hda->num_widgets,
             hda->use_corb_rirb ? "CORB/RIRB" : "PIO");

    for (i = 0; i < hda->num_out_paths; i++) {
        const hda_path_t *p = &hda->out_paths[i];
        osal_log("[hda] OutPath[%u] (%s, eapd=%u, pres=%u): ",
                 i, hda_jack_dev_name(p->pin_dev), p->pin_cap_eapd, p->pin_cap_pres);
        /* Print source -> sink (DAC -> ... -> Pin) */
        for (h = p->len; h > 0; h--) {
            const hda_widget_t *w = hda_find_widget_const(hda, p->nids[h - 1u]);
            osal_log("%s(0x%02x)%s",
                     w ? hda_wid_type_name(w->type) : "?",
                     p->nids[h - 1u],
                     (h > 1u) ? " -> " : "");
        }
        osal_log(" | vol=0x%02x(%s,steps=%u,step=%u) mute=0x%02x(%s)\n",
                 p->vol_amp.valid ? p->vol_amp.nid : 0,
                 p->vol_amp.is_out ? "out" : "in",
                 p->vol_amp.num_steps,
                 p->vol_amp.step_size + 1u,
                 p->mute_amp.valid ? p->mute_amp.nid : 0,
                 p->mute_amp.is_out ? "out" : "in");
    }

    if (hda->in_path.valid) {
        const hda_path_t *p = &hda->in_path;
        osal_log("[hda] InPath (%s, vref=0x%02x): ",
                 hda_jack_dev_name(p->pin_dev), p->pin_cap_vref);
        /* Print source -> sink (Pin -> ... -> ADC) */
        for (h = p->len; h > 0; h--) {
            const hda_widget_t *w = hda_find_widget_const(hda, p->nids[h - 1u]);
            osal_log("%s(0x%02x)%s",
                     w ? hda_wid_type_name(w->type) : "?",
                     p->nids[h - 1u],
                     (h > 1u) ? " -> " : "");
        }
        osal_log(" | vol=0x%02x(%s,steps=%u,step=%u) mute=0x%02x(%s)\n",
                 p->vol_amp.valid ? p->vol_amp.nid : 0,
                 p->vol_amp.is_out ? "out" : "in",
                 p->vol_amp.num_steps,
                 p->vol_amp.step_size + 1u,
                 p->mute_amp.valid ? p->mute_amp.nid : 0,
                 p->mute_amp.is_out ? "out" : "in");
    } else {
        osal_log("[hda] InPath: none\n");
    }

    if (hda->hdmi.found) {
        osal_log("[hda] HDMI Codec #%u: vendor=0x%08x afg=0x%02x paths=%u\n",
                 hda->hdmi.cad, hda->hdmi.vendor_id, hda->hdmi.afg_nid, hda->hdmi.num_paths);
        for (i = 0; i < hda->hdmi.num_paths; i++) {
            const hda_hdmi_path_t *hp = &hda->hdmi.paths[i];
            osal_log("[hda] HdmiPath[%u] (%s, pres=%u, eldv=%u): CVT(0x%02x) -> PIN(0x%02x)\n",
                     i, hp->pin_cap_dp ? "DP/HDMI" : "HDMI", hp->present, hp->eld_valid,
                     hp->conv_nid, hp->pin_nid);
        }
    }
}

/* =========================================================================
 * Jack Sense & Unsolicited Response Handling
 * ========================================================================= */

int hda_update_jack_sense(hda_dev_t *hda) {
    uint32_t sense = 0;
    const hda_path_t *hp;
    const hda_widget_t *hp_w;

    if (!hda->auto_mute_enabled || hda->hp_path_idx < 0)
        return 0;

    hp = &hda->out_paths[hda->hp_path_idx];
    hp_w = hda_find_widget_const(hda, hp->pin_nid);

    if (hp_w && (hp_w->pin_cap & HDA_PINCAP_TRIG_REQ)) {
        hda_verb(hda, hda->cad, hp->pin_nid, HDA_VERB_SET_PIN_SENSE, 0x00u, NULL);
        osal_udelay(100);
    }

    if (hda_verb(hda, hda->cad, hp->pin_nid, HDA_VERB_GET_PIN_SENSE, 0x00u, &sense) != 0)
        return -1;

    hda->hp_plugged = (uint8_t)((sense & HDA_PINSENSE_PRESENCE) != 0);
    hda_apply_output_routing_and_mute(hda);
    return (int)hda->hp_plugged;
}

int hda_process_unsol(hda_dev_t *hda) {
    int handled = 0;
    int need_jack_update = 0;

    hda_poll_rirb(hda);

    while (hda->unsol_tail != hda->unsol_head) {
        uint32_t res = hda->unsol_res[hda->unsol_tail];
        uint32_t ex  = hda->unsol_ex[hda->unsol_tail];
        uint8_t tag  = (uint8_t)((res >> HDA_UNSOL_RES_TAG_SHIFT) & 0x3Fu);
        uint8_t cad  = (uint8_t)(ex & 0x0Fu);

        hda->unsol_tail = (uint8_t)((hda->unsol_tail + 1u) & (HDA_UNSOL_QUEUE_SIZE - 1u));
        handled++;

        if (hda->auto_mute_enabled && cad == hda->cad && tag == hda->hp_unsol_tag)
            need_jack_update = 1;
    }

    if (need_jack_update)
        hda_update_jack_sense(hda);

    return handled;
}

/* =========================================================================
 * Stream Format Encoding (Linux sound/hda/hdac_device.c)
 * ========================================================================= */

#define HDA_RATE(base, mult, div) \
    ((uint16_t)(((base == 44) ? (1u << 14) : 0u) | \
                (((mult) - 1u) << 11) | (((div) - 1u) << 8)))

typedef struct {
    uint32_t hz;
    uint16_t fmt;
} hda_rate_entry_t;

static const hda_rate_entry_t g_hda_rates[] = {
    {   8000u, HDA_RATE(48, 1, 6) },
    {   9600u, HDA_RATE(48, 1, 5) },
    {  11025u, HDA_RATE(44, 1, 4) },
    {  16000u, HDA_RATE(48, 1, 3) },
    {  22050u, HDA_RATE(44, 1, 2) },
    {  24000u, HDA_RATE(48, 1, 2) },
    {  32000u, HDA_RATE(48, 2, 3) },
    {  44100u, HDA_RATE(44, 1, 1) },
    {  48000u, HDA_RATE(48, 1, 1) },
    {  88200u, HDA_RATE(44, 2, 1) },
    {  96000u, HDA_RATE(48, 2, 1) },
    { 176400u, HDA_RATE(44, 4, 1) },
    { 192000u, HDA_RATE(48, 4, 1) },
};

uint16_t hda_encode_format(uint32_t sample_rate, uint16_t bits, uint16_t channels) {
    uint16_t fmt = 0;
    size_t i;
    int rate_ok = 0;

    if (channels == 0 || channels > 8)
        return 0;

    for (i = 0; i < sizeof(g_hda_rates) / sizeof(g_hda_rates[0]); i++) {
        if (g_hda_rates[i].hz == sample_rate) {
            fmt = g_hda_rates[i].fmt;
            rate_ok = 1;
            break;
        }
    }
    if (!rate_ok)
        return 0;

    switch (bits) {
    case 8:  fmt |= HDA_FMT_BITS_8;  break;
    case 16: fmt |= HDA_FMT_BITS_16; break;
    case 20: fmt |= HDA_FMT_BITS_20; break;
    case 24: fmt |= HDA_FMT_BITS_24; break;
    case 32: fmt |= HDA_FMT_BITS_32; break;
    default: return 0;
    }

    fmt |= (uint16_t)((channels - 1u) & 0x0Fu);
    return fmt;
}

/* =========================================================================
 * Stream Descriptor Control (Linux sound/hda/hdac_stream.c)
 * ========================================================================= */

int hda_stream_reset(hda_dev_t *hda, hda_stream_t *s) {
    uint32_t base = s->sd_offset;
    uint32_t timeout;

    /* Stop stream and wait for RUN=0 before asserting SRST (HDA Spec 3.3.35) */
    osal_w8(hda->mmio, base + HDA_SD_CTL, 0);
    timeout = 100;
    while ((osal_r8(hda->mmio, base + HDA_SD_CTL) & HDA_SD_CTL_RUN) && timeout--)
        osal_udelay(10);
    osal_w8(hda->mmio, base + HDA_SD_STS, HDA_SD_STS_INT_MASK);
    s->running = 0;

    /* Assert SRST */
    osal_w8(hda->mmio, base + HDA_SD_CTL, HDA_SD_CTL_SRST);
    osal_udelay(3);
    timeout = 1000;
    while (!(osal_r8(hda->mmio, base + HDA_SD_CTL) & HDA_SD_CTL_SRST) && timeout--)
        osal_udelay(10);

    /* Deassert SRST */
    osal_w8(hda->mmio, base + HDA_SD_CTL, 0);
    osal_udelay(3);
    timeout = 1000;
    while ((osal_r8(hda->mmio, base + HDA_SD_CTL) & HDA_SD_CTL_SRST) && timeout--)
        osal_udelay(10);

    if (osal_r8(hda->mmio, base + HDA_SD_CTL) & HDA_SD_CTL_SRST)
        return -1;
    osal_w8(hda->mmio, base + HDA_SD_STS, HDA_SD_STS_INT_MASK);
    return 0;
}

int hda_stream_alloc_bdl(hda_stream_t *s) {
    if (!s)
        return -1;
    if (!s->bdl) {
        s->bdl = (hda_bdl_entry_t *)osal_dma_alloc(4096, 4096, &s->bdl_phys);
        if (!s->bdl)
            return -1;
    }
    return 0;
}

int hda_stream_setup(hda_dev_t *hda, hda_stream_t *s,
                     uint64_t dma_phys, uint32_t buf_size,
                     uint16_t num_frags, uint16_t hda_fmt) {
    uint32_t base = s->sd_offset;
    uint32_t frag_size, off;
    uint16_t i;

    if (!hda->mmio || buf_size == 0 || num_frags < 2 || num_frags > 256 || hda_fmt == 0)
        return -1;

    if (hda_stream_alloc_bdl(s) != 0)
        return -1;

    if (hda_stream_reset(hda, s) != 0)
        return -1;

    /* Build cyclic BDL with IOC on every fragment */
    frag_size = buf_size / (uint32_t)num_frags;
    off = 0;
    for (i = 0; i < num_frags; i++) {
        uint32_t len = (i + 1u == num_frags) ? (buf_size - off) : frag_size;
        uint64_t addr = dma_phys + off;
        s->bdl[i].addr_lo = (uint32_t)addr;
        s->bdl[i].addr_hi = (uint32_t)(addr >> 32);
        s->bdl[i].length  = len;
        s->bdl[i].flags   = 1u; /* IOC */
        off += len;
    }
    osal_mb();

    s->format = hda_fmt;
    s->buf_size = buf_size;
    s->bdl_entries = num_frags;

    /* Clear sticky status bits */
    osal_w8(hda->mmio, base + HDA_SD_STS, HDA_SD_STS_INT_MASK);

    /* Program stream tag in SD_CTL[23:20] (byte 2) */
    osal_w8(hda->mmio, base + HDA_SD_CTL_3B, (uint8_t)((s->tag & 0x0Fu) << 4));

    /* Program CBL, LVI, FMT, BDL base */
    osal_w32(hda->mmio, base + HDA_SD_CBL, buf_size);
    osal_w16(hda->mmio, base + HDA_SD_LVI, (uint16_t)(num_frags - 1u));
    osal_w16(hda->mmio, base + HDA_SD_FMT, hda_fmt);
    osal_w32(hda->mmio, base + HDA_SD_BDPL, (uint32_t)s->bdl_phys);
    osal_w32(hda->mmio, base + HDA_SD_BDPU, (uint32_t)(s->bdl_phys >> 32));

    /* Program codec converter(s) with matching stream tag and format */
    if (hda->codec_found) {
        if (!s->is_capture) {
            uint8_t p;
            for (p = 0; p < hda->num_out_paths; p++) {
                uint8_t nid = hda->out_paths[p].conv_nid;
                hda_verb(hda, hda->cad, nid, HDA_VERB_SET_CHANNEL_STREAMID,
                         (uint8_t)(s->tag << 4), NULL);
                hda_verb16(hda, hda->cad, nid, HDA_VERB4_SET_STREAM_FORMAT, hda_fmt, NULL);
            }
        } else if (hda->in_path.valid) {
            uint8_t nid = hda->in_path.conv_nid;
            hda_verb(hda, hda->cad, nid, HDA_VERB_SET_CHANNEL_STREAMID,
                     (uint8_t)(s->tag << 4), NULL);
            hda_verb16(hda, hda->cad, nid, HDA_VERB4_SET_STREAM_FORMAT, hda_fmt, NULL);
        }
    }
    if (!s->is_capture && hda->hdmi.found) {
        hda_hdmi_program_stream(hda, s->tag, hda_fmt);
    }

    return 0;
}

void hda_stream_start(hda_dev_t *hda, hda_stream_t *s) {
    uint32_t base = s->sd_offset;
    uint32_t intctl, ssync;

    /* Ensure stream is not held synchronized in SSYNC */
    ssync = osal_r32(hda->mmio, HDA_REG_SSYNC);
    osal_w32(hda->mmio, HDA_REG_SSYNC, ssync & ~(1u << s->index));

    /* Clear any pending status and mark running BEFORE enabling SIE/RUN */
    osal_w8(hda->mmio, base + HDA_SD_STS, HDA_SD_STS_INT_MASK);
    osal_w8(hda->mmio, base + HDA_SD_CTL_3B, (uint8_t)((s->tag & 0x0Fu) << 4));
    s->running = 1;

    /* Enable this stream's SIE bit in INTCTL */
    intctl = osal_r32(hda->mmio, HDA_REG_INTCTL);
    osal_w32(hda->mmio, HDA_REG_INTCTL, intctl | (1u << s->index));

    /* Start DMA + IOCE */
    osal_mb();
    osal_w8(hda->mmio, base + HDA_SD_CTL, (uint8_t)(HDA_SD_CTL_RUN | HDA_SD_CTL_IOCE));
}

void hda_stream_stop(hda_dev_t *hda, hda_stream_t *s) {
    uint32_t base = s->sd_offset;
    uint32_t intctl;
    uint32_t timeout = 100;

    s->running = 0;
    intctl = osal_r32(hda->mmio, HDA_REG_INTCTL);
    osal_w32(hda->mmio, HDA_REG_INTCTL, intctl & ~(1u << s->index));

    osal_w8(hda->mmio, base + HDA_SD_CTL, 0);
    while ((osal_r8(hda->mmio, base + HDA_SD_CTL) & HDA_SD_CTL_RUN) && timeout--)
        osal_udelay(10);
    osal_w8(hda->mmio, base + HDA_SD_STS, HDA_SD_STS_INT_MASK);
    (void)osal_r32(hda->mmio, HDA_REG_INTSTS);
}

uint32_t hda_stream_get_lpib(hda_dev_t *hda, const hda_stream_t *s) {
    return osal_r32(hda->mmio, s->sd_offset + HDA_SD_LPIB);
}

uint8_t hda_stream_read_sts(hda_dev_t *hda, const hda_stream_t *s) {
    return osal_r8(hda->mmio, s->sd_offset + HDA_SD_STS);
}

void hda_stream_ack_sts(hda_dev_t *hda, const hda_stream_t *s, uint8_t mask) {
    osal_w8(hda->mmio, s->sd_offset + HDA_SD_STS, (uint8_t)(mask & HDA_SD_STS_INT_MASK));
}

/* =========================================================================
 * High-Level Volume & Mute Controls
 * ========================================================================= */

/* Q15 linear gain table: 0.0 dB down to -96.0 dB in 0.5 dB steps */
static const uint16_t g_hda_db_half_q15[193] = {
    32768u, 30935u, 29205u, 27571u, 26029u, 24573u, 23198u, 21900u,
    20675u, 19519u, 18427u, 17396u, 16423u, 15504u, 14637u, 13818u,
    13045u, 12315u, 11627u, 10976u, 10362u,  9783u,  9235u,  8719u,
     8231u,  7771u,  7336u,  6925u,  6538u,  6172u,  5827u,  5501u,
     5193u,  4903u,  4629u,  4370u,  4125u,  3894u,  3677u,  3471u,
     3277u,  3093u,  2920u,  2757u,  2603u,  2457u,  2320u,  2190u,
     2068u,  1952u,  1843u,  1740u,  1642u,  1550u,  1464u,  1382u,
     1305u,  1232u,  1163u,  1098u,  1036u,   978u,   924u,   872u,
      823u,   777u,   734u,   693u,   654u,   617u,   583u,   550u,
      519u,   490u,   463u,   437u,   413u,   389u,   368u,   347u,
      328u,   309u,   292u,   276u,   260u,   246u,   232u,   219u,
      207u,   195u,   184u,   174u,   164u,   155u,   146u,   138u,
      130u,   123u,   116u,   110u,   104u,    98u,    92u,    87u,
       82u,    78u,    73u,    69u,    65u,    62u,    58u,    55u,
       52u,    49u,    46u,    44u,    41u,    39u,    37u,    35u,
       33u,    31u,    29u,    28u,    26u,    25u,    23u,    22u,
       21u,    20u,    18u,    17u,    16u,    16u,    15u,    14u,
       13u,    12u,    12u,    11u,    10u,    10u,     9u,     9u,
        8u,     8u,     7u,     7u,     7u,     6u,     6u,     6u,
        5u,     5u,     5u,     4u,     4u,     4u,     4u,     3u,
        3u,     3u,     3u,     3u,     3u,     2u,     2u,     2u,
        2u,     2u,     2u,     2u,     2u,     2u,     1u,     1u,
        1u,     1u,     1u,     1u,     1u,     1u,     1u,     1u,
        1u,     1u,     1u,     1u,     1u,     1u,     1u,     1u,
        0u
};

uint16_t hda_ks_db_to_q15(int32_t db_val) {
    uint32_t atten, half_db;
    if (db_val >= 0)
        return 32768u;
    if (db_val <= -96 * 65536)
        return 0u;
    atten = (uint32_t)(-db_val);
    half_db = (atten + 16384u) >> 15;
    if (half_db >= 192u)
        return 0u;
    return g_hda_db_half_q15[half_db];
}

void hda_set_soft_vol_mode(hda_dev_t *hda, uint8_t enable) {
    if (!hda)
        return;
    hda->soft_vol_enabled = enable ? 1u : 0u;
    if (hda->codec_found) {
        hda_set_output_volume(hda, 0, hda->out_vol_l);
        hda_set_output_volume(hda, 1, hda->out_vol_r);
        hda_apply_output_routing_and_mute(hda);
    }
}

void hda_get_output_vol_range(const hda_dev_t *hda,
                              int32_t *min_db, int32_t *max_db, uint32_t *step_db) {
    if (hda && hda->soft_vol_enabled) {
        if (min_db)  *min_db  = -64 * 65536;
        if (max_db)  *max_db  = 0;
        if (step_db) *step_db = 32768u; /* 0.5 dB */
        return;
    }
    {
        const hda_amp_ctl_t *amp = (hda->num_out_paths > 0) ? &hda->out_paths[0].vol_amp : NULL;
        hda_amp_get_ks_range(amp, min_db, max_db, step_db);
    }
}

void hda_get_input_vol_range(const hda_dev_t *hda,
                             int32_t *min_db, int32_t *max_db, uint32_t *step_db) {
    const hda_amp_ctl_t *amp = hda->in_path.valid ? &hda->in_path.vol_amp : NULL;
    hda_amp_get_ks_range(amp, min_db, max_db, step_db);
}

int hda_set_output_volume(hda_dev_t *hda, int channel, int32_t db_val) {
    int32_t lo, hi;
    uint32_t step_db;
    uint8_t i;

    hda_get_output_vol_range(hda, &lo, &hi, &step_db);
    if (db_val < lo) db_val = lo;
    if (db_val > hi) db_val = hi;

    if (channel <= 0) hda->out_vol_l = db_val;
    if (channel != 0) hda->out_vol_r = db_val;

    for (i = 0; i < hda->num_out_paths; i++) {
        const hda_amp_ctl_t *amp = &hda->out_paths[i].vol_amp;
        uint8_t unity;
        if (!amp->valid)
            continue;
        unity = (amp->offset <= amp->num_steps) ? amp->offset : amp->num_steps;
        if (channel <= 0) {
            uint8_t step = hda->soft_vol_enabled ? unity : hda_amp_ks_db_to_step(amp, hda->out_vol_l);
            hda_write_amp(hda, amp, 1u, 0u, step, hda->out_mute);
        }
        if (channel != 0) {
            uint8_t step = hda->soft_vol_enabled ? unity : hda_amp_ks_db_to_step(amp, hda->out_vol_r);
            hda_write_amp(hda, amp, 0u, 1u, step, hda->out_mute);
        }
    }
    return 0;
}

int32_t hda_get_output_volume(const hda_dev_t *hda, int channel) {
    return (channel == 1) ? hda->out_vol_r : hda->out_vol_l;
}

int hda_set_output_mute(hda_dev_t *hda, uint8_t mute) {
    uint8_t i;
    hda->out_mute = mute ? 1u : 0u;
    if (hda->codec_found) {
        hda_apply_output_routing_and_mute(hda);
        /* Also refresh vol_amp mute bit if vol_amp itself is mute-capable */
        hda_set_output_volume(hda, 0, hda->out_vol_l);
        hda_set_output_volume(hda, 1, hda->out_vol_r);
    }
    if (hda->hdmi.found) {
        for (i = 0; i < hda->hdmi.num_paths; i++) {
            const hda_hdmi_path_t *p = &hda->hdmi.paths[i];
            if (!p->valid)
                continue;
            if (hda_hdmi_apply_pin_mute(hda, p, hda->out_mute) != 0)
                continue;
        }
    }
    return 0;
}

uint8_t hda_get_output_mute(const hda_dev_t *hda) {
    return hda->out_mute;
}

int hda_set_input_volume(hda_dev_t *hda, int channel, int32_t db_val) {
    int32_t lo, hi;
    uint32_t step_db;

    hda_get_input_vol_range(hda, &lo, &hi, &step_db);
    if (db_val < lo) db_val = lo;
    if (db_val > hi) db_val = hi;

    if (channel <= 0) hda->in_vol_l = db_val;
    if (channel != 0) hda->in_vol_r = db_val;

    if (hda->in_path.valid && hda->in_path.vol_amp.valid) {
        const hda_amp_ctl_t *amp = &hda->in_path.vol_amp;
        if (channel <= 0) {
            uint8_t step = hda_amp_ks_db_to_step(amp, hda->in_vol_l);
            hda_write_amp(hda, amp, 1u, 0u, step, hda->in_mute);
        }
        if (channel != 0) {
            uint8_t step = hda_amp_ks_db_to_step(amp, hda->in_vol_r);
            hda_write_amp(hda, amp, 0u, 1u, step, hda->in_mute);
        }
    }
    return 0;
}

int32_t hda_get_input_volume(const hda_dev_t *hda, int channel) {
    return (channel == 1) ? hda->in_vol_r : hda->in_vol_l;
}

int hda_set_input_mute(hda_dev_t *hda, uint8_t mute) {
    hda->in_mute = mute ? 1u : 0u;
    if (hda->in_path.valid) {
        const hda_amp_ctl_t *m = &hda->in_path.mute_amp;
        if (m->valid) {
            uint8_t sl = (m->num_steps > 0) ? hda_amp_ks_db_to_step(m, hda->in_vol_l) : m->offset;
            uint8_t sr = (m->num_steps > 0) ? hda_amp_ks_db_to_step(m, hda->in_vol_r) : m->offset;
            hda_write_amp(hda, m, 1u, 0u, sl, hda->in_mute);
            hda_write_amp(hda, m, 0u, 1u, sr, hda->in_mute);
        }
    }
    hda_set_input_volume(hda, 0, hda->in_vol_l);
    hda_set_input_volume(hda, 1, hda->in_vol_r);
    return 0;
}

uint8_t hda_get_input_mute(const hda_dev_t *hda) {
    return hda->in_mute;
}
