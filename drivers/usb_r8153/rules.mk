# drivers/usb_r8153/rules.mk - build rules for RTL8153 USB GbE (Win98 + Win2000)

TARGETS  += $(DIST)/r8153_98.sys
INF_SRCS += drivers/usb_r8153/r8153_98.inf

TARGETS2K  += $(DIST2K)/r8153_2k.sys
INF_SRCS2K += drivers/usb_r8153/r8153_2k.inf

TARGETSXP64  += $(DISTXP64)/r8153_2k.sys
INF_SRCSXP64 += drivers/usb_r8153/r8153_2k.inf

$(DIST)/r8153_98.sys: drivers/usb_r8153/r8153_98.c common/win98_usbd_helper.h $(NDIS_FIX) $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/r8153_98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/r8153_98.o $(CRT_OBJ) -lndis -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/r8153_2k.sys: drivers/usb_r8153/r8153_98.c common/win98_usbd_helper.h $(NDIS_FIX) $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/r8153_2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/r8153_2k.o $(CRT_OBJ) -lndis -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/r8153_2k.sys: drivers/usb_r8153/r8153_98.c common/win98_usbd_helper.h $(NDIS_FIX_XP64) $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/r8153_2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/r8153_2k.o $(CRT_OBJ_XP64) -lndis -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
