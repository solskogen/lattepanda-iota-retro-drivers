# tests/qemu/emmc.mk - QEMU bare-metal SDHCI + eMMC test configuration
#
# Creates a sparse 3 GiB (6291456-sector) raw eMMC image under build/emmc_test.img
# with a known deterministic pattern in sectors 0..255 (and at LBA 5000000 > 2 GiB),
# attached with snapshot=on so repeated test runs are completely idempotent.
# Using > 2 GiB exercises High-Capacity sector-addressed eMMC mode (OCR bit 30),
# matching the real 116.5 GB ADL-N eMMC.

TEST_emmc_SRCS := ../../common/hwcore/sdhci_core.c
TEST_emmc_QEMU := -drive id=emmc0,if=none,format=raw,file=build/emmc_test.img,snapshot=on \
                  -device sdhci-pci,sd-spec-version=3,capareg=0x057cc8b4 \
                  -device emmc,drive=emmc0

build/emmc_test.img:
	@mkdir -p build
	@python3 -c 'import struct, sys; mk=lambda s: struct.pack("<II",0x454D4D43,s)+bytes((((s*37)^(i*13)^0xA5)&0xFF) for i in range(8,512)); f=open(sys.argv[1],"wb"); f.truncate(3*1024*1024*1024); f.seek(0); [f.write(mk(s)) for s in range(256)]; f.seek(5000000*512); [f.write(mk(5000000+s)) for s in range(8)]; f.close()' $@

run-emmc: build/emmc_test.img
