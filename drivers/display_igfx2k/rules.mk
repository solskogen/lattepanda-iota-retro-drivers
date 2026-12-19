# drivers/display_igfx2k/rules.mk - Windows 2000 SP4 Video Miniport (igfx2k.sys)
#                                   & Shadow-Buffered GDI Display Driver (igfx2kd.dll)

TARGETS2K  += $(DIST2K)/igfx2k.sys $(DIST2K)/igfx2kd.dll
INF_SRCS2K += drivers/display_igfx2k/igfx2k.inf

CFLAGS_DDK2K_DLL := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
                    -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
                    -fno-asynchronous-unwind-tables \
                    -mpreferred-stack-boundary=2 -march=i586 -D_X86_=1 -DWIN2K \
                    -Idrivers/display_igfx2k/inc

LDFLAGS_GDI2K := -nostdlib -shared -Wl,--subsystem,native:5.0 \
                 -Wl,--entry,_DrvEnableDriver@12 -Wl,--image-base,0x10000 \
                 -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
                 -Wl,--exclude-all-symbols -Wl,--strip-debug

$(DIST2K)/igfx2k.sys: drivers/display_igfx2k/igfx2k.c common/rebios_mtrr.h $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/igfx2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/igfx2k.o $(CRT_OBJ) -lvideoprt -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DIST2K)/igfx2kd.dll: drivers/display_igfx2k/igfx2kd.c \
                       drivers/display_igfx2k/inc/ddrawint.h \
                       drivers/display_igfx2k/inc/d3dnthal.h \
                       $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DDK2K_DLL) -c $< -o $(BUILD2K)/igfx2kd.o
	$(CC) $(LDFLAGS_GDI2K) $(BUILD2K)/igfx2kd.o $(CRT_OBJ) -lwin32k -o $@
	$(PYTHON) tools/pe_fixup.py --win2k --native-dll $@
