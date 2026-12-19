# drivers/gpio_adl/rules.mk - build rules for GPIO (Win98 + Win2000)

TARGETS  += $(DIST)/gpio98.sys
INF_SRCS += drivers/gpio_adl/gpioadl98.inf

TARGETS2K  += $(DIST2K)/gpio2k.sys
INF_SRCS2K += drivers/gpio_adl/gpioadl2k.inf

TARGETSXP64  += $(DISTXP64)/gpio2k.sys
INF_SRCSXP64 += drivers/gpio_adl/gpioadl2k.inf

$(DIST)/gpio98.sys: drivers/gpio_adl/gpioadl98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/gpioadl98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/gpioadl98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/gpio2k.sys: drivers/gpio_adl/gpioadl98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/gpioadl2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/gpioadl2k.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/gpio2k.sys: drivers/gpio_adl/gpioadl98.c common/win98_wdm.h $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/gpioadl2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/gpioadl2k.o $(CRT_OBJ_XP64) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
