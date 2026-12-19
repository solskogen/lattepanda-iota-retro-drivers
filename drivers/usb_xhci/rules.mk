# drivers/usb_xhci/rules.mk - build rules for xHCI 1.2 host controller (Win98 + Win2000)

TARGETS  += $(DIST)/xhci98.sys
INF_SRCS += drivers/usb_xhci/xhci98.inf

TARGETS2K  += $(DIST2K)/xhci2k.sys
INF_SRCS2K += drivers/usb_xhci/xhci2k.inf

TARGETSXP64  += $(DISTXP64)/xhci2k.sys
INF_SRCSXP64 += drivers/usb_xhci/xhci2k.inf

$(DIST)/xhci98.sys: drivers/usb_xhci/xhci98.c common/win98_wdm.h common/hwcore/xhci_core.h $(BUILD)/hwcore/xhci_core.o $(OSAL_W98) $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/xhci98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/xhci98.o $(BUILD)/hwcore/xhci_core.o $(OSAL_W98) $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/xhci2k.sys: drivers/usb_xhci/xhci98.c common/win98_wdm.h common/hwcore/xhci_core.h $(BUILD2K)/hwcore/xhci_core.o $(OSAL_W2K) $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/xhci2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/xhci2k.o $(BUILD2K)/hwcore/xhci_core.o $(OSAL_W2K) $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/xhci2k.sys: drivers/usb_xhci/xhci98.c common/win98_wdm.h common/hwcore/xhci_core.h $(BUILDXP64)/hwcore/xhci_core.o $(OSAL_XP64) $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/xhci2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/xhci2k.o $(BUILDXP64)/hwcore/xhci_core.o $(OSAL_XP64) $(CRT_OBJ_XP64) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
