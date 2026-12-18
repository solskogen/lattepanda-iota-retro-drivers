# drivers/i2c_lpss/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/i2cdw98.sys
INF_SRCS += drivers/i2c_lpss/i2cdw98.inf

$(DIST)/i2cdw98.sys: drivers/i2c_lpss/i2cdw98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/i2cdw98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/i2cdw98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@
