# drivers/i2c_lpss/rules.mk - build rules for LPSS I2C (Win98 + Win2000)

TARGETS  += $(DIST)/i2cdw98.sys
INF_SRCS += drivers/i2c_lpss/i2cdw98.inf

TARGETS2K  += $(DIST2K)/i2cdw2k.sys
INF_SRCS2K += drivers/i2c_lpss/i2cdw2k.inf

TARGETSXP64  += $(DISTXP64)/i2cdw2k.sys
INF_SRCSXP64 += drivers/i2c_lpss/i2cdw2k.inf

$(DIST)/i2cdw98.sys: drivers/i2c_lpss/i2cdw98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/i2cdw98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/i2cdw98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/i2cdw2k.sys: drivers/i2c_lpss/i2cdw98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/i2cdw2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/i2cdw2k.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/i2cdw2k.sys: drivers/i2c_lpss/i2cdw98.c common/win98_wdm.h $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/i2cdw2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/i2cdw2k.o $(CRT_OBJ_XP64) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
