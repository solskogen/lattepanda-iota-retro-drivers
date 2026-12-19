# drivers/display_igfx/rules.mk - Open Watcom v2 build rules for igfx98.drv (NE16) + igfx98.vxd (LE32)
# Adapted from VMDisp9x VESA flavour (MIT). Included by top-level Makefile.

IGFX_SRC   := drivers/display_igfx
IGFX_BUILD := $(BUILD)/display_igfx

TARGETS  += $(DIST)/igfx98.drv
TARGETS  += $(DIST)/igfx98.vxd
TARGETS  += $(DIST)/vmhal9x.dll
TARGETS  += $(EXP)/igfx98_vga.inf
INF_SRCS += $(IGFX_SRC)/igfx98.inf

IGFX_WCC    := $(WATCOM_BIN)/wcc
IGFX_WCC386 := $(WATCOM_BIN)/wcc386
IGFX_WASM   := $(WATCOM_BIN)/wasm
IGFX_WLIB   := $(WATCOM_BIN)/wlib
IGFX_WLINK  := PATH="$(WATCOM_BIN):$$PATH" $(WATCOM_BIN)/wlink
IGFX_WRC    := $(WATCOM_BIN)/wrc

IGFX_INCS     := -I$(WATCOM)/h/win -I$(IGFX_SRC)/ddk -I$(IGFX_SRC) -Icommon -I$(WATCOM)/h
IGFX_VERFLAGS := -DDRV_VER_BUILD=130
IGFX_CFLAGS16 := -q -wx -s -zu -zls -6 -fp6 -wcd=303 -zW -DVESA $(IGFX_VERFLAGS) $(IGFX_INCS)
IGFX_CFLAGS32 := -q -wx -s -zls -mf -DVXD32 -DVESA -fpi87 -ei -oeatxhn -6s -fp6 -d0 -wcd=303 $(IGFX_VERFLAGS) $(IGFX_INCS)

IGFX_DRV_C_OBJS := \
	$(IGFX_BUILD)/dibcall.obj \
	$(IGFX_BUILD)/dddrv.obj \
	$(IGFX_BUILD)/drvlib.obj \
	$(IGFX_BUILD)/enable.obj \
	$(IGFX_BUILD)/init.obj \
	$(IGFX_BUILD)/control.obj \
	$(IGFX_BUILD)/palette.obj \
	$(IGFX_BUILD)/scrsw.obj \
	$(IGFX_BUILD)/pm16_calls.obj \
	$(IGFX_BUILD)/modes.obj

IGFX_DRV_ASM_OBJS := \
	$(IGFX_BUILD)/dibthunk.obj \
	$(IGFX_BUILD)/sswhook.obj

IGFX_DRV_OBJS := $(IGFX_DRV_C_OBJS) $(IGFX_DRV_ASM_OBJS)

IGFX_VXD_OBJS := \
	$(IGFX_BUILD)/vxd_main.obj \
	$(IGFX_BUILD)/vxd_fbhda.obj \
	$(IGFX_BUILD)/vxd_fbhda_dd.obj \
	$(IGFX_BUILD)/vxd_lib.obj \
	$(IGFX_BUILD)/vxd_vesa.obj \
	$(IGFX_BUILD)/vxd_gtf.obj \
	$(IGFX_BUILD)/vxd_vdd.obj \
	$(IGFX_BUILD)/vxd_mouse.obj \
	$(IGFX_BUILD)/vxd_mtrr.obj \
	$(IGFX_BUILD)/vxd_wram.obj \
	$(IGFX_BUILD)/vxd_async.obj \
	$(IGFX_BUILD)/vxd_terror.obj

IGFX_RES_BINS := \
	$(IGFX_BUILD)/res/colortab.bin \
	$(IGFX_BUILD)/res/config.bin \
	$(IGFX_BUILD)/res/fonts.bin \
	$(IGFX_BUILD)/res/fonts120.bin

IGFX_HDRS := $(wildcard $(IGFX_SRC)/*.h $(IGFX_SRC)/ddk/*.h)

$(IGFX_BUILD)/dirs.stamp: | dirs
	@mkdir -p $(IGFX_BUILD)/res
	@touch $@

# 16-bit PM16 display minidriver objects
$(IGFX_DRV_C_OBJS): $(IGFX_BUILD)/%.obj: $(IGFX_SRC)/%.c $(IGFX_HDRS) | $(IGFX_BUILD)/dirs.stamp
	$(IGFX_WCC) $(IGFX_CFLAGS16) -fo=$@ $<

$(IGFX_DRV_ASM_OBJS): $(IGFX_BUILD)/%.obj: $(IGFX_SRC)/%.asm | $(IGFX_BUILD)/dirs.stamp
	$(IGFX_WASM) -q $(IGFX_VERFLAGS) -fo=$@ $<

# 32-bit PM32 ring-0 MiniVDD objects
$(IGFX_VXD_OBJS): $(IGFX_BUILD)/%.obj: $(IGFX_SRC)/%.c $(IGFX_HDRS) common/rebios_mtrr.h | $(IGFX_BUILD)/dirs.stamp
	$(IGFX_WCC386) $(IGFX_CFLAGS32) -fo=$@ $<

# DIBENG 16-bit import library
$(IGFX_BUILD)/dibeng.lib: $(IGFX_SRC)/ddk/dibeng.lbc | $(IGFX_BUILD)/dirs.stamp
	$(IGFX_WLIB) -b -q -n -fo -ii @$< $@

# Binary OEM resources embedded in igfx98.drv
$(IGFX_RES_BINS): $(IGFX_BUILD)/res/%.bin: $(IGFX_SRC)/res/%.c $(IGFX_SRC)/res/fonttmpl.c $(IGFX_HDRS) | $(IGFX_BUILD)/dirs.stamp
	$(IGFX_WCC) -q $(IGFX_INCS) -fo=$(IGFX_BUILD)/res/$*.obj $<
	$(IGFX_WLINK) op quiet disable 1014, 1023 name $@ sys dos output raw file $(IGFX_BUILD)/res/$*.obj

$(IGFX_BUILD)/igfx98.res: $(IGFX_SRC)/res/igfx98.rc $(IGFX_SRC)/res/display.rcv $(IGFX_SRC)/version.h $(IGFX_RES_BINS) | $(IGFX_BUILD)/dirs.stamp
	$(IGFX_WRC) -q -r -ad -bt=windows -fo=$@ -I$(IGFX_BUILD)/res -I$(IGFX_SRC)/res -I$(IGFX_SRC) -I$(WATCOM)/h/win $(IGFX_VERFLAGS) $(IGFX_SRC)/res/igfx98.rc

# Linker response files
$(IGFX_BUILD)/igfx98_drv.lnk: $(IGFX_SRC)/rules.mk | $(IGFX_BUILD)/dirs.stamp
	@printf '%s\n' \
		'system windows dll initglobal' \
		'file $(IGFX_BUILD)/dibcall.obj' \
		'file $(IGFX_BUILD)/dibthunk.obj' \
		'file $(IGFX_BUILD)/dddrv.obj' \
		'file $(IGFX_BUILD)/drvlib.obj' \
		'file $(IGFX_BUILD)/enable.obj' \
		'file $(IGFX_BUILD)/init.obj' \
		'file $(IGFX_BUILD)/control.obj' \
		'file $(IGFX_BUILD)/palette.obj' \
		'file $(IGFX_BUILD)/sswhook.obj' \
		'file $(IGFX_BUILD)/scrsw.obj' \
		'file $(IGFX_BUILD)/pm16_calls.obj' \
		'file $(IGFX_BUILD)/modes.obj' \
		'name $(DIST)/igfx98.drv' \
		'option map=$(IGFX_BUILD)/igfx98_drv.map' \
		'library $(IGFX_BUILD)/dibeng.lib' \
		'library clibs.lib' \
		'option modname=DISPLAY' \
		"option description 'DISPLAY : 100, 96, 96 : Intel Alder Lake-N VBE/GOP Win98 Display Driver.'" \
		'option oneautodata' \
		'segment type data preload fixed' \
		"segment '_TEXT'  preload shared" \
		"segment '_INIT'  preload moveable" \
		'export BitBlt.1' \
		'export ColorInfo.2' \
		'export Control.3' \
		'export Disable.4' \
		'export Enable.5' \
		'export EnumDFonts.6' \
		'export EnumObj.7' \
		'export Output.8' \
		'export Pixel.9' \
		'export RealizeObject.10' \
		'export StrBlt.11' \
		'export ScanLR.12' \
		'export DeviceMode.13' \
		'export ExtTextOut.14' \
		'export GetCharWidth.15' \
		'export DeviceBitmap.16' \
		'export FastBorder.17' \
		'export SetAttribute.18' \
		'export DibBlt.19' \
		'export CreateDIBitmap.20' \
		'export DibToDevice.21' \
		'export SetPalette.22' \
		'export GetPalette.23' \
		'export SetPaletteTranslate.24' \
		'export GetPaletteTranslate.25' \
		'export UpdateColors.26' \
		'export StretchBlt.27' \
		'export StretchDIBits.28' \
		'export SelectBitmap.29' \
		'export BitmapBits.30' \
		'export ReEnable.31' \
		'export DDIGammaRamp.32' \
		'export Inquire.101' \
		'export SetCursor.102' \
		'export MoveCursor.103' \
		'export CheckCursor.104' \
		'export GetDriverResourceID.450' \
		'export UserRepaintDisable.500' \
		'export ValidateMode.700' \
		'import GlobalSmartPageLock KERNEL.230' \
		> $@

$(IGFX_BUILD)/igfx98_vxd.lnk: $(IGFX_SRC)/rules.mk | $(IGFX_BUILD)/dirs.stamp
	@printf '%s\n' \
		'system win_vxd dynamic' \
		'option map=$(IGFX_BUILD)/igfx98_vxd.map' \
		'option nodefaultlibs' \
		'name $(DIST)/igfx98.vxd' \
		'file $(IGFX_BUILD)/vxd_main.obj' \
		'file $(IGFX_BUILD)/vxd_fbhda.obj' \
		'file $(IGFX_BUILD)/vxd_fbhda_dd.obj' \
		'file $(IGFX_BUILD)/vxd_lib.obj' \
		'file $(IGFX_BUILD)/vxd_vesa.obj' \
		'file $(IGFX_BUILD)/vxd_gtf.obj' \
		'file $(IGFX_BUILD)/vxd_vdd.obj' \
		'file $(IGFX_BUILD)/vxd_mouse.obj' \
		'file $(IGFX_BUILD)/vxd_mtrr.obj' \
		'file $(IGFX_BUILD)/vxd_wram.obj' \
		'file $(IGFX_BUILD)/vxd_async.obj' \
		'file $(IGFX_BUILD)/vxd_terror.obj' \
		"segment '_TEXT'  PRELOAD NONDISCARDABLE" \
		"segment '_DATA'  PRELOAD NONDISCARDABLE" \
		"segment 'CONST'  PRELOAD NONDISCARDABLE" \
		"segment 'CONST2' PRELOAD NONDISCARDABLE" \
		"segment '_BSS'   PRELOAD NONDISCARDABLE" \
		'export VXD_DDB.1' \
		> $@

$(DIST)/igfx98.drv: $(IGFX_DRV_OBJS) $(IGFX_BUILD)/igfx98.res $(IGFX_BUILD)/dibeng.lib $(IGFX_BUILD)/igfx98_drv.lnk $(IGFX_SRC)/fixlink.py | dirs
	$(IGFX_WLINK) op quiet, start=DriverInit_ disable 2055 @$(IGFX_BUILD)/igfx98_drv.lnk
	$(IGFX_WRC) -q $(IGFX_BUILD)/igfx98.res $@
	$(PYTHON) $(IGFX_SRC)/fixlink.py -40 $@

$(DIST)/igfx98.vxd: $(IGFX_VXD_OBJS) $(IGFX_BUILD)/igfx98_vxd.lnk $(IGFX_SRC)/fixlink.py | dirs
	$(IGFX_WLINK) op quiet @$(IGFX_BUILD)/igfx98_vxd.lnk
	$(PYTHON) $(IGFX_SRC)/fixlink.py -vxd32 $@

# 32-bit DirectDraw 2D HAL DLL (freestanding MinGW, kernel32-only + CRT_OBJ)
$(IGFX_BUILD)/vmhal9x.o: $(IGFX_SRC)/vmhal9x.c $(IGFX_SRC)/3d_accel.h | $(IGFX_BUILD)/dirs.stamp
	$(CC) $(CFLAGS_APP) -mpreferred-stack-boundary=2 -I$(IGFX_SRC) -c $< -o $@

$(DIST)/vmhal9x.dll: $(IGFX_BUILD)/vmhal9x.o $(IGFX_SRC)/vmhal9x.def $(CRT_OBJ) tools/pe_fixup.py | dirs
	$(CC) -nostdlib -shared -Wl,--entry,_DllMain@12 -Wl,--kill-at -Wl,--enable-stdcall-fixup \
		-Wl,--image-base,0x6E800000 -Wl,--subsystem,windows:4.0 -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
		-Wl,--strip-debug $(IGFX_BUILD)/vmhal9x.o $(CRT_OBJ) $(IGFX_SRC)/vmhal9x.def -lkernel32 -o $@
	$(PYTHON) tools/pe_fixup.py --dll $@

$(EXP)/igfx98_vga.inf: $(IGFX_SRC)/igfx98_vga.inf | dirs
	cp $< $@
