# drivers/spi_intel/rules.mk - build rules for Intel SPI Flash (Win98 + Win2000)

TARGETS  += $(DIST)/spiint98.sys
INF_SRCS += drivers/spi_intel/spiint98.inf

TARGETS2K  += $(DIST2K)/spiint2k.sys
INF_SRCS2K += drivers/spi_intel/spiint2k.inf

TARGETSXP64  += $(DISTXP64)/spiint2k.sys
INF_SRCSXP64 += drivers/spi_intel/spiint2k.inf

$(DIST)/spiint98.sys: drivers/spi_intel/spiint98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/spiint98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/spiint98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/spiint2k.sys: drivers/spi_intel/spiint98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/spiint2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/spiint2k.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/spiint2k.sys: drivers/spi_intel/spiint98.c common/win98_wdm.h $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/spiint2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/spiint2k.o $(CRT_OBJ_XP64) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
