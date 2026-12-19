# drivers/ethernet_r8168/rules.mk - build rules for RTL8168h GbE (Win98 + Win2000)

TARGETS  += $(DIST)/r8168_98.sys
INF_SRCS += drivers/ethernet_r8168/r8168_98.inf

TARGETS2K  += $(DIST2K)/r8168_2k.sys
INF_SRCS2K += drivers/ethernet_r8168/r8168_2k.inf

TARGETSXP64  += $(DISTXP64)/r8168_2k.sys
INF_SRCSXP64 += drivers/ethernet_r8168/r8168_2k.inf

$(DIST)/r8168_98.sys: drivers/ethernet_r8168/r8168_98.c $(NDIS_FIX) $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/r8168_98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/r8168_98.o $(CRT_OBJ) -lndis -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/r8168_2k.sys: drivers/ethernet_r8168/r8168_98.c $(NDIS_FIX) $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/r8168_2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/r8168_2k.o $(CRT_OBJ) -lndis -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/r8168_2k.sys: drivers/ethernet_r8168/r8168_98.c $(NDIS_FIX_XP64) $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/r8168_2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/r8168_2k.o $(CRT_OBJ_XP64) -lndis -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
