# drivers/audio_hda/rules.mk - build rules for HD Audio (Win98 + Win2000)

TARGETS  += $(DIST)/hda98.sys
INF_SRCS += drivers/audio_hda/hda98.inf

TARGETS2K  += $(DIST2K)/hda2k.sys
INF_SRCS2K += drivers/audio_hda/hda2k.inf

TARGETSXP64  += $(DISTXP64)/hda2k.sys
INF_SRCSXP64 += drivers/audio_hda/hda2k.inf

HDA_CORE_OBJ     := $(BUILD)/hwcore/hda_core.o
HDA_CORE_OBJ2K   := $(BUILD2K)/hwcore/hda_core.o
HDA_CORE_OBJXP64 := $(BUILDXP64)/hwcore/hda_core.o

$(DIST)/hda98.sys: drivers/audio_hda/hda98.c common/win98_wdm.h common/hwcore/hda_core.h $(HDA_CORE_OBJ) $(OSAL_W98) $(PORTCLS_LIB) $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $(BUILD)/hda98.o
	$(CC) $(LDFLAGS_SYS) $(BUILD)/hda98.o $(HDA_CORE_OBJ) $(OSAL_W98) $(CRT_OBJ) -lportcls -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py $@

$(DIST2K)/hda2k.sys: drivers/audio_hda/hda98.c common/win98_wdm.h common/hwcore/hda_core.h $(HDA_CORE_OBJ2K) $(OSAL_W2K) $(PORTCLS_LIB) $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/hda2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/hda2k.o $(HDA_CORE_OBJ2K) $(OSAL_W2K) $(CRT_OBJ) -lportcls -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DISTXP64)/hda2k.sys: drivers/audio_hda/hda98.c common/win98_wdm.h common/hwcore/hda_core.h $(HDA_CORE_OBJXP64) $(OSAL_XP64) $(PORTCLS_LIB_XP64) $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/hda2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/hda2k.o $(HDA_CORE_OBJXP64) $(OSAL_XP64) $(CRT_OBJ_XP64) -lportcls -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@
