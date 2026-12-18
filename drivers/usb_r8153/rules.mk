# drivers/usb_r8153/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/r8153_98.sys
INF_SRCS += drivers/usb_r8153/r8153_98.inf

$(DIST)/r8153_98.sys: drivers/usb_r8153/r8153_98.c common/win98_usbd_helper.h $(NDIS_FIX) $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/r8153_98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/r8153_98.o $(CRT_OBJ) -lndis -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@
