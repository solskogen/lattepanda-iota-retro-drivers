/*
 * test_hda.c - Bare-metal QEMU test for common/hwcore/hda_core.c
 *
 * Exercises:
 *   - PCI discovery of Intel HDA (ich9-intel-hda)
 *   - Controller reset, GCAP/STATESTS, 256-entry CORB/RIRB setup & verb round-trips
 *   - Dynamic widget graph parser (output & input paths + amp capabilities)
 *   - Volume/mute KS dB <-> HDA amp step hardware verification
 *   - Format encoding for 8/16/20/24-bit, 1-2ch, 8k..192kHz
 *   - Output stream BDL DMA: LPIB progression & BCIS interrupt flag over ~150ms
 *   - Input stream BDL DMA: LPIB progression & BCIS interrupt flag over ~150ms
 */

#include "libk.h"
#include "hda_core.h"

#ifndef HDA_TEST_NAME
#define HDA_TEST_NAME "hda"
#endif

static uint8_t read_hw_amp(hda_dev_t *hda, const hda_amp_ctl_t *amp, uint8_t left) {
    uint32_t resp = 0;
    uint16_t param = (uint16_t)((amp->is_out ? (1u << 15) : 0u) |
                                (left ? (1u << 13) : 0u) |
                                (amp->is_out ? 0u : (amp->index & 0x0Fu)));
    /* GET_AMP_GAIN_MUTE is a 4-bit verb 0xB with 16-bit payload */
    hda_verb16(hda, hda->cad, amp->nid, 0xBu, param, &resp);
    return (uint8_t)(resp & 0xFFu);
}

void test_main(void) {
    pci_dev_t dev;
    volatile void *mmio;
    hda_dev_t hda;
    uint32_t resp = 0;
    int rc;

    /* 1. Discover Intel HDA controller by PCI class 0x040300 */
    rc = pci_find(0xFFFF, 0xFFFF, 0x040300, 0, &dev);
    TEST_ASSERT(rc == 0, "Intel HDA PCI device (class 040300) not found");
    kprintf("[%s] Found HDA PCI %04x:%04x at %02x:%02x.%x BAR0=0x%08x\n",
            HDA_TEST_NAME, dev.vendor, dev.device, dev.bus, dev.dev, dev.fn,
            (uint32_t)dev.bar[0]);
    TEST_ASSERT(dev.bar[0] != 0 && !dev.bar_is_io[0], "Invalid HDA MMIO BAR0");

    /* Reset TCSEL (PCI config 0x44) to TC0 just like Win98 driver */
    pci_write8(dev.bus, dev.dev, dev.fn, HDA_PCI_TCSEL, 0x00);

    mmio = (volatile void *)(uintptr_t)dev.bar[0];

    /* 2. Controller reset & CORB/RIRB init */
    rc = hda_init(&hda, mmio, 0);
    TEST_ASSERT(rc == 0, "hda_init failed");
    kprintf("[%s] HDA v%u.%u GCAP=0x%04x ISS=%u OSS=%u BSS=%u STATESTS=0x%04x CORB=%u RIRB=%u\n",
            HDA_TEST_NAME, hda.vmaj, hda.vmin, hda.gcap,
            hda.num_iss, hda.num_oss, hda.num_bss, hda.statests,
            hda.corb_size, hda.rirb_size);

    TEST_ASSERT(hda.use_corb_rirb == 1, "CORB/RIRB did not initialize");
    TEST_ASSERT(hda.num_iss > 0 && hda.num_oss > 0, "No input/output streams reported");
    TEST_ASSERT(hda.statests != 0, "No HDA codecs detected in STATESTS");

    /* 3. CORB/RIRB verb round-trip check */
    rc = hda_verb(&hda, 0, HDA_NODE_ROOT, HDA_VERB_PARAMETERS, HDA_PAR_VENDOR_ID, &resp);
    TEST_ASSERT(rc == 0 && resp != 0 && resp != 0xFFFFFFFFu,
                "CORB/RIRB vendor ID verb failed (rc=%d resp=0x%08x)", rc, resp);
    kprintf("[%s] CORB/RIRB round-trip OK: codec#0 vendor=0x%08x\n", HDA_TEST_NAME, resp);

    /* 4. Dynamic widget graph parser */
    rc = hda_probe_codecs(&hda);
    TEST_ASSERT(rc == 0 && hda.codec_found, "hda_probe_codecs failed");
    TEST_ASSERT(hda.use_corb_rirb == 1, "CORB/RIRB fell back to PIO unexpectedly");
    hda_dump_paths(&hda);

    TEST_ASSERT(hda.num_out_paths >= 1, "Widget parser found no output path");
    TEST_ASSERT(hda.in_path.valid == 1, "Widget parser found no input path");

    /* 5. Format encoding checks (8/16/20/24-bit, 1-2ch, 8k..192kHz) */
    TEST_ASSERT(hda_encode_format(8000, 8, 1)    == 0x0500u, "fmt 8k/8/1");
    TEST_ASSERT(hda_encode_format(11025, 16, 1)  == 0x4310u, "fmt 11025/16/1");
    TEST_ASSERT(hda_encode_format(22050, 16, 2)  == 0x4111u, "fmt 22050/16/2");
    TEST_ASSERT(hda_encode_format(44100, 16, 2)  == 0x4011u, "fmt 44100/16/2");
    TEST_ASSERT(hda_encode_format(48000, 16, 2)  == 0x0011u, "fmt 48000/16/2");
    TEST_ASSERT(hda_encode_format(96000, 20, 2)  == 0x0821u, "fmt 96000/20/2");
    TEST_ASSERT(hda_encode_format(192000, 24, 2) == 0x1831u, "fmt 192000/24/2");
    TEST_ASSERT(hda_encode_format(12345, 16, 2)  == 0x0000u, "fmt invalid rate");
    kprintf("[%s] Format encoding checks OK\n", HDA_TEST_NAME);

    /* 6. Volume / Mute KS dB <-> HDA amp step hardware check */
    {
        int32_t min_db = 0, max_db = 0;
        uint32_t step_db = 0;
        hda_get_output_vol_range(&hda, &min_db, &max_db, &step_db);
        kprintf("[%s] Output vol range: min=%d max=%d step=%u (1/65536 dB)\n",
                HDA_TEST_NAME, min_db, max_db, step_db);

        if (hda.out_paths[0].vol_amp.valid && hda.out_paths[0].vol_amp.num_steps > 0) {
            const hda_amp_ctl_t *vamp = &hda.out_paths[0].vol_amp;
            int32_t target_l = -12 * 65536;
            int32_t target_r = -6 * 65536;
            uint8_t exp_l = hda_amp_ks_db_to_step(vamp, target_l);
            uint8_t exp_r = hda_amp_ks_db_to_step(vamp, target_r);
            uint8_t hw_l, hw_r;

            hda_set_output_volume(&hda, 0, target_l);
            hda_set_output_volume(&hda, 1, target_r);
            hw_l = read_hw_amp(&hda, vamp, 1);
            hw_r = read_hw_amp(&hda, vamp, 0);
            kprintf("[%s] Output amp verify: L=0x%02x (exp 0x%02x) R=0x%02x (exp 0x%02x)\n",
                    HDA_TEST_NAME, hw_l, exp_l, hw_r, exp_r);
            TEST_ASSERT((hw_l & 0x7Fu) == exp_l, "Output L amp step mismatch");
            TEST_ASSERT((hw_r & 0x7Fu) == exp_r, "Output R amp step mismatch");

            if (vamp->can_mute) {
                hda_set_output_mute(&hda, 1);
                hw_l = read_hw_amp(&hda, vamp, 1);
                TEST_ASSERT((hw_l & HDA_AMP_MUTE) != 0, "Output mute bit did not set");
                hda_set_output_mute(&hda, 0);
                hw_l = read_hw_amp(&hda, vamp, 1);
                TEST_ASSERT((hw_l & HDA_AMP_MUTE) == 0, "Output mute bit did not clear");
            }
            /* Restore 0 dB */
            hda_set_output_volume(&hda, -1, 0);
        }

        hda_get_input_vol_range(&hda, &min_db, &max_db, &step_db);
        kprintf("[%s] Input vol range:  min=%d max=%d step=%u (1/65536 dB)\n",
                HDA_TEST_NAME, min_db, max_db, step_db);
    }

    /* 7. Output stream BDL DMA test (~150 ms) */
    {
        const uint32_t buf_size = 16384; /* 4 frags x 4096 B (~21.3 ms/frag @ 48k/16/2ch) */
        uint16_t *pcm = (uint16_t *)dma_alloc(buf_size, 4096);
        uint16_t fmt = hda_encode_format(48000, 16, 2);
        uint32_t i, lpib_first = 0, lpib_last = 0, lpib_changes = 0;
        uint32_t bcis_hits = 0;

        TEST_ASSERT(pcm != NULL, "Failed to allocate output DMA buffer");
        for (i = 0; i < buf_size / 2; i++) {
            pcm[i] = (uint16_t)((i & 31) ? 0x1000 : 0xF000);
        }

        rc = hda_stream_setup(&hda, &hda.out_stream,
                              (uint64_t)(uintptr_t)pcm, buf_size, 4, fmt);
        TEST_ASSERT(rc == 0, "hda_stream_setup (output) failed");

        hda_stream_start(&hda, &hda.out_stream);
        lpib_first = hda_stream_get_lpib(&hda, &hda.out_stream);
        lpib_last = lpib_first;

        for (i = 0; i < 150; i++) {
            uint32_t cur;
            uint8_t sts;
            mdelay(1);
            cur = hda_stream_get_lpib(&hda, &hda.out_stream);
            if (cur != lpib_last) {
                lpib_changes++;
                lpib_last = cur;
            }
            sts = hda_stream_read_sts(&hda, &hda.out_stream);
            if (sts & HDA_SD_STS_BCIS) {
                bcis_hits++;
                hda_stream_ack_sts(&hda, &hda.out_stream, HDA_SD_STS_BCIS);
            }
        }

        hda_stream_stop(&hda, &hda.out_stream);
        kprintf("[%s] Output stream: LPIB start=%u end=%u changes=%u BCIS_hits=%u\n",
                HDA_TEST_NAME, lpib_first, lpib_last, lpib_changes, bcis_hits);
        TEST_ASSERT(lpib_changes > 0, "Output stream LPIB did not advance");
        TEST_ASSERT(bcis_hits > 0, "Output stream BCIS status bit never set");
    }

    /* 8. Input stream BDL DMA test (~150 ms) */
    {
        const uint32_t buf_size = 16384;
        uint8_t *cap = (uint8_t *)dma_alloc(buf_size, 4096);
        uint16_t fmt = hda_encode_format(48000, 16, 2);
        uint32_t i, lpib_first = 0, lpib_last = 0, lpib_changes = 0;
        uint32_t bcis_hits = 0;

        TEST_ASSERT(cap != NULL, "Failed to allocate input DMA buffer");

        rc = hda_stream_setup(&hda, &hda.in_stream,
                              (uint64_t)(uintptr_t)cap, buf_size, 4, fmt);
        TEST_ASSERT(rc == 0, "hda_stream_setup (input) failed");

        hda_stream_start(&hda, &hda.in_stream);
        lpib_first = hda_stream_get_lpib(&hda, &hda.in_stream);
        lpib_last = lpib_first;

        for (i = 0; i < 150; i++) {
            uint32_t cur;
            uint8_t sts;
            mdelay(1);
            cur = hda_stream_get_lpib(&hda, &hda.in_stream);
            if (cur != lpib_last) {
                lpib_changes++;
                lpib_last = cur;
            }
            sts = hda_stream_read_sts(&hda, &hda.in_stream);
            if (sts & HDA_SD_STS_BCIS) {
                bcis_hits++;
                hda_stream_ack_sts(&hda, &hda.in_stream, HDA_SD_STS_BCIS);
            }
        }

        hda_stream_stop(&hda, &hda.in_stream);
        kprintf("[%s] Input stream:  LPIB start=%u end=%u changes=%u BCIS_hits=%u\n",
                HDA_TEST_NAME, lpib_first, lpib_last, lpib_changes, bcis_hits);
        TEST_ASSERT(lpib_changes > 0, "Input stream LPIB did not advance");
        TEST_ASSERT(bcis_hits > 0, "Input stream BCIS interrupts did not fire");
    }

    hda_shutdown(&hda);
    test_pass(HDA_TEST_NAME);
}
