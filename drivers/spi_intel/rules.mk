# drivers/spi_intel/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/spiint98.sys
INF_SRCS += drivers/spi_intel/spiint98.inf

$(DIST)/spiint98.sys: drivers/spi_intel/spiint98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/spiint98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/spiint98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@
