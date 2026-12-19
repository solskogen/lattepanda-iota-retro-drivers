# drivers/smbus_i801/rules.mk - build rules for i801 SMBus (Win98 + Win2000)

TARGETS  += $(DIST)/i801sm98.sys
INF_SRCS += drivers/smbus_i801/i801smb98.inf

TARGETS2K  += $(DIST2K)/i801sm2k.sys
INF_SRCS2K += drivers/smbus_i801/i801smb2k.inf

TARGETSXP64  += $(DISTXP64)/i801sm2k.sys
INF_SRCSXP64 += drivers/smbus_i801/i801smb2k.inf

$(DIST)/i801sm98.sys: drivers/smbus_i801/i801smb98.c common/win98_wdm.h common/hwcore/i801_core.h $(BUILD)/hwcore/i801_core.o $(OSAL_W98) $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/i801smb98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/i801smb98.o $(BUILD)/hwcore/i801_core.o $(OSAL_W98) $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/i801sm2k.sys: drivers/smbus_i801/i801smb98.c common/win98_wdm.h common/hwcore/i801_core.h $(BUILD2K)/hwcore/i801_core.o $(OSAL_W2K) $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/i801smb2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/i801smb2k.o $(BUILD2K)/hwcore/i801_core.o $(OSAL_W2K) $(CRT_OBJ) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/i801sm2k.sys: drivers/smbus_i801/i801smb98.c common/win98_wdm.h common/hwcore/i801_core.h $(BUILDXP64)/hwcore/i801_core.o $(OSAL_XP64) $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/i801smb2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/i801smb2k.o $(BUILDXP64)/hwcore/i801_core.o $(OSAL_XP64) $(CRT_OBJ_XP64) -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
