# drivers/emmc_sdhci/rules.mk - build rules for eMMC SDHCI (Win98 + Win2000)

TARGETS  += $(DIST)/emmc98.mpd
INF_SRCS += drivers/emmc_sdhci/emmc98.inf

TARGETS2K  += $(DIST2K)/emmc2k.sys
INF_SRCS2K += drivers/emmc_sdhci/emmc2k.inf

$(BUILD)/emmc98.o: drivers/emmc_sdhci/emmc98.c common/hwcore/sdhci_core.h common/hwcore/osal.h | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $@

$(BUILD)/emmc_osal.o: drivers/emmc_sdhci/osal_scsiport.c common/hwcore/osal.h | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $@

$(DIST)/emmc98.mpd: $(BUILD)/emmc98.o $(BUILD)/emmc_osal.o $(BUILD)/hwcore/sdhci_core.o $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(LDFLAGS_SYS) $(BUILD)/emmc98.o $(BUILD)/emmc_osal.o $(BUILD)/hwcore/sdhci_core.o $(CRT_OBJ) -lscsiport -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(BUILD2K)/emmc2k.o: drivers/emmc_sdhci/emmc98.c common/hwcore/sdhci_core.h common/hwcore/osal.h | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $@

$(BUILD2K)/emmc_osal.o: drivers/emmc_sdhci/osal_scsiport.c common/hwcore/osal.h | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $@

$(DIST2K)/emmc2k.sys: $(BUILD2K)/emmc2k.o $(BUILD2K)/emmc_osal.o $(BUILD2K)/hwcore/sdhci_core.o $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/emmc2k.o $(BUILD2K)/emmc_osal.o $(BUILD2K)/hwcore/sdhci_core.o $(CRT_OBJ) -lscsiport -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@
