# drivers/emmc_sdhci/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/emmc98.mpd
INF_SRCS += drivers/emmc_sdhci/emmc98.inf

$(BUILD)/emmc98.o: drivers/emmc_sdhci/emmc98.c common/hwcore/sdhci_core.h common/hwcore/osal.h | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $@

$(BUILD)/emmc_osal.o: drivers/emmc_sdhci/osal_scsiport.c common/hwcore/osal.h | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $@

$(DIST)/emmc98.mpd: $(BUILD)/emmc98.o $(BUILD)/emmc_osal.o $(BUILD)/hwcore/sdhci_core.o $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(LDFLAGS_SYS) $(BUILD)/emmc98.o $(BUILD)/emmc_osal.o $(BUILD)/hwcore/sdhci_core.o $(CRT_OBJ) -lscsiport -o $@
	$(PYTHON) tools/pe_fixup.py $@
