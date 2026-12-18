# drivers/usb_xhci/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/xhci98.sys
INF_SRCS += drivers/usb_xhci/xhci98.inf

$(DIST)/xhci98.sys: drivers/usb_xhci/xhci98.c common/win98_wdm.h common/hwcore/xhci_core.h $(BUILD)/hwcore/xhci_core.o $(OSAL_W98) $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/xhci98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/xhci98.o $(BUILD)/hwcore/xhci_core.o $(OSAL_W98) $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@
