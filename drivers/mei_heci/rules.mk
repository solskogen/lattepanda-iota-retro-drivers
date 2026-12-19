# drivers/mei_heci/rules.mk - build rules for MEI/HECI (Win98 + Win2000)

TARGETS  += $(DIST)/mei98.sys
INF_SRCS += drivers/mei_heci/mei98.inf

TARGETS2K  += $(DIST2K)/mei2k.sys
INF_SRCS2K += drivers/mei_heci/mei2k.inf

TARGETSXP64  += $(DISTXP64)/mei2k.sys
INF_SRCSXP64 += drivers/mei_heci/mei2k.inf

$(DIST)/mei98.sys: drivers/mei_heci/mei98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/mei98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/mei98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/mei2k.sys: drivers/mei_heci/mei98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/mei2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/mei2k.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/mei2k.sys: drivers/mei_heci/mei98.c common/win98_wdm.h $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/mei2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/mei2k.o $(CRT_OBJ_XP64) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
