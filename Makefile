# Top-level Makefile: Windows 98 / 98SE & Windows 2000 SP4 Driver Pack for LattePanda Iota (Intel N150)
#
# Toolchains:
#   i686-w64-mingw32-*   all 32-bit WDM/NDIS/SCSIPORT/VideoPort drivers (.sys/.mpd) and installers
#   Open Watcom v2       16-bit Win98 display driver (.drv) and VxDs only (see drivers/*/rules.mk)
#
# Per-driver build rules live in drivers/<dir>/rules.mk. Each fragment appends:
#   Win98:   TARGETS, INF_SRCS
#   Win2000: TARGETS2K, INF_SRCS2K
# Additional OS targets (e.g. XP, NT4) can follow the exact same pattern.
# Hardware cores shared with the QEMU test harness live in common/hwcore/.

.DELETE_ON_ERROR:

CC      := i686-w64-mingw32-gcc
AS      := i686-w64-mingw32-as
DLLTOOL := i686-w64-mingw32-dlltool
PYTHON  := python3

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

DDK_INC := -I$(BUILD)/fix_inc -I/usr/i686-w64-mingw32/include/ddk -Icommon -Icommon/hwcore

# Strict freestanding kernel flags: no CRT, no stack probes (__chkstk), i586 clean code
CFLAGS_DRV := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
              -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
              -fno-asynchronous-unwind-tables \
              -mpreferred-stack-boundary=2 -march=i586 -D_X86_=1 $(DDK_INC)

CFLAGS_DRV2K := $(CFLAGS_DRV) -DWIN2K

# Shared PE32 kernel link flags (pe_fixup.py normalizes OS/Subsys, flags, checksum)
LDFLAGS_SYS := -nostdlib -shared -Wl,--subsystem,native:4.0 \
               -Wl,--entry,_DriverEntry@8 -Wl,--image-base,0x10000 \
               -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
               -Wl,--exclude-all-symbols -Wl,--strip-debug -L$(BUILD)/lib

LDFLAGS_SYS2K := -nostdlib -shared -Wl,--subsystem,native:5.0 \
                 -Wl,--entry,_DriverEntry@8 -Wl,--image-base,0x10000 \
                 -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
                 -Wl,--exclude-all-symbols -Wl,--strip-debug -L$(BUILD)/lib

PORTCLS_LIB := $(BUILD)/lib/libportcls.a
CRT_OBJ     := $(BUILD)/win98_crt.o
NDIS_FIX    := $(BUILD)/fix_inc/ndis.h
OSAL_W98    := $(BUILD)/hwcore/osal_win98.o
OSAL_W2K    := $(BUILD2K)/hwcore/osal_win98.o
INSTALLER   := $(DIST)/lpiota98.exe
INSTALLER2K := $(DIST2K)/lpiota2k.exe

CFLAGS_APP  := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
               -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
               -fno-asynchronous-unwind-tables -march=i586 -D_X86_=1

.DEFAULT_GOAL := all

TARGETS    :=
INF_SRCS   :=
TARGETS2K  :=
INF_SRCS2K :=

include $(sort $(wildcard drivers/*/rules.mk))

DIST_INFS   := $(addprefix $(DIST)/,$(notdir $(INF_SRCS)))
DIST_INFS2K := $(addprefix $(DIST2K)/,$(notdir $(INF_SRCS2K)))

.PHONY: all win98 win2k verify verify-win2k clean dirs dirs2k infs infs2k qemu-tests

all: win98 win2k

win98: dirs $(NDIS_FIX) $(PORTCLS_LIB) $(CRT_OBJ) $(TARGETS) $(DIST_INFS) $(INSTALLER) verify

win2k: dirs2k $(NDIS_FIX) $(PORTCLS_LIB) $(CRT_OBJ) $(TARGETS2K) $(DIST_INFS2K) $(INSTALLER2K) verify-win2k

dirs:
	@mkdir -p $(BUILD)/fix_inc $(BUILD)/hwcore $(BUILD)/lib $(BUILD)/installer $(DIST) $(EXP)

dirs2k: dirs
	@mkdir -p $(BUILD2K)/hwcore $(BUILD2K)/installer $(DIST2K)

# Workaround upstream mingw-w64 ndis.h bugs (missing comma & duplicate macro warning)
$(NDIS_FIX): /usr/i686-w64-mingw32/include/ddk/ndis.h | dirs
	@$(PYTHON) -c 'import sys; s=open(sys.argv[1]).read(); reps=[("IN NDIS_HANDLE  MiniportAdapterHandle\n\tIN NDIS_HANDLE  NdisLinkContext","IN NDIS_HANDLE  MiniportAdapterHandle,\n\tIN NDIS_HANDLE  NdisLinkContext"),("#define\tNDIS_PROTOCOL_ID_MAX","#undef NDIS_PROTOCOL_ID_MAX\n#define\tNDIS_PROTOCOL_ID_MAX"),("#define\tNDIS_PROTOCOL_ID_MASK","#undef NDIS_PROTOCOL_ID_MASK\n#define\tNDIS_PROTOCOL_ID_MASK")]; missing=[a for a,b in reps if a not in s]; sys.exit(f"ndis.h patch failed, missing: {missing}") if missing else None; [s:=s.replace(a,b) for a,b in reps]; open(sys.argv[2],"w").write(s)' "$<" "$@"

$(PORTCLS_LIB): common/win98_portcls.def | dirs
	$(DLLTOOL) -k -d $< -l $@

$(CRT_OBJ): common/win98_crt.c | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $@

# Portable hardware cores (also linked into tests/qemu)
$(BUILD)/hwcore/%.o: common/hwcore/%.c $(wildcard common/hwcore/*.h) common/win98_wdm.h | dirs
	$(CC) $(CFLAGS_DRV) -c $< -o $@

$(BUILD2K)/hwcore/%.o: common/hwcore/%.c $(wildcard common/hwcore/*.h) common/win98_wdm.h | dirs2k
	$(CC) $(CFLAGS_DRV2K) -c $< -o $@

define COPY_INF_RULE
$(2)/$(notdir $(1)): $(1) | $(3)
	cp $$< $$@
endef

$(foreach f,$(INF_SRCS),$(eval $(call COPY_INF_RULE,$(f),$(DIST),dirs)))
$(foreach f,$(INF_SRCS2K),$(eval $(call COPY_INF_RULE,$(f),$(DIST2K),dirs2k)))

infs: $(DIST_INFS)

infs2k: $(DIST_INFS2K)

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

verify: $(TARGETS) $(DIST_INFS) $(INSTALLER)
	$(PYTHON) tools/verify_win98.py $(DIST)

verify-win2k: $(TARGETS2K) $(DIST_INFS2K) $(INSTALLER2K)
	$(PYTHON) tools/verify_win2k.py $(DIST2K)

# Bare-metal hardware-core tests in QEMU (no Windows needed)
qemu-tests:
	$(MAKE) -C tests/qemu check

clean:
	rm -rf $(BUILD) $(BUILD2K) $(DIST_ROOT)
	$(MAKE) -C tests/qemu clean
