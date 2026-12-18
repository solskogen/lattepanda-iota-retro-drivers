# Top-level Makefile: Windows 98 / 98SE Driver Pack for LattePanda Iota (Intel N150)
#
# Toolchains:
#   i686-w64-mingw32-*   all 32-bit WDM/NDIS/SCSIPORT drivers (.sys/.mpd)
#   Open Watcom v2       16-bit display driver (.drv) and VxDs only (see drivers/*/rules.mk)
#
# Per-driver build rules live in drivers/<dir>/rules.mk. Each fragment appends its
# outputs to TARGETS and its INF files to INF_SRCS. Hardware cores shared with the
# QEMU test harness live in common/hwcore/ and are compiled by the pattern rule below.

.DELETE_ON_ERROR:

CC      := i686-w64-mingw32-gcc
AS      := i686-w64-mingw32-as
DLLTOOL := i686-w64-mingw32-dlltool
PYTHON  := python3

# Open Watcom v2 (installed at /opt/watcom)
WATCOM  ?= /opt/watcom
export WATCOM
WATCOM_BIN := $(WATCOM)/binl64

BUILD := build
DIST  := dist
EXP   := $(DIST)/experimental

DDK_INC := -I$(BUILD)/fix_inc -I/usr/i686-w64-mingw32/include/ddk -Icommon -Icommon/hwcore

# Strict freestanding kernel flags: no CRT, no stack probes (__chkstk), i586 clean code
CFLAGS_DRV := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
              -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
              -fno-asynchronous-unwind-tables \
              -mpreferred-stack-boundary=2 -march=i586 -D_X86_=1 $(DDK_INC)

# Shared PE32 kernel link flags (pe_fixup.py normalizes Win98 OS/Subsys 4.0, flags, checksum)
LDFLAGS_SYS := -nostdlib -shared -Wl,--subsystem,native:4.0 \
               -Wl,--entry,_DriverEntry@8 -Wl,--image-base,0x10000 \
               -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
               -Wl,--exclude-all-symbols -Wl,--strip-debug -L$(BUILD)/lib

PORTCLS_LIB := $(BUILD)/lib/libportcls.a
CRT_OBJ     := $(BUILD)/win98_crt.o
NDIS_FIX    := $(BUILD)/fix_inc/ndis.h
OSAL_W98    := $(BUILD)/hwcore/osal_win98.o
INSTALLER   := $(DIST)/lpiota98.exe

CFLAGS_APP  := -O2 -Wall -Wextra -Wno-unused-parameter -fno-builtin \
               -ffreestanding -fno-stack-protector -mno-stack-arg-probe \
               -fno-asynchronous-unwind-tables -march=i586 -D_X86_=1

.DEFAULT_GOAL := all

TARGETS  :=
INF_SRCS :=

include $(sort $(wildcard drivers/*/rules.mk))

.PHONY: all verify clean dirs infs qemu-tests

all: dirs $(NDIS_FIX) $(PORTCLS_LIB) $(CRT_OBJ) $(TARGETS) infs $(INSTALLER) verify

dirs:
	@mkdir -p $(BUILD)/fix_inc $(BUILD)/hwcore $(BUILD)/lib $(BUILD)/installer $(DIST) $(EXP)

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

infs: dirs
	@for f in $(INF_SRCS); do cp "$$f" $(DIST)/; done

$(BUILD)/installer/payload_data.c: $(TARGETS) infs installer/pack_payload.py | dirs
	$(PYTHON) installer/pack_payload.py $(DIST) $(BUILD)/installer/payload_data.h $@

$(BUILD)/installer/payload_data.o: $(BUILD)/installer/payload_data.c | dirs
	$(CC) $(CFLAGS_APP) -I$(BUILD)/installer -c $< -o $@

$(BUILD)/installer/lpiota98.o: installer/lpiota98.c $(BUILD)/installer/payload_data.c | dirs
	$(CC) $(CFLAGS_APP) -I$(BUILD)/installer -c $< -o $@

$(INSTALLER): $(BUILD)/installer/lpiota98.o $(BUILD)/installer/payload_data.o $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) -nostdlib -Wl,--subsystem,windows:4.0 -Wl,--entry,_WinMainCRTStartup@0 -Wl,--strip-debug \
		$(BUILD)/installer/lpiota98.o $(BUILD)/installer/payload_data.o $(CRT_OBJ) \
		-lkernel32 -luser32 -lgdi32 -ladvapi32 -o $@
	$(PYTHON) tools/pe_fixup.py --gui $@

verify: $(TARGETS) infs $(INSTALLER)
	$(PYTHON) tools/verify_win98.py $(DIST)

# Bare-metal hardware-core tests in QEMU (no Windows 98 needed)
qemu-tests:
	$(MAKE) -C tests/qemu check

clean:
	rm -rf $(BUILD) $(DIST)
	$(MAKE) -C tests/qemu clean
