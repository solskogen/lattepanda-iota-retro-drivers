/*
 * test_i801.c - Bare-metal QEMU test of common/hwcore/i801_core.c against
 * Q35 ICH9 SMBus with QEMU i2c-ddc (0x50) EDID EEPROM and i2c-echo (0x52).
 */
#include "libk.h"
#include "i801_core.h"

void test_main(void) {
    pci_dev_t pdev;
    uint16_t io_base;
    uint8_t hostc;
    i801_dev_t dev;
    uint16_t val = 0;
    uint8_t edid[128];
    static const uint8_t edid_hdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    uint32_t sum = 0;
    int rc, i;

    kprintf("i801: searching for Q35 ICH9 SMBus (8086:2930)...\n");
    rc = pci_find(0x8086u, 0x2930u, 0xFFFFFFFFu, 0, &pdev);
    TEST_ASSERT(rc == 0, "ICH9 SMBus PCI device not found");
    TEST_ASSERT(pdev.bar_is_io[4] && pdev.bar[4] != 0, "ICH9 SMBus BAR4 I/O base missing");

    io_base = (uint16_t)pdev.bar[4];
    hostc = pci_read8(pdev.bus, pdev.dev, pdev.fn, I801_SMBHSTCFG);
    if (!(hostc & I801_SMBHSTCFG_HST_EN)) {
        pci_write8(pdev.bus, pdev.dev, pdev.fn, I801_SMBHSTCFG,
                   (uint8_t)(hostc | I801_SMBHSTCFG_HST_EN));
    }
    kprintf("i801: found at %02x:%02x.%u io_base=0x%04x hostc=0x%02x\n",
            pdev.bus, pdev.dev, pdev.fn, io_base,
            pci_read8(pdev.bus, pdev.dev, pdev.fn, I801_SMBHSTCFG));

    rc = i801_init(&dev, io_base);
    TEST_ASSERT(rc == I801_OK, "i801_init failed (%d)", rc);

    /* 1) Read VESA EDID 1.4 EEPROM via i2c-ddc at 0x50 using ByteData and WordData */
    for (i = 0; i < 128; i++) {
        val = 0;
        rc = i801_xfer(&dev, 0x50u, 1u, (uint8_t)i, I801_PROTO_BYTE_DATA, &val);
        TEST_ASSERT(rc == I801_OK, "EDID BYTE_DATA read[%d] failed (%d)", i, rc);
        edid[i] = (uint8_t)(val & 0xFFu);
        sum += edid[i];
    }
    kprintf("i801: EDID hdr=%02x %02x %02x %02x %02x %02x %02x %02x ver=%u.%u sum=0x%02x\n",
            edid[0], edid[1], edid[2], edid[3], edid[4], edid[5], edid[6], edid[7],
            edid[0x12], edid[0x13], (unsigned)(sum & 0xFFu));
    for (i = 0; i < 8; i++) {
        TEST_ASSERT(edid[i] == edid_hdr[i], "EDID hdr[%d] mismatch: 0x%02x", i, edid[i]);
    }
    TEST_ASSERT(edid[0x12] == 1u, "EDID version mismatch: %u", edid[0x12]);
    TEST_ASSERT((sum & 0xFFu) == 0u, "EDID checksum mismatch: 0x%02x", (unsigned)(sum & 0xFFu));

    /* WordData verification at offset 0x00 (0xFF00) and 0x06 (0x00FF) */
    val = 0;
    rc = i801_xfer(&dev, 0x50u, 1u, 0x00u, I801_PROTO_WORD_DATA, &val);
    TEST_ASSERT(rc == I801_OK && val == 0xFF00u,
                "EDID WORD_DATA@0x00 mismatch: rc=%d val=0x%04x", rc, val);

    val = 0;
    rc = i801_xfer(&dev, 0x50u, 1u, 0x06u, I801_PROTO_WORD_DATA, &val);
    TEST_ASSERT(rc == I801_OK && val == 0x00FFu,
                "EDID WORD_DATA@0x06 mismatch: rc=%d val=0x%04x", rc, val);

    /* 2) Verify i2c-echo at 0x52 (SMBus Byte write/readback & ByteData/WordData write) */
    val = 0xA5u;
    rc = i801_xfer(&dev, 0x52u, 0u, 0x00u, I801_PROTO_BYTE, &val);
    TEST_ASSERT(rc == I801_OK, "i2c-echo BYTE write failed (%d)", rc);

    val = 0;
    rc = i801_xfer(&dev, 0x52u, 1u, 0x00u, I801_PROTO_BYTE, &val);
    kprintf("i801: i2c-echo BYTE read -> rc=%d val=0x%02x\n", rc, val);
    TEST_ASSERT(rc == I801_OK && (val & 0xFFu) == 0xA5u,
                "i2c-echo BYTE echo mismatch: rc=%d val=0x%02x", rc, val);

    val = 0x5Au;
    rc = i801_xfer(&dev, 0x52u, 0u, 0x42u, I801_PROTO_BYTE_DATA, &val);
    TEST_ASSERT(rc == I801_OK, "i2c-echo BYTE_DATA write failed (%d)", rc);

    val = 0xBEEFu;
    rc = i801_xfer(&dev, 0x52u, 0u, 0x22u, I801_PROTO_WORD_DATA, &val);
    TEST_ASSERT(rc == I801_OK, "i2c-echo WORD_DATA write failed (%d)", rc);

    /* 3) Absent SMBus target at 0x33 must fail with I801_ERR_DEV and leave controller idle */
    val = 0;
    rc = i801_xfer(&dev, 0x33u, 1u, 0x00u, I801_PROTO_BYTE_DATA, &val);
    kprintf("i801: probe absent 0x33 -> rc=%d val=0x%04x sts=0x%02x\n",
            rc, val, osal_in8((uint16_t)(io_base + I801_SMBHSTSTS)));
    TEST_ASSERT(rc == I801_ERR_DEV, "absent 0x33 expected I801_ERR_DEV, got %d", rc);
    TEST_ASSERT(!(osal_in8((uint16_t)(io_base + I801_SMBHSTSTS)) & I801_STS_HOST_BUSY),
                "HOST_BUSY stuck after xfer");

    test_pass("i801");
}
