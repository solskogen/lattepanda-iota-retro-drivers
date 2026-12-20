# Top-level Makefile: Windows 98 / 98SE, Windows 2000 SP4 / XP (32-bit), & XP x64 Driver Pack for LattePanda Iota (Intel N150)
#
# Toolchains:
#   i686-w64-mingw32-*     all 32-bit WDM/NDIS/SCSIPORT/VideoPort drivers (.sys/.mpd) and installers
#   x86_64-w64-mingw32-*   all 64-bit Windows XP x64 (NT 5.2 AMD64) drivers (.sys/.dll) and installer
#   Open Watcom v2         16-bit Win98 display driver (.drv) and VxDs only (see drivers/*/rules.mk)
#
# Per-driver build rules live in drivers/<dir>/rules.mk. Each fragment appends:
#   Win98:   TARGETS, INF_SRCS
#   Win2000: TARGETS2K, INF_SRCS2K
#   XP x64:  TARGETSXP64, INF_SRCSXP64
# Hardware cores shared with the QEMU test harness live in common/hwcore/.

.DELETE_ON_ERROR:

CC        := i686-w64-mingw32-gcc
AS        := i686-w64-mingw32-as
DLLTOOL   := i686-w64-mingw32-dlltool
CC64      := x86_64-w64-mingw32-gcc
DLLTOOL64 := x86_64-w64-mingw32-dlltool
PYTHON    := python3

# Open Watcom v2 (installed at /opt/watcom)
WATCOM  ?= /opt/watcom
export WATCOM
WATCOM_BIN := $(WATCOM)/binl64

BUILD     := build
DIST_ROOT := dist
DIST      := $(DIST_ROOT)/win98
EXP       := $(DIST)/experimental

BUILD2K   := build2k
DIST2K    := $(DIST_ROOT)/win2k

BUILDXP64 := buildxp64
DISTXP64  := $(DIST_ROOT)/winxp64

DDK_INC   := -I$(BUILD)/fix_inc -I/usr/i686-w64-mingw32/include/ddk -Icommon -Icommon/hwcore
DDK_INC64 := -I$(BUILDXP64)/fix_inc -I/usr/x86_64-w64-mingw32/include/ddk -Icommon -Icommon/hwcore

# Strict freestanding kernel flags: no CRT, no stack probes (__chkstk), i586 clean code
CFLAGS_DRV := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
              -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
              -fno-asynchronous-unwind-tables \
              -mpreferred-stack-boundary=2 -march=i586 -D_X86_=1 $(DDK_INC)

CFLAGS_DRV2K := $(CFLAGS_DRV) -DWIN2K

# Strict freestanding AMD64 kernel flags: -mno-red-zone, no MMX/x87 (keep SSE for mingw intrin-impl.h)
CFLAGS_DRVXP64 := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
                  -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
                  -mno-red-zone -mno-mmx -mno-80387 \
                  -fno-asynchronous-unwind-tables \
                  -D_AMD64_=1 -D_WIN64 -DWIN2K -DWINXP64 $(DDK_INC64)

# Shared PE32 kernel link flags (pe_fixup.py normalizes OS/Subsys, flags, checksum)
LDFLAGS_SYS := -nostdlib -shared -Wl,--subsystem,native:4.0 \
               -Wl,--entry,_DriverEntry@8 -Wl,--image-base,0x10000 \
               -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
               -Wl,--exclude-all-symbols -Wl,--strip-debug -L$(BUILD)/lib

LDFLAGS_SYS2K := -nostdlib -shared -Wl,--subsystem,native:5.0 \
                 -Wl,--entry,_DriverEntry@8 -Wl,--image-base,0x10000 \
                 -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
                 -Wl,--exclude-all-symbols -Wl,--strip-debug -L$(BUILD)/lib

LDFLAGS_SYSXP64 := -nostdlib -shared -Wl,--subsystem,native:5.2 \
                   -Wl,--entry,DriverEntry -Wl,--image-base,0x10000 \
                   -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
                   -Wl,--exclude-all-symbols -Wl,--strip-debug -L$(BUILDXP64)/lib

PORTCLS_LIB      := $(BUILD)/lib/libportcls.a
PORTCLS_LIB_XP64 := $(BUILDXP64)/lib/libportcls.a
SCSIPORT_LIB_XP64 := $(BUILDXP64)/lib/libscsiport.a
VIDEOPRT_LIB_XP64 := $(BUILDXP64)/lib/libvideoprt.a
WIN32K_LIB_XP64   := $(BUILDXP64)/lib/libwin32k.a

CRT_OBJ      := $(BUILD)/win98_crt.o
CRT_OBJ_XP64 := $(BUILDXP64)/win98_crt.o
NDIS_FIX     := $(BUILD)/fix_inc/ndis.h
NDIS_FIX_XP64 := $(BUILDXP64)/fix_inc/ndis.h
OSAL_W98     := $(BUILD)/hwcore/osal_win98.o
OSAL_W2K     := $(BUILD2K)/hwcore/osal_win98.o
OSAL_XP64    := $(BUILDXP64)/hwcore/osal_win98.o
INSTALLER    := $(DIST)/lpiota98.exe
INSTALLER2K  := $(DIST2K)/lpiota2k.exe
INSTALLERXP64 := $(DISTXP64)/lpiotaxp64.exe

CFLAGS_APP  := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
               -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
               -fno-asynchronous-unwind-tables -march=i586 -D_X86_=1

CFLAGS_APPXP64 := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
                  -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
                  -fno-asynchronous-unwind-tables -D_AMD64_=1 -D_WIN64 -DWINXP64

.DEFAULT_GOAL := all

TARGETS      :=
INF_SRCS     :=
TARGETS2K    :=
INF_SRCS2K   :=
TARGETSXP64  :=
INF_SRCSXP64 :=

include $(sort $(wildcard drivers/*/rules.mk))

DIST_INFS     := $(addprefix $(DIST)/,$(notdir $(INF_SRCS)))
DIST_INFS2K   := $(addprefix $(DIST2K)/,$(notdir $(INF_SRCS2K)))
DIST_INFSXP64 := $(addprefix $(DISTXP64)/,$(notdir $(INF_SRCSXP64)))

.PHONY: all win98 win2k winxp64 verify verify-win2k verify-winxp64 clean dirs dirs2k dirsxp64 infs infs2k infsxp64 host-tests qemu-tests

all: win98 win2k winxp64

win98: dirs $(NDIS_FIX) $(PORTCLS_LIB) $(CRT_OBJ) $(TARGETS) $(DIST_INFS) $(INSTALLER) verify

win2k: dirs2k $(NDIS_FIX) $(PORTCLS_LIB) $(CRT_OBJ) $(TARGETS2K) $(DIST_INFS2K) $(INSTALLER2K) verify-win2k

winxp64: dirsxp64 $(NDIS_FIX_XP64) $(PORTCLS_LIB_XP64) $(SCSIPORT_LIB_XP64) $(VIDEOPRT_LIB_XP64) $(WIN32K_LIB_XP64) $(CRT_OBJ_XP64) $(TARGETSXP64) $(DIST_INFSXP64) $(INSTALLERXP64) verify-winxp64

dirs:
	@mkdir -p $(BUILD)/fix_inc $(BUILD)/hwcore $(BUILD)/lib $(BUILD)/installer $(DIST) $(EXP)

dirs2k: dirs
	@mkdir -p $(BUILD2K)/hwcore $(BUILD2K)/installer $(DIST2K)

dirsxp64:
	@mkdir -p $(BUILDXP64)/fix_inc $(BUILDXP64)/hwcore $(BUILDXP64)/lib $(BUILDXP64)/installer $(DISTXP64)

# Workaround upstream mingw-w64 ndis.h bugs (missing comma & duplicate macro warning)
$(NDIS_FIX): /usr/i686-w64-mingw32/include/ddk/ndis.h | dirs
	@$(PYTHON) -c 'import sys; s=open(sys.argv[1]).read(); reps=[("IN NDIS_HANDLE  MiniportAdapterHandle\n\tIN NDIS_HANDLE  NdisLinkContext","IN NDIS_HANDLE  MiniportAdapterHandle,\n\tIN NDIS_HANDLE  NdisLinkContext"),("#define\tNDIS_PROTOCOL_ID_MAX","#undef NDIS_PROTOCOL_ID_MAX\n#define\tNDIS_PROTOCOL_ID_MAX"),("#define\tNDIS_PROTOCOL_ID_MASK","#undef NDIS_PROTOCOL_ID_MASK\n#define\tNDIS_PROTOCOL_ID_MASK")]; missing=[a for a,b in reps if a not in s]; sys.exit(f"ndis.h patch failed, missing: {missing}") if missing else None; [s:=s.replace(a,b) for a,b in reps]; open(sys.argv[2],"w").write(s)' "$<" "$@"

$(NDIS_FIX_XP64): /usr/x86_64-w64-mingw32/include/ddk/ndis.h | dirsxp64
	@$(PYTHON) -c 'import sys; s=open(sys.argv[1]).read(); reps=[("IN NDIS_HANDLE  MiniportAdapterHandle\n\tIN NDIS_HANDLE  NdisLinkContext","IN NDIS_HANDLE  MiniportAdapterHandle,\n\tIN NDIS_HANDLE  NdisLinkContext"),("#define\tNDIS_PROTOCOL_ID_MAX","#undef NDIS_PROTOCOL_ID_MAX\n#define\tNDIS_PROTOCOL_ID_MAX"),("#define\tNDIS_PROTOCOL_ID_MASK","#undef NDIS_PROTOCOL_ID_MASK\n#define\tNDIS_PROTOCOL_ID_MASK")]; missing=[a for a,b in reps if a not in s]; sys.exit(f"ndis.h (x64) patch failed, missing: {missing}") if missing else None; [s:=s.replace(a,b) for a,b in reps]; open(sys.argv[2],"w").write(s)' "$<" "$@"

$(PORTCLS_LIB): common/win98_portcls.def | dirs
	$(DLLTOOL) -k -d $< -l $@

$(PORTCLS_LIB_XP64): common/xp64_portcls.def | dirsxp64
	$(DLLTOOL64) -m i386:x86-64 -d $< -l $@

$(SCSIPORT_LIB_XP64): common/xp64_scsiport.def | dirsxp64
	$(DLLTOOL64) -m i386:x86-64 -d $< -l $@

$(VIDEOPRT_LIB_XP64): common/xp64_videoprt.def | dirsxp64
	$(DLLTOOL64) -m i386:x86-64 -d $< -l $@

$(WIN32K_LIB_XP64): common/xp64_win32k.def | dirsxp64
	$(DLLTOOL64) -m i386:x86-64 -d $< -l $@

$(CRT_OBJ): common/win98_crt.c | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $@

$(CRT_OBJ_XP64): common/win98_crt.c | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $@

# Portable hardware cores (also linked into tests/qemu)
$(BUILD)/hwcore/%.o: common/hwcore/%.c $(wildcard common/hwcore/*.h) common/win98_wdm.h | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $@

$(BUILD2K)/hwcore/%.o: common/hwcore/%.c $(wildcard common/hwcore/*.h) common/win98_wdm.h | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $@

$(BUILDXP64)/hwcore/%.o: common/hwcore/%.c $(wildcard common/hwcore/*.h) common/win98_wdm.h | dirsxp64
	$(CC64) $(CFLAGS_DRVXP64) -c $< -o $@

define COPY_INF_RULE
$(2)/$(notdir $(1)): $(1) | $(3)
	cp $$< $$@
endef

define GEN_XP64_INF_RULE
$(DISTXP64)/$(notdir $(1)): $(1) tools/gen_xp64_inf.py | dirsxp64
	$(PYTHON) tools/gen_xp64_inf.py $$< $$@
endef

$(foreach f,$(INF_SRCS),$(eval $(call COPY_INF_RULE,$(f),$(DIST),dirs)))
$(foreach f,$(INF_SRCS2K),$(eval $(call COPY_INF_RULE,$(f),$(DIST2K),dirs2k)))
$(foreach f,$(INF_SRCSXP64),$(eval $(call GEN_XP64_INF_RULE,$(f))))

infs: $(DIST_INFS)

infs2k: $(DIST_INFS2K)

infsxp64: $(DIST_INFSXP64)

$(BUILD)/installer/payload_data.c: $(TARGETS) $(DIST_INFS) installer/pack_payload.py | dirs
	$(PYTHON) installer/pack_payload.py --os win98 $(DIST) $(BUILD)/installer/payload_data.h $@

$(BUILD)/installer/payload_data.o: $(BUILD)/installer/payload_data.c | dirs
	$(CC) $(CFLAGS_APP) -I$(BUILD)/installer -c $< -o $@

$(BUILD)/installer/lpiota98.o: installer/lpiota98.c $(BUILD)/installer/payload_data.c | dirs
	$(CC) $(CFLAGS_APP) -I$(BUILD)/installer -c $< -o $@

$(INSTALLER): $(BUILD)/installer/lpiota98.o $(BUILD)/installer/payload_data.o $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) -nostdlib -Wl,--subsystem,windows:4.0 -Wl,--entry,_WinMainCRTStartup@0 -Wl,--strip-debug \
		$(BUILD)/installer/lpiota98.o $(BUILD)/installer/payload_data.o $(CRT_OBJ) \
		-lkernel32 -luser32 -lgdi32 -ladvapi32 -o $@
	$(PYTHON) tools/pe_fixup.py --gui $@

$(BUILD2K)/installer/payload2k_data.c: $(TARGETS2K) $(DIST_INFS2K) installer/pack_payload.py | dirs2k
	$(PYTHON) installer/pack_payload.py --os win2k $(DIST2K) $(BUILD2K)/installer/payload2k_data.h $@

$(BUILD2K)/installer/payload2k_data.o: $(BUILD2K)/installer/payload2k_data.c | dirs2k
	$(CC) $(CFLAGS_APP) -I$(BUILD2K)/installer -c $< -o $@

$(BUILD2K)/installer/lpiota2k.o: installer/lpiota2k.c $(BUILD2K)/installer/payload2k_data.c | dirs2k
	$(CC) $(CFLAGS_APP) -I$(BUILD2K)/installer -c $< -o $@

$(INSTALLER2K): $(BUILD2K)/installer/lpiota2k.o $(BUILD2K)/installer/payload2k_data.o $(CRT_OBJ) tools/pe_fixup.py | dirs2k
	$(CC) -nostdlib -Wl,--subsystem,windows:5.0 -Wl,--entry,_WinMainCRTStartup@0 -Wl,--strip-debug \
		$(BUILD2K)/installer/lpiota2k.o $(BUILD2K)/installer/payload2k_data.o $(CRT_OBJ) \
		-lkernel32 -luser32 -lgdi32 -ladvapi32 -lsetupapi -lnewdev -o $@
	$(PYTHON) tools/pe_fixup.py --win2k --gui $@

$(BUILDXP64)/installer/payloadxp64_data.c: $(TARGETSXP64) $(DIST_INFSXP64) installer/pack_payload.py | dirsxp64
	$(PYTHON) installer/pack_payload.py --os winxp64 $(DISTXP64) $(BUILDXP64)/installer/payloadxp64_data.h $@

$(BUILDXP64)/installer/payloadxp64_data.o: $(BUILDXP64)/installer/payloadxp64_data.c | dirsxp64
	$(CC64) $(CFLAGS_APPXP64) -I$(BUILDXP64)/installer -c $< -o $@

$(BUILDXP64)/installer/lpiotaxp64.o: installer/lpiota2k.c $(BUILDXP64)/installer/payloadxp64_data.c | dirsxp64
	$(CC64) $(CFLAGS_APPXP64) -I$(BUILDXP64)/installer -c $< -o $@

$(INSTALLERXP64): $(BUILDXP64)/installer/lpiotaxp64.o $(BUILDXP64)/installer/payloadxp64_data.o $(CRT_OBJ_XP64) tools/pe_fixup.py | dirsxp64
	$(CC64) -nostdlib -Wl,--subsystem,windows:5.2 -Wl,--entry,WinMainCRTStartup -Wl,--strip-debug \
		$(BUILDXP64)/installer/lpiotaxp64.o $(BUILDXP64)/installer/payloadxp64_data.o $(CRT_OBJ_XP64) \
		-lkernel32 -luser32 -lgdi32 -ladvapi32 -lsetupapi -lnewdev -o $@
	$(PYTHON) tools/pe_fixup.py --winxp64 --gui $@

verify: $(TARGETS) $(DIST_INFS) $(INSTALLER)
	$(PYTHON) tools/verify_win98.py $(DIST)

verify-win2k: $(TARGETS2K) $(DIST_INFS2K) $(INSTALLER2K)
	$(PYTHON) tools/verify_win2k.py $(DIST2K)

verify-winxp64: $(TARGETSXP64) $(DIST_INFSXP64) $(INSTALLERXP64)
	$(PYTHON) tools/verify_winxp64.py $(DISTXP64)

HOST_CC     ?= gcc
HOST_CFLAGS := -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined

host-tests: $(BUILD2K)/igfx_d3d_rast.o $(BUILDXP64)/igfx_d3d_rast.o
	@mkdir -p $(BUILD)/host_tests
	$(HOST_CC) $(HOST_CFLAGS) -Idrivers/display_igfx2k tests/host/test_d3d_rast.c drivers/display_igfx2k/igfx_d3d_rast.c -o $(BUILD)/host_tests/test_d3d_rast
	$(BUILD)/host_tests/test_d3d_rast
	$(HOST_CC) $(HOST_CFLAGS) -Icommon tests/host/test_rebios_mtrr.c -o $(BUILD)/host_tests/test_rebios_mtrr
	$(BUILD)/host_tests/test_rebios_mtrr
	$(PYTHON) tools/verify_abi.py

# Bare-metal hardware-core tests in QEMU (no Windows needed)
qemu-tests:
	$(MAKE) -C tests/qemu check

clean:
	rm -rf $(BUILD) $(BUILD2K) $(BUILDXP64) $(DIST_ROOT)
	$(MAKE) -C tests/qemu clean
