/*
 * test_emmc.c - Bare-metal QEMU test suite for common/hwcore/sdhci_core.c
 *
 * Exercises:
 *   1. PCI discovery of QEMU sdhci-pci (class 0x080501)
 *   2. Full eMMC init (CMD0/1/2/3/9/7/8/6)
 *   3. EXT_CSD capacity verification (6291456 sectors = 3 GiB, high-capacity >2 GiB)
 *   4. High-Speed 52 MHz + 8-bit bus width switch verification
 *   5. Single-block & multi-block ADMA2 reads against pre-filled image pattern
 *   6. Single-block & multi-block ADMA2 writes + read-back verification
 *   7. Multi-descriptor ADMA2 SG transfer across 5 non-contiguous 4KB pages
 *   8. 64 KiB (65536-byte) single-descriptor ADMA2 write + read-back
 *   9. Async ADMA2 path (sdhci_start_adma_sg + sdhci_handle_irq)
 *  10. PIO fallback path (single, multi, cross-verified with ADMA2, unaligned)
 */
#include "libk.h"
#include "sdhci_core.h"

#define EXPECTED_SECTORS    6291456u /* 3 GiB / 512 (High-Capacity sector mode) */
#define HIGH_LBA            5000000u /* > 2 GiB byte offset (tests 32-bit sector addressing) */
#define MAGIC_SECTOR_TAG    0x454D4D43u /* 'CMME' LE */

static void fill_expected_prefilled_sector(uint32_t lba, uint8_t *buf) {
    uint32_t i;
    buf[0] = (uint8_t)(MAGIC_SECTOR_TAG & 0xFFu);
    buf[1] = (uint8_t)((MAGIC_SECTOR_TAG >> 8) & 0xFFu);
    buf[2] = (uint8_t)((MAGIC_SECTOR_TAG >> 16) & 0xFFu);
    buf[3] = (uint8_t)((MAGIC_SECTOR_TAG >> 24) & 0xFFu);
    buf[4] = (uint8_t)(lba & 0xFFu);
    buf[5] = (uint8_t)((lba >> 8) & 0xFFu);
    buf[6] = (uint8_t)((lba >> 16) & 0xFFu);
    buf[7] = (uint8_t)((lba >> 24) & 0xFFu);
    for (i = 8u; i < 512u; i++) {
        buf[i] = (uint8_t)(((lba * 37u) ^ (i * 13u) ^ 0xA5u) & 0xFFu);
    }
}

static void fill_test_pattern(uint8_t *buf, uint32_t len, uint32_t seed) {
    uint32_t i;
    for (i = 0u; i < len; i++) {
        buf[i] = (uint8_t)((((i * 29u) + seed) ^ (i >> 4)) & 0xFFu);
    }
}

static void verify_prefilled_sectors(const uint8_t *buf, uint32_t start_lba, uint32_t count) {
    uint8_t expect[512];
    uint32_t s;
    for (s = 0u; s < count; s++) {
        fill_expected_prefilled_sector(start_lba + s, expect);
        TEST_ASSERT(memcmp(buf + s * 512u, expect, 512u) == 0,
                    "prefilled pattern mismatch at LBA %u (first bytes %02x %02x %02x %02x)",
                    start_lba + s, buf[s*512u], buf[s*512u+1], buf[s*512u+2], buf[s*512u+3]);
    }
}

static int run_async_adma_poll(sdhci_host_t *h, int is_write, uint32_t lba,
                               uint16_t blocks, const sdhci_sg_entry_t *sg,
                               uint32_t sg_count)
{
    int rc = sdhci_start_adma_sg(h, is_write, lba, blocks, sg, sg_count);
    uint32_t loops = 500000u;
    int completed = 0;
    int status = SDHCI_ERR_TIMEOUT;

    if (rc != SDHCI_OK) {
        return rc;
    }

    while (loops-- > 0u) {
        if (sdhci_handle_irq(h, &completed, &status) && completed) {
            return status;
        }
        udelay(5u);
    }
    sdhci_abort_async(h);
    return SDHCI_ERR_TIMEOUT;
}

void test_main(void) {
    pci_dev_t dev;
    sdhci_host_t host;
    uint8_t *buf_a;
    uint8_t *buf_b;
    int rc;

    /* 1. Discover QEMU sdhci-pci controller (PCI class 08:05:01 = SDHCI w/ DMA) */
    rc = pci_find(0xFFFFu, 0xFFFFu, 0x080501u, 0, &dev);
    TEST_ASSERT(rc == 0, "sdhci-pci controller not found on PCI bus");
    kprintf("emmc: found PCI %04x:%04x at %02x:%02x.%x BAR0=0x%llx\n",
            dev.vendor, dev.device, dev.bus, dev.dev, dev.fn, dev.bar[0]);
    TEST_ASSERT(dev.bar[0] != 0u && !dev.bar_is_io[0], "invalid sdhci BAR0");

    /* 2. Initialize SDHCI + eMMC card */
    sdhci_host_setup(&host, (volatile void *)(uintptr_t)dev.bar[0], 0u);
    rc = sdhci_init(&host);
    TEST_ASSERT(rc == SDHCI_OK, "sdhci_init failed: rc=%d int=0x%08x", rc, host.last_int_status);
    TEST_ASSERT(host.card_ready == 1u, "card_ready not set");
    TEST_ASSERT(host.use_adma2 == 1u, "ADMA2 not enabled");

    /* 3. Verify EXT_CSD capacity, bus width, and high speed */
    kprintf("emmc: sectors=%u bus_width=%u hs=%u clk=%uHz hi_cap=%u ocr=0x%08x\n",
            host.sector_count, host.bus_width, host.high_speed,
            host.cur_clk_hz, host.high_capacity, host.ocr);
    TEST_ASSERT(host.high_capacity == 1u,
                "expected High-Capacity sector mode for 3 GiB eMMC, ocr=0x%08x", host.ocr);
    TEST_ASSERT(host.sector_count == EXPECTED_SECTORS,
                "sector_count mismatch: got %u expected %u",
                host.sector_count, EXPECTED_SECTORS);
    TEST_ASSERT(host.bus_width == 8u,
                "expected 8-bit bus width, got %u", host.bus_width);
    TEST_ASSERT(host.high_speed == 1u && host.cur_clk_hz > 25000000u,
                "expected High Speed >25MHz, got hs=%u clk=%u",
                host.high_speed, host.cur_clk_hz);
    kprintf("emmc: [OK] init, High-Capacity sector mode, EXT_CSD capacity (%u), 8-bit bus, HS %u Hz\n",
            host.sector_count, host.cur_clk_hz);

    buf_a = (uint8_t *)dma_alloc(65536u + 4096u, 4096u);
    buf_b = (uint8_t *)dma_alloc(65536u + 4096u, 4096u);
    TEST_ASSERT(buf_a != NULL && buf_b != NULL, "dma_alloc failed");

    /* 4. Single-block ADMA2 reads of pre-filled pattern */
    memset(buf_a, 0xCC, 512u);
    rc = sdhci_rw_adma(&host, 0, 0u, 1u, buf_a);
    TEST_ASSERT(rc == SDHCI_OK, "single-block ADMA2 read LBA 0 failed: %d", rc);
    verify_prefilled_sectors(buf_a, 0u, 1u);

    memset(buf_a, 0xCC, 512u);
    rc = sdhci_rw_adma(&host, 0, 127u, 1u, buf_a);
    TEST_ASSERT(rc == SDHCI_OK, "single-block ADMA2 read LBA 127 failed: %d", rc);
    verify_prefilled_sectors(buf_a, 127u, 1u);
    kprintf("emmc: [OK] single-block ADMA2 reads\n");

    /* 5. Multi-block ADMA2 read of pre-filled pattern (16 sectors low + 8 sectors > 2 GiB) */
    memset(buf_a, 0xCC, 16u * 512u);
    rc = sdhci_rw_adma(&host, 0, 10u, 16u, buf_a);
    TEST_ASSERT(rc == SDHCI_OK, "multi-block ADMA2 read failed: %d", rc);
    verify_prefilled_sectors(buf_a, 10u, 16u);

    memset(buf_a, 0xCC, 8u * 512u);
    rc = sdhci_rw_adma(&host, 0, HIGH_LBA, 8u, buf_a);
    TEST_ASSERT(rc == SDHCI_OK, "high-LBA (>2GiB) ADMA2 read failed: %d", rc);
    verify_prefilled_sectors(buf_a, HIGH_LBA, 8u);
    kprintf("emmc: [OK] multi-block ADMA2 reads (low LBA + >2GiB LBA %u)\n", HIGH_LBA);

    /* 6. Single-block and multi-block ADMA2 write + read-back */
    fill_test_pattern(buf_a, 512u, 0x11u);
    rc = sdhci_rw_adma(&host, 1, 300u, 1u, buf_a);
    TEST_ASSERT(rc == SDHCI_OK, "single-block ADMA2 write failed: %d", rc);
    memset(buf_b, 0x55, 512u);
    rc = sdhci_rw_adma(&host, 0, 300u, 1u, buf_b);
    TEST_ASSERT(rc == SDHCI_OK, "single-block ADMA2 read-back failed: %d", rc);
    TEST_ASSERT(memcmp(buf_a, buf_b, 512u) == 0, "single-block ADMA2 data mismatch");

    /* Verify adjacent sectors 299 and 301 remain zero */
    rc = sdhci_rw_adma(&host, 0, 299u, 1u, buf_b);
    TEST_ASSERT(rc == SDHCI_OK && buf_b[0] == 0u && buf_b[511] == 0u,
                "adjacent sector 299 clobbered");
    rc = sdhci_rw_adma(&host, 0, 301u, 1u, buf_b);
    TEST_ASSERT(rc == SDHCI_OK && buf_b[0] == 0u && buf_b[511] == 0u,
                "adjacent sector 301 clobbered");

    fill_test_pattern(buf_a, 32u * 512u, 0x42u);
    rc = sdhci_rw_adma(&host, 1, 400u, 32u, buf_a);
    TEST_ASSERT(rc == SDHCI_OK, "multi-block ADMA2 write failed: %d", rc);
    memset(buf_b, 0xEE, 32u * 512u);
    rc = sdhci_rw_adma(&host, 0, 400u, 32u, buf_b);
    TEST_ASSERT(rc == SDHCI_OK, "multi-block ADMA2 read-back failed: %d", rc);
    TEST_ASSERT(memcmp(buf_a, buf_b, 32u * 512u) == 0, "multi-block ADMA2 data mismatch");
    kprintf("emmc: [OK] single & multi-block ADMA2 write + read-back\n");

    /* 7. Multi-descriptor ADMA2 scatter/gather across 5 non-contiguous 4KB pages
     *    Layout: 10 pages allocated; even pages [0,2,4,6,8] are active SG pages,
     *    odd pages [1,3,5,7,9] are guard pages filled with 0xFE to detect overrun. */
    {
        uint8_t *tx_arena = (uint8_t *)dma_alloc(10u * 4096u, 4096u);
        uint8_t *rx_arena = (uint8_t *)dma_alloc(10u * 4096u, 4096u);
        sdhci_sg_entry_t tx_sg[5];
        sdhci_sg_entry_t rx_sg[5];
        uint32_t p;

        TEST_ASSERT(tx_arena != NULL && rx_arena != NULL, "SG arena alloc failed");
        memset(tx_arena, 0xFE, 10u * 4096u);
        memset(rx_arena, 0xFE, 10u * 4096u);

        for (p = 0u; p < 5u; p++) {
            uint8_t *tp = tx_arena + (p * 2u) * 4096u;
            uint8_t *rp = rx_arena + (p * 2u) * 4096u;
            fill_test_pattern(tp, 4096u, 0x70u + p * 17u);
            memset(rp, 0xAA, 4096u);
            tx_sg[p].phys_addr = (uint32_t)(uintptr_t)tp;
            tx_sg[p].len = 4096u;
            rx_sg[p].phys_addr = (uint32_t)(uintptr_t)rp;
            rx_sg[p].len = 4096u;
        }

        /* 5 * 4KB = 20KB = 40 sectors */
        rc = sdhci_rw_adma_sg(&host, 1, 600u, 40u, tx_sg, 5u);
        TEST_ASSERT(rc == SDHCI_OK, "multi-descriptor ADMA2 SG write failed: %d", rc);

        rc = sdhci_rw_adma_sg(&host, 0, 600u, 40u, rx_sg, 5u);
        TEST_ASSERT(rc == SDHCI_OK, "multi-descriptor ADMA2 SG read failed: %d", rc);

        for (p = 0u; p < 5u; p++) {
            uint8_t *tp = tx_arena + (p * 2u) * 4096u;
            uint8_t *rp = rx_arena + (p * 2u) * 4096u;
            uint8_t *guard = rx_arena + (p * 2u + 1u) * 4096u;
            uint32_t k;
            TEST_ASSERT(memcmp(tp, rp, 4096u) == 0,
                        "SG page %u data mismatch", p);
            for (k = 0u; k < 4096u; k++) {
                TEST_ASSERT(guard[k] == 0xFEu,
                            "SG guard page %u corrupted at offset %u", p, k);
            }
        }
        kprintf("emmc: [OK] multi-descriptor ADMA2 SG across 5 non-contiguous 4KB pages\n");
    }

    /* 8. Full 64 KiB (65536-byte) single-descriptor ADMA2 transfer (len=0 encoding) */
    {
        sdhci_sg_entry_t sg64;
        fill_test_pattern(buf_a, 65536u, 0x99u);
        sg64.phys_addr = (uint32_t)(uintptr_t)buf_a;
        sg64.len = 65536u;
        rc = sdhci_rw_adma_sg(&host, 1, 800u, 128u, &sg64, 1u);
        TEST_ASSERT(rc == SDHCI_OK, "64KB single-desc ADMA2 write failed: %d", rc);

        memset(buf_b, 0x33, 65536u);
        sg64.phys_addr = (uint32_t)(uintptr_t)buf_b;
        sg64.len = 65536u;
        rc = sdhci_rw_adma_sg(&host, 0, 800u, 128u, &sg64, 1u);
        TEST_ASSERT(rc == SDHCI_OK, "64KB single-desc ADMA2 read failed: %d", rc);
        TEST_ASSERT(memcmp(buf_a, buf_b, 65536u) == 0, "64KB ADMA2 data mismatch");
        kprintf("emmc: [OK] 64 KiB single-descriptor ADMA2 write + read-back\n");
    }

    /* 9. Async ADMA2 path (sdhci_start_adma_sg + sdhci_handle_irq) */
    {
        sdhci_sg_entry_t sg_async[2];
        fill_test_pattern(buf_a, 8192u, 0xC3u);
        sg_async[0].phys_addr = (uint32_t)(uintptr_t)buf_a;
        sg_async[0].len = 4096u;
        sg_async[1].phys_addr = (uint32_t)(uintptr_t)(buf_a + 4096u);
        sg_async[1].len = 4096u;

        rc = run_async_adma_poll(&host, 1, 950u, 16u, sg_async, 2u);
        TEST_ASSERT(rc == SDHCI_OK, "async ADMA2 write failed: %d", rc);

        memset(buf_b, 0x77, 8192u);
        sg_async[0].phys_addr = (uint32_t)(uintptr_t)buf_b;
        sg_async[0].len = 4096u;
        sg_async[1].phys_addr = (uint32_t)(uintptr_t)(buf_b + 4096u);
        sg_async[1].len = 4096u;

        rc = run_async_adma_poll(&host, 0, 950u, 16u, sg_async, 2u);
        TEST_ASSERT(rc == SDHCI_OK, "async ADMA2 read failed: %d", rc);
        TEST_ASSERT(memcmp(buf_a, buf_b, 8192u) == 0, "async ADMA2 data mismatch");
        kprintf("emmc: [OK] async ADMA2 start + handle_irq write & read-back\n");
    }

    /* 10. PIO fallback path (single, multi, cross-verified with ADMA2, unaligned) */
    memset(buf_a, 0xCC, 512u);
    rc = sdhci_rw_pio(&host, 0, 3u, 1u, buf_a);
    TEST_ASSERT(rc == SDHCI_OK, "single-block PIO read failed: %d", rc);
    verify_prefilled_sectors(buf_a, 3u, 1u);

    memset(buf_a, 0xCC, 8u * 512u);
    rc = sdhci_rw_pio(&host, 0, 20u, 8u, buf_a);
    TEST_ASSERT(rc == SDHCI_OK, "multi-block PIO read failed: %d", rc);
    verify_prefilled_sectors(buf_a, 20u, 8u);

    /* PIO write -> ADMA2 read-back */
    fill_test_pattern(buf_a, 6u * 512u, 0xD5u);
    rc = sdhci_rw_pio(&host, 1, 1000u, 6u, buf_a);
    TEST_ASSERT(rc == SDHCI_OK, "multi-block PIO write failed: %d", rc);
    memset(buf_b, 0x11, 6u * 512u);
    rc = sdhci_rw_adma(&host, 0, 1000u, 6u, buf_b);
    TEST_ASSERT(rc == SDHCI_OK, "ADMA2 read-back after PIO write failed: %d", rc);
    TEST_ASSERT(memcmp(buf_a, buf_b, 6u * 512u) == 0, "PIO-write / ADMA2-read mismatch");

    /* Unaligned buffer (+1 byte offset) PIO write + PIO read-back */
    fill_test_pattern(buf_a + 1u, 3u * 512u, 0x5Au);
    rc = sdhci_rw_pio(&host, 1, 1050u, 3u, buf_a + 1u);
    TEST_ASSERT(rc == SDHCI_OK, "unaligned PIO write failed: %d", rc);
    memset(buf_b + 3u, 0x22, 3u * 512u);
    rc = sdhci_rw_pio(&host, 0, 1050u, 3u, buf_b + 3u);
    TEST_ASSERT(rc == SDHCI_OK, "unaligned PIO read failed: %d", rc);
    TEST_ASSERT(memcmp(buf_a + 1u, buf_b + 3u, 3u * 512u) == 0, "unaligned PIO mismatch");
    kprintf("emmc: [OK] PIO fallback path (single, multi, cross-ADMA2, unaligned)\n");

    /* 11. Out-of-bounds LBA rejected cleanly */
    rc = sdhci_rw_adma(&host, 0, EXPECTED_SECTORS, 1u, buf_a);
    TEST_ASSERT(rc == SDHCI_ERR_PARAM, "expected SDHCI_ERR_PARAM for OOB LBA, got %d", rc);

    /* 12. Verify SDHCI_QUIRK_INTEL_EMMC re-init path (power cycle + SDR25 + HS400_ES clear) */
    sdhci_shutdown(&host);
    sdhci_host_setup(&host, (volatile void *)(uintptr_t)dev.bar[0], SDHCI_QUIRK_INTEL_EMMC);
    rc = sdhci_init(&host);
    TEST_ASSERT(rc == SDHCI_OK && host.sector_count == EXPECTED_SECTORS &&
                host.bus_width == 8u && host.high_speed == 1u,
                "Intel quirk re-init failed: rc=%d", rc);
    memset(buf_a, 0xCC, 512u);
    rc = sdhci_rw_adma(&host, 0, HIGH_LBA, 1u, buf_a);
    TEST_ASSERT(rc == SDHCI_OK, "post-reinit ADMA2 read failed: %d", rc);
    verify_prefilled_sectors(buf_a, HIGH_LBA, 1u);
    kprintf("emmc: [OK] Intel quirk re-init + high-LBA read\n");

    sdhci_shutdown(&host);
    test_pass("emmc");
}
