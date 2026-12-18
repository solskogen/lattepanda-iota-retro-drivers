# drivers/mei_heci/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/mei98.sys
INF_SRCS += drivers/mei_heci/mei98.inf

$(DIST)/mei98.sys: drivers/mei_heci/mei98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/mei98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/mei98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@
