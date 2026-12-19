# drivers/pmt_vsec/rules.mk - build rules for PMT/VSEC (Win98 + Win2000)

TARGETS  += $(DIST)/ipmt98.sys
INF_SRCS += drivers/pmt_vsec/intelpmt98.inf

TARGETS2K  += $(DIST2K)/ipmt2k.sys
INF_SRCS2K += drivers/pmt_vsec/intelpmt2k.inf

TARGETSXP64  += $(DISTXP64)/ipmt2k.sys
INF_SRCSXP64 += drivers/pmt_vsec/intelpmt2k.inf

$(DIST)/ipmt98.sys: drivers/pmt_vsec/intelpmt98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/intelpmt98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/intelpmt98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/ipmt2k.sys: drivers/pmt_vsec/intelpmt98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/intelpmt2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/intelpmt2k.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/ipmt2k.sys: drivers/pmt_vsec/intelpmt98.c common/win98_wdm.h $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/intelpmt2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/intelpmt2k.o $(CRT_OBJ_XP64) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
