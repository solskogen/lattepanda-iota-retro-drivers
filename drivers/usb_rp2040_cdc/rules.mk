# drivers/usb_rp2040_cdc/rules.mk - build rules for RP2040 CDC-ACM (Win98 + Win2000)

TARGETS  += $(DIST)/rpcdc98.sys
INF_SRCS += drivers/usb_rp2040_cdc/rp2040cdc98.inf

TARGETS2K  += $(DIST2K)/rpcdc2k.sys
INF_SRCS2K += drivers/usb_rp2040_cdc/rp2040cdc2k.inf

TARGETSXP64  += $(DISTXP64)/rpcdc2k.sys
INF_SRCSXP64 += drivers/usb_rp2040_cdc/rp2040cdc2k.inf

$(DIST)/rpcdc98.sys: drivers/usb_rp2040_cdc/rp2040cdc98.c common/win98_wdm.h common/win98_usbd_helper.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/rp2040cdc98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/rp2040cdc98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/rpcdc2k.sys: drivers/usb_rp2040_cdc/rp2040cdc98.c common/win98_wdm.h common/win98_usbd_helper.h $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/rp2040cdc2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/rp2040cdc2k.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/rpcdc2k.sys: drivers/usb_rp2040_cdc/rp2040cdc98.c common/win98_wdm.h common/win98_usbd_helper.h $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/rp2040cdc2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/rp2040cdc2k.o $(CRT_OBJ_XP64) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
