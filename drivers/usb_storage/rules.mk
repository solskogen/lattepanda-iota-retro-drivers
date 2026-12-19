# drivers/usb_storage/rules.mk - build rules for USB Mass Storage (usbsto98.sys + usbmsc98.pdr)

TARGETS  += $(DIST)/usbsto98.sys $(DIST)/usbmsc98.pdr
INF_SRCS += drivers/usb_storage/lpiota_usb_periph.inf drivers/usb_storage/usbstor98.inf
TARGETS2K  += $(DIST2K)/usbsto2k.sys
INF_SRCS2K += drivers/usb_storage/lpiota_usb_periph2k.inf drivers/usb_storage/usbsto2k.inf
TARGETSXP64  += $(DISTXP64)/usbsto2k.sys
INF_SRCSXP64 += drivers/usb_storage/lpiota_usb_periph2k.inf drivers/usb_storage/usbsto2k.inf

$(DIST2K)/usbsto2k.sys: drivers/usb_storage/usbstor2k.c \
                        common/win98_wdm.h \
                        common/win98_usbd_helper.h \
                        common/hwcore/usb_bot.h \
                        $(BUILD2K)/hwcore/usb_bot.o \
                        $(OSAL_W2K) \
                        $(CRT_OBJ) \
                        tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/usbstor2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/usbstor2k.o $(BUILD2K)/hwcore/usb_bot.o $(OSAL_W2K) $(CRT_OBJ) \
	      -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/usbsto2k.sys: drivers/usb_storage/usbstor2k.c \
                          common/win98_wdm.h \
                          common/win98_usbd_helper.h \
                          common/hwcore/usb_bot.h \
                          $(BUILDXP64)/hwcore/usb_bot.o \
                          $(OSAL_XP64) \
                          $(CRT_OBJ_XP64) \
                          tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/usbstor2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/usbstor2k.o $(BUILDXP64)/hwcore/usb_bot.o $(OSAL_XP64) $(CRT_OBJ_XP64) \
	        -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@

$(DIST)/usbsto98.sys: drivers/usb_storage/usbstor98.c \
                       drivers/usb_storage/usbmsc_bridge.h \
                       common/win98_wdm.h \
                       common/win98_usbd_helper.h \
                       common/hwcore/usb_bot.h \
                       $(BUILD)/hwcore/usb_bot.o \
                       $(OSAL_W98) \
                       $(CRT_OBJ) \
                       tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/usbstor98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/usbstor98.o $(BUILD)/hwcore/usb_bot.o $(OSAL_W98) $(CRT_OBJ) \
	      -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST)/usbmsc98.pdr: drivers/usb_storage/usbmsc98.c \
                      drivers/usb_storage/usbmsc98_entry.asm \
                      drivers/usb_storage/win98_ios.h \
                      drivers/usb_storage/usbmsc_bridge.h \
                      drivers/usb_storage/fix_le_pdr.py | dirs
	@mkdir -p $(BUILD)/usbmsc98
	$(WATCOM_BIN)/wasm -zq -3p -mf -fo=$(BUILD)/usbmsc98/usbmsc98_entry.obj drivers/usb_storage/usbmsc98_entry.asm
	$(WATCOM_BIN)/wcc386 -zq -wx -s -zls -mf -4s -ecc -oi -os -I$(WATCOM)/h \
	      -fo=$(BUILD)/usbmsc98/usbmsc98.obj drivers/usb_storage/usbmsc98.c
	$(WATCOM_BIN)/wlink format windows vxd dynamic option quiet option nodefaultlibs \
	      option map=$(BUILD)/usbmsc98/usbmsc98.map \
	      name $@ \
	      file $(BUILD)/usbmsc98/usbmsc98_entry.obj \
	      file $(BUILD)/usbmsc98/usbmsc98.obj \
	      segment '_TEXT' PRELOAD NONDISCARDABLE \
	      segment '_DATA' PRELOAD NONDISCARDABLE \
	      segment 'CONST' PRELOAD NONDISCARDABLE \
	      segment 'CONST2' PRELOAD NONDISCARDABLE \
	      segment '_BSS' PRELOAD NONDISCARDABLE \
	      export _USBMSC98_DDB.1
	$(PYTHON) drivers/usb_storage/fix_le_pdr.py $@
