# drivers/smbus_i801/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/i801sm98.sys
INF_SRCS += drivers/smbus_i801/i801smb98.inf

$(DIST)/i801sm98.sys: drivers/smbus_i801/i801smb98.c common/win98_wdm.h common/hwcore/i801_core.h $(BUILD)/hwcore/i801_core.o $(OSAL_W98) $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/i801smb98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/i801smb98.o $(BUILD)/hwcore/i801_core.o $(OSAL_W98) $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@
