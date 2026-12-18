# drivers/pmt_vsec/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/ipmt98.sys
INF_SRCS += drivers/pmt_vsec/intelpmt98.inf

$(DIST)/ipmt98.sys: drivers/pmt_vsec/intelpmt98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/intelpmt98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/intelpmt98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@
