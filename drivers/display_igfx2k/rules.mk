# drivers/display_igfx2k/rules.mk - Windows 2000 SP4 Video Miniport (igfx2k.sys)
#                                   & Shadow-Buffered GDI Display Driver (igfx2kd.dll)

TARGETS2K  += $(DIST2K)/igfx2k.sys $(DIST2K)/igfx2kd.dll
INF_SRCS2K += drivers/display_igfx2k/igfx2k.inf

TARGETSXP64  += $(DISTXP64)/igfx2k.sys $(DISTXP64)/igfx2kd.dll
INF_SRCSXP64 += drivers/display_igfx2k/igfx2k.inf

CFLAGS_DDK2K_DLL := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
                    -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
                    -fno-asynchronous-unwind-tables \
                    -mpreferred-stack-boundary=2 -march=i586 -D_X86_=1 -DWIN2K \
                    -Idrivers/display_igfx2k/inc

CFLAGS_DDKXP64_DLL := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
                      -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
                      -mno-red-zone -mno-mmx -mno-80387 \
                      -fno-asynchronous-unwind-tables \
                      -D_AMD64_=1 -D_WIN64 -DWIN2K -DWINXP64 \
                      -Idrivers/display_igfx2k/inc

LDFLAGS_GDI2K := -nostdlib -shared -Wl,--subsystem,native:5.0 \
                 -Wl,--entry,_DrvEnableDriver@12 -Wl,--image-base,0x10000 \
                 -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
                 -Wl,--exclude-all-symbols -Wl,--strip-debug

LDFLAGS_GDIXP64 := -nostdlib -shared -Wl,--subsystem,native:5.2 \
                   -Wl,--entry,DrvEnableDriver -Wl,--image-base,0x10000 \
                   -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
                   -Wl,--exclude-all-symbols -Wl,--strip-debug -L$(BUILDXP64)/lib

$(DIST2K)/igfx2k.sys: drivers/display_igfx2k/igfx2k.c common/rebios_mtrr.h $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $(BUILD2K)/igfx2k.o
	$(CC) $(LDFLAGS_SYS2K) $(BUILD2K)/igfx2k.o $(CRT_OBJ) -lvideoprt -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --win2k $@

$(DIST2K)/igfx2kd.dll: drivers/display_igfx2k/igfx2kd.c \
                       drivers/display_igfx2k/igfx_d3d_rast.c \
                       drivers/display_igfx2k/igfx_d3d_rast.h \
                       drivers/display_igfx2k/inc/ddrawint.h \
                       drivers/display_igfx2k/inc/d3dnthal.h \
                       $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) $(CFLAGS_DDK2K_DLL) -c drivers/display_igfx2k/igfx2kd.c -o $(BUILD2K)/igfx2kd.o
	$(CC) $(CFLAGS_DDK2K_DLL) -c drivers/display_igfx2k/igfx_d3d_rast.c -o $(BUILD2K)/igfx_d3d_rast.o
	$(CC) $(LDFLAGS_GDI2K) $(BUILD2K)/igfx2kd.o $(BUILD2K)/igfx_d3d_rast.o $(CRT_OBJ) -lwin32k -o $@
	$(PYTHON) tools/pe_fixup.py --win2k --native-dll $@

$(DISTXP64)/igfx2k.sys: drivers/display_igfx2k/igfx2k.c common/rebios_mtrr.h $(VIDEOPRT_LIB_XP64) $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $(BUILDXP64)/igfx2k.o
	$(CC64) $(LDFLAGS_SYSXP64) $(BUILDXP64)/igfx2k.o $(CRT_OBJ_XP64) -lvideoprt -lntoskrnl -lhal -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 $@

$(DISTXP64)/igfx2kd.dll: drivers/display_igfx2k/igfx2kd.c \
                         drivers/display_igfx2k/igfx_d3d_rast.c \
                         drivers/display_igfx2k/igfx_d3d_rast.h \
                         drivers/display_igfx2k/inc/ddrawint.h \
                         drivers/display_igfx2k/inc/d3dnthal.h \
                         $(WIN32K_LIB_XP64) $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) $(CFLAGS_DDKXP64_DLL) -c drivers/display_igfx2k/igfx2kd.c -o $(BUILDXP64)/igfx2kd.o
	$(CC64) $(CFLAGS_DDKXP64_DLL) -c drivers/display_igfx2k/igfx_d3d_rast.c -o $(BUILDXP64)/igfx_d3d_rast.o
	$(CC64) $(LDFLAGS_GDIXP64) $(BUILDXP64)/igfx2kd.o $(BUILDXP64)/igfx_d3d_rast.o $(CRT_OBJ_XP64) -lwin32k -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 --native-dll $@
