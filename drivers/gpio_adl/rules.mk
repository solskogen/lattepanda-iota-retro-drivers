# drivers/gpio_adl/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/gpio98.sys
INF_SRCS += drivers/gpio_adl/gpioadl98.inf

$(DIST)/gpio98.sys: drivers/gpio_adl/gpioadl98.c common/win98_wdm.h $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/gpioadl98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/gpioadl98.o $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@
