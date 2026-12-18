# drivers/usb_rp2040_cdc/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/rpcdc98.sys
INF_SRCS += drivers/usb_rp2040_cdc/rp2040cdc98.inf

$(DIST)/rpcdc98.sys: drivers/usb_rp2040_cdc/rp2040cdc98.c common/win98_wdm.h common/win98_usbd_helper.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/rp2040cdc98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/rp2040cdc98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@
