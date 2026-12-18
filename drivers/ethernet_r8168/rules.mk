# drivers/ethernet_r8168/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/r8168_98.sys
INF_SRCS += drivers/ethernet_r8168/r8168_98.inf

$(DIST)/r8168_98.sys: drivers/ethernet_r8168/r8168_98.c $(NDIS_FIX) $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/r8168_98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/r8168_98.o $(CRT_OBJ) -lndis -o $@
	$(PYTHON) tools/pe_fixup.py $@
