# drivers/display_igfx2k/rules.mk - Windows 2000 SP4 Video Miniport (igfx2k.sys)

TARGETS2K  += $(DIST2K)/igfx2k.sys
INF_SRCS2K += drivers/display_igfx2k/igfx2k.inf

$(DIST2K)/igfx2k.sys: drivers/display_igfx2k/igfx2k.c common/rebios_mtrr.h $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/igfx2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/igfx2k.o $(CRT_OBJ) -lvideoprt -lntoskrnl -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@
