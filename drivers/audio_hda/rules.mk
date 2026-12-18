# drivers/audio_hda/rules.mk - build rules for this driver (included by top-level Makefile)

TARGETS += $(DIST)/hda98.sys
INF_SRCS += drivers/audio_hda/hda98.inf

HDA_CORE_OBJ := $(BUILD)/hwcore/hda_core.o

$(DIST)/hda98.sys: drivers/audio_hda/hda98.c common/win98_wdm.h common/hwcore/hda_core.h $(HDA_CORE_OBJ) $(OSAL_W98) $(PORTCLS_LIB) $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/hda98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/hda98.o $(HDA_CORE_OBJ) $(OSAL_W98) $(CRT_OBJ) -lportcls -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@
