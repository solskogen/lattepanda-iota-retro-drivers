# Development & Technical Reference

Internal architecture, stock ReBIOS integration details, test suite coverage, and hard-won debugging notes for the LattePanda Iota Windows 98 / 98SE (`dist/win98/`) and Windows 2000 SP4 (`dist/win2k/`) driver packs. For end-user installation instructions, see [README.md](README.md).

## Repository Architecture & Toolchains

Both packs share hardware cores under `common/hwcore/` and the Write-Combining MTRR solver in [common/rebios_mtrr.h](common/rebios_mtrr.h). Register layouts, initialization sequences, and controller protocols are adapted from Linux v6.12 kernel drivers (and VMDisp9x MIT for VBE/GOP display).

- **`i686-w64-mingw32-gcc`**: 32-bit WDM, NDIS 4.0, ScsiPort, and VideoPort drivers (`.sys`, `.mpd`) plus freestanding Win32 installers ([installer/lpiota98.c](installer/lpiota98.c), [installer/lpiota2k.c](installer/lpiota2k.c)).
- **Open Watcom v2** (`/opt/watcom`): Windows 98 16-bit NE display driver ([igfx98.drv](drivers/display_igfx/rules.mk)), 32-bit LE MiniVDD (`igfx98.vxd`), and 32-bit LE IOS Port Driver ([usbmsc98.pdr](drivers/usb_storage/usbmsc98.c)).
- **Per-driver build fragments:** `drivers/<dir>/rules.mk` appends to `TARGETS` / `INF_SRCS` (Win98) and `TARGETS2K` / `INF_SRCS2K` (Win2k). Additional OS targets (e.g. XP, NT4) can follow the same pattern.
- **Output layout:** Single `dist/` root with `dist/win98/` (plus `dist/win98/experimental/igfx98_vga.inf`) and `dist/win2k/`. Real per-INF targets (`DIST_INFS` / `DIST_INFS2K`) prevent unnecessary rebuilds on repeated `make` invocations.

### Build & Verification Commands

```bash
# Build both Windows 98 (dist/win98/) and Windows 2000 SP4 (dist/win2k/) packs and run static checks
make -j4

# Build individually
make win98
make win2k

# Static verification only
make verify
make verify-win2k

# All 10 bare-metal i386 QEMU hardware-core tests
make qemu-tests

# Full clean rebuild
make clean && make -j4
```

## Stock ReBIOS Integration Notes

Both driver packs assume **stock ReBIOS** is providing legacy BIOS services (UEFI GOP-backed VBE 3.0 / INT 10h and INT 13h). **Do not patch ReBIOS.**

- **Never write `00:02.0` BAR0:** Writing to Intel iGPU BAR0 trips ReBIOS's `pci_virt_watch` -> `gpu_taken = true`, which breaks direct-GOP rendering and Display Audio coordination.
- **Direct-GOP lock & ICA marker:** Under ReBIOS, both display drivers lock exclusively to the native 32 bpp BGRX GOP mode and write the `"IGFXRDIR"` ICA marker at physical `0000:04F0` (real-mode `0040:00F0`) so `hda98.sys` / `hda2k.sys` know direct-GOP is active.
- **SMP-safe Write-Combining MTRR solver:** [common/rebios_mtrr.h](common/rebios_mtrr.h) implements the 3-strategy 8-slot `MT_WC` MTRR solver. It prioritizes `DEF_TYPE = MT_WB` (Plan 3) so RAM above 4 GiB stays Write-Back on 64-bit OSes (such as XP x64), and if it falls back to `DEF_TYPE = MT_UC` (Plan 1/2), it explicitly covers physical RAM above 4 GiB from `MmGetPhysicalMemoryRanges()` as `MT_WB`. Apply to all APs first and **CPU 0 (BSP) last** so ReBIOS's `mtrr_changed()` updates EPT to `MT_WC` (~50x–150x framebuffer write speedup).
- **Windows 98 SE platform constraints:** Requires `MaxPhysPage=20000` in `SYSTEM.INI [386Enh]` (<= 512 MB RAM visible), fast-CPU/RAM patches (FIX95CPU / PATCHMEM), and non-ACPI install (`setup /p i`). `xhci98.inf` defaults to `EnableXhciTakeover=00` so ReBIOS legacy USB INT 13h emulation stays intact for USB booting; set `01` only when booting `C:` from internal eMMC.
- **Windows 2000 SP4 USB boot architecture:** Unlike Windows 98, Win2k stops using BIOS INT 13h as soon as `ntldr` hands off to `ntoskrnl.exe`. USB boot therefore requires `Start=0` `xhci2k.sys` + `usbsto2k.sys` using a custom `LPUSBSTOR\BOT` bus ID (so inbox `usbstor.inf` does not hijack the boot disk).
- **Why `lpiota_acpi2k.inf` uses `NO_DRV` (`AddService=,2`):** ReBIOS exposes ACPI 4.0+ and modern Intel namespace objects that Windows 2000 predates and has no kernel subsystem for — including 32 `ACPI\ACPI0007` Processor Objects (`P000`–`P01F`), `ACPI000C` (Processor Aggregator), `ACPI000E` (Time & Alarm), `PNP0103` (HPET), `PNP0C0C`/`PNP0C0E` (Power/Sleep button fallbacks), `INT33A1` (PEP), `INT340E` (Thermal Resources), and `INTC1099` (IPF Participant). Binding them to `NO_DRV` moves them under *System devices* with no `.sys` driver loaded and without disabling hardware. Win2k's ACPI HAL discovers and starts all real CPU cores from the **MADT (`APIC`)** table, not from `ACPI0007` PnP nodes.

## Verification & Test Coverage

### 1. Physical LattePanda Iota Hardware (Stock ReBIOS)
- **Windows 98 SE:** Native-GOP display (`igfx98.drv` + `igfx98.vxd` + WC MTRR ~50x–150x write speedup), HDMI audio (`hda98.sys`), onboard Realtek RTL8168h GbE (`r8168_98.sys`), and `dist/win98/lpiota98.exe` all verified working on real hardware.
- **Windows 2000 SP4 (USB 3.2 Gen 2 SSD boot on `174C:55AA`):**
  - Boots cleanly off the Ugreen USB 3.2 SSD (`174C:55AA`) using `xhci2k.sys` (`Start=0`) + `usbsto2k.sys` (`Start=0`, `BootFixedDisk=1`) after running `lpiota2k.exe /PREPAREBOOT` in a VM.
  - Confirmed bound in the live `SYSTEM` hive (`ControlSet001\Enum`) and `setupapi.log`: `xhci2k`, `usbsto2k`, `r8168_2k`, `hda2k`, `emmc2k`, `r8153_2k`, `rpcdc2k`, `ipmt2k`, `i801sm2k`, `spiint2k`, `mei2k`, `i2cdw2k`, and inbox `HidUsb` (keyboard + mouse).
  - *Pending re-test after latest rebuild:* `igfx2k.sys` (`5.2026.0.2`, Win2k-native `VideoPortInt10`) and `lpiota_acpi2k.inf` (`5.1.0.1`, `ACPI\ACPI0007` `NO_DRV` stub). Two non-present `PCI\VEN_80EE&DEV_BEEF` / `DEV_CAFE` entries in the hive are harmless leftover VirtualBox ghost nodes from VM setup.

### 2. Live Windows 98 SE under QEMU (`-cpu pentium3 -m 256`, read-only qcow2 overlays)
- **xHCI + BOT + IOS Port Driver (`xhci98.sys` + `usbsto98.sys` + `usbmsc98.pdr`):** On `qemu-xhci` (`1B36:000D`) with SuperSpeed `usb-storage` (`46F4:0001`), dynamically loaded `usbmsc98.pdr` without reboot, mounted FAT32 on `E:`, and verified read/write/readback.
- **Intel HD Audio (`hda98.sys`):** On `intel-hda` (`8086:2668`) + `hda-duplex`, active CORB/RIRB verb ring (`49` verbs) and `WALCLK`, clean Device Manager status, tray icon, and Wave Playback/Recording devices.
- **Display VBE/GOP (`igfx98.drv` + `igfx98.vxd`):** On `-vga std` (`1234:1111`), initialized 75 VBE 3.0 modes, async WRAM->LFB blitting (`FBHDA_t`), live `ReEnable` resolution switch (`640x480` -> `1024x768`), clean Device Manager status.
- **eMMC SDHCI (`emmc98.mpd`):** On `sdhci-pci` (`1B36:0007`), clean boot and live MMIO/CMD1 init (`3.0V`, `400 kHz`, OCR, IRQ enables). *Caveat:* QEMU SeaBIOS INT 13h SMM hangs at POST when `-device emmc` is attached; full 3 GiB ADMA2/PIO block R/W is tested in bare-metal `emmc`.
- **`lpiota98.exe`:** Verified GUI mode, `/EXTRACT`, `/S /NOREBOOT`, and cold-boot PnP binding.

### 3. Static Verification
- **Win98 ([tools/verify_win98.py](tools/verify_win98.py)):** PE32 i386 NATIVE v4.0 headers, PE checksums, `.reloc`, strict DOS 8.3 binary names, strict Win98SE import whitelists (zero `usbd.sys` imports across xHCI and all 3 USB clients; `r8168_98.sys` imports only `ndis.sys`; `emmc98.mpd` imports only `scsiport.sys`), NE 16-bit `igfx98.drv` exports/relocations, LE 32-bit `igfx98.vxd` / `usbmsc98.pdr`, `lpiota98.exe`, and 19 INFs / 32 custom + 2 inbox-HID HWIDs.
- **Win2k ([tools/verify_win2k.py](tools/verify_win2k.py)):** PE32 i386 NATIVE v5.0 headers, PE checksums, strict Win2k SP4 export whitelists (`videoprt.sys` disallows `VideoPortQueryServices`), `lpiota2k.exe`, and 17 INFs / 19 required HWIDs.
- **Freestanding codegen check:** Drivers must emit zero `__divdi3`, `__udivdi3`, `__moddi3`, `__umoddi3`, or `__chkstk` helpers.

### 4. Bare-Metal i386 QEMU Hardware-Core Tests (`make qemu-tests` / [tests/qemu/Makefile](tests/qemu/Makefile)) — 10/10 PASS
- `smoke`: Multiboot bring-up, PCI scan, TSC timing calibration.
- `xhci`: [common/hwcore/xhci_core.c](common/hwcore/xhci_core.c) against `qemu-xhci` with a 10-device 3-tier USB hub tree (SS + FS BOT R/W + stall recovery, 6 HID devices + interrupt-IN cancel, deconfigure/reset, 287 events).
- `bot`: [common/hwcore/usb_bot.c](common/hwcore/usb_bot.c) across 14 transport/SCSI/error-recovery/multi-LUN/MBR+superfloppy test groups.
- `xhci_bot`: `xhci_core.c` wired to `usb_bot.c` against `qemu-xhci` with root SuperSpeed + behind-hub Full-Speed `usb-storage` drives (MBR + FAT32, R/W, reset recovery, multi-TD cancel regression).
- `emmc`: [common/hwcore/sdhci_core.c](common/hwcore/sdhci_core.c) against `sdhci-pci` + 3 GiB `emmc` (`>2 GiB` LBA 5000000, 5-page SG ADMA2, 64 KiB ADMA2, async IRQ, PIO fallback, Intel quirk re-init).
- `hda` & `hda_micro`: [common/hwcore/hda_core.c](common/hwcore/hda_core.c) against `intel-hda` (`hda-duplex` and `hda-micro`).
- `hda_alc269`: `hda_core.c` against a mock ALC269VC (`0x10EC0269`, subsys `0x1C6C1249`, EAPD, HP jack-sense auto-mute/unmute).
- `hda_hdmi`: `hda_core.c` against a mock dual-codec topology (`0x10EC0269` CAD #0 + `0x8086281C` HDMI CAD #2, `0x781` unlock, CEA-861 InfoFrame DIP, ASP slot mapping, mirror format changes).
- `i801`: [common/hwcore/i801_core.c](common/hwcore/i801_core.c) against Q35 ICH9 SMBus (`8086:2930`) with `i2c-ddc` EDID (`0x50`), `i2c-echo` (`0x52`), and absent-target (`0x33`) error reporting.

## Bugs Discovered & Fixed (Pitfalls Not to Reintroduce)

### Windows 98 SE
1. **Strict DOS 8.3 driver binary names:** 16-bit `SETUPX.DLL` cannot copy >8.3 driver names; keep `usbsto98.sys`, `gpio98.sys`, `i801sm98.sys`, `ipmt98.sys`, and `rpcdc98.sys` (enforced by [tools/verify_win98.py](tools/verify_win98.py)).
2. **`USBD.SYS` decorated stdcall exports:** Real Win98 SE `USBD.SYS` exports `_USBD_*@N`; never link `-lusbd`. Keep pure-C URBs in [common/win98_usbd_helper.h](common/win98_usbd_helper.h).
3. **`usbmsc98.pdr` dynamic loading & drive letters:** Keep the `VXDLDR_LoadDevice` (`0x00270001`) thunk and `ISP_DRIVE_LETTER_PICK` (`ISP_func = 16`) so USB drives mount on the next free letter instead of overwriting `C:`.
4. **`emmc98.mpd` unmapped high PCI BARs in `SCSIPORT.PDR`:** Keep the VMM `_MapPhysToLinear` (`0x0001006C`) thunk while importing only `scsiport.sys`.
5. **`hda98.sys` `SYSAUDIO` WaveCyclic topology & INF disk ID / `ks.cat` prompts:** Keep `KSNODETYPE_DAC`/`KSNODETYPE_ADC` nodes, disk ID `222`, and removal of redundant `CopyFiles`/`SourceDisks*` prompts when staging default INFs in `lpiota98.exe`.
6. **`igfx98.drv` Open Watcom out-of-bounds NE relocation:** Keep `_TEXT` locked via `RestoreDesktopMode`'s selector in [drivers/display_igfx/init.c](drivers/display_igfx/init.c) and NE relocation bounds checking in [tools/verify_win98.py](tools/verify_win98.py).
7. **ReBIOS direct-GOP, HDMI audio & WC MTRR speedup:** Never write `00:02.0` BAR0 (`gpu_taken`), keep the `"IGFXRDIR"` ICA marker at `0040:00F0`, and apply the 8-slot `MT_WC` MTRR plan across all active CPUs ending on CPU 0 (BSP) last.

### Windows 2000 SP4
1. **`setupdd.sys` drops F6 drivers for absent PCI controllers:** In a VM without the target PCI controller, text-mode F6 PnP drivers are discarded (hence `lpiota2k_f6.img` was removed). Use `/PREPAREBOOT` in [installer/lpiota2k.c](installer/lpiota2k.c) to pre-stage `xhci2k`, `usbsto2k`, and `emmc2k` as `Start=0` + `CriticalDeviceDatabase` before moving the disk to real hardware.
2. **USB 3.2 Gen 2 SSD (`174C:55AA`) boot compatibility:** Keep the 5-second post-`HCRST` USB 3.x link-training poll loop in [drivers/usb_xhci/xhci98.c](drivers/usb_xhci/xhci98.c), custom `LPUSBSTOR\BOT` device ID, exact 32-byte Win2k `STORAGE_ADAPTER_DESCRIPTOR`, `BootFixedDisk=1` RMB masking, paging-safe `PsCreateSystemThread` worker, and 2-second SSD spin-up retry in [drivers/usb_storage/usbstor2k.c](drivers/usb_storage/usbstor2k.c).
3. **32× "Unknown device" (`ACPI\ACPI0007`):** Keep `ACPI\ACPI0007` (`NO_DRV`, `"ACPI Processor Object"`) in [drivers/chipset/lpiota_acpi2k.inf](drivers/chipset/lpiota_acpi2k.inf) (pending hardware re-test).
4. **`igfx2k.sys` Problem Code 10 (`CM_PROB_FAILED_START`):** Real Win2k SP4 `videoprt.sys` only implements `VideoPortQueryServices` for AGP (`1`) and I2C (`2`) — `VideoPortServicesInt10` (`4`) was added in Windows XP and fails with `0x57`. Keep [drivers/display_igfx2k/igfx2k.c](drivers/display_igfx2k/igfx2k.c) on Win2k-native `VideoPortInt10` with:
   - `ConfigInfo->VdmPhysicalVideoMemoryAddress = 0xA0000` / `VdmPhysicalVideoMemoryLength = 0x20000` (required or Win2k skips CSRSS VDM init).
   - VBE probing deferred to `Igfx2kInitialize` (with lazy `igfx_ensure_probed` fallback in `Igfx2kStartIO`).
   - VDM low-memory buffers at `0x4000` / `0x4200` accessed via `VideoPortReadRegisterBufferUchar` / `VideoPortWriteRegisterBufferUchar` (auto-attaches to `CsrProcess` for `< 0x100000`).
   - Physical `0x04F0` mapped via `VideoPortGetDeviceBase` for the ICA marker (do not write to VDM page 0).
   - ReBIOS detection via VBE `OemStringPtr` / `OemVendorNamePtr` plus `0xC0000..0xF0000` ROM scan.
   - `MapVramSize` cap (min 16 MiB or `max_mem` aligned to 1 MiB, fallback to `FrameBytes` aligned to 64 KiB) to protect Win2k's 32-bit System PTE pool while keeping full `VramSize` for the WC MTRR solver.

## Detailed Device & Driver Reference

| Device | Win98 SE Source / INF | Win2k SP4 Source / INF | Technical Notes |
|---|---|---|---|
| Intel Graphics (`8086:46D4`) | `igfx98.drv` + `igfx98.vxd` + `vmhal9x.dll` ([igfx98.inf](drivers/display_igfx/igfx98.inf)) | [igfx2k.c](drivers/display_igfx2k/igfx2k.c) ([igfx2k.inf](drivers/display_igfx2k/igfx2k.inf)) + inbox `framebuf.dll` | Win98: VBE/GOP DIBENG + 2D DirectDraw HAL ([vmhal9x.c](drivers/display_igfx/vmhal9x.c)), no native Gen12 3D HW accel; fallback `dist/win98/experimental/igfx98_vga.inf`. Win2k: VideoPort miniport; pending re-test. |
| Intel xHCI (`8086:54ED`) | [xhci98.c](drivers/usb_xhci/xhci98.c) (`xhci98.inf`) | `xhci2k.sys` (`xhci2k.inf`, shared source) | Monolithic xHCI 1.2 host + multi-tier hub bus driver (zero `usbd.sys` imports). Win2k adds `Start=0`, `BootUsbStorage` -> `LPUSBSTOR\BOT`, `IRP_MN_DEVICE_USAGE_NOTIFICATION`, 5 s post-`HCRST` poll. |
| USB Mass Storage (`090C:1000`, `05E3:0761`, `174C:55AA`, class `08/06/50`) | [usbstor98.c](drivers/usb_storage/usbstor98.c) + [usbmsc98.c](drivers/usb_storage/usbmsc98.c) (`usbstor98.inf`) | [usbstor2k.c](drivers/usb_storage/usbstor2k.c) ([usbsto2k.inf](drivers/usb_storage/usbsto2k.inf)) | Shared [common/hwcore/usb_bot.c](common/hwcore/usb_bot.c). Win98 uses LE IOS PDR; Win2k uses boot-start WDM SCSI port with `PsCreateSystemThread` worker. |
| External USB Hubs & Billboard (`05E3:0608`, `0BDA:5411/5412/5418`, `USB\Class_09`) | [lpiota_usb_periph.inf](drivers/usb_storage/lpiota_usb_periph.inf) | `lpiota_usb_periph2k.inf` | `NO_DRV` stubs (`xhci98`/`xhci2k` manage external hubs internally). |
| USB HID Keyboard & Mouse (`1C4F:0034`, `05AC:024F`, etc.) | Inbox `INPUT.INF` | Inbox `HidUsb` | Bound via compatible IDs emitted by `xhci98`/`xhci2k`. |
| Intel eMMC SDHCI (`8086:54C4`) | [emmc98.c](drivers/emmc_sdhci/emmc98.c) (`emmc98.inf`) | `emmc2k.sys` (`emmc2k.inf`) | 8-bit HS 50 MHz SCSI miniport (ADMA2 SG DMA + IRQ + PIO fallback, imports only `scsiport.sys`). |
| Intel HD Audio + ALC269VC + HDMI (`8086:54C8`) | [hda98.c](drivers/audio_hda/hda98.c) (`hda98.inf`) | `hda2k.sys` (`hda2k.inf`) | PortCls WaveCyclic + Topology, ALC269VC jack-sense auto-mute, secondary Intel HDMI (`0x8086281C`) mirroring. |
| Realtek RTL8168h GbE (`10EC:8168`) | [r8168_98.c](drivers/ethernet_r8168/r8168_98.c) (`r8168_98.inf`) | `r8168_2k.sys` (`r8168_2k.inf`) | NDIS 4.0 miniport (imports only `ndis.sys` on Win98; `ndis.sys` + `hal.dll` on Win2k). |
| Realtek RTL8153 USB GbE (`0BDA:8153`) | [r8153_98.c](drivers/usb_r8153/r8153_98.c) (`r8153_98.inf`) | `r8153_2k.sys` (`r8153_2k.inf`) | NDIS-WDM USB Ethernet miniport (zero `usbd.sys` imports). |
| RP2040 MicroPython CDC (`2E8A:0005`) | [rp2040cdc98.c](drivers/usb_rp2040_cdc/rp2040cdc98.c) (`rp2040cdc98.inf`) | `rpcdc2k.sys` (`rp2040cdc2k.inf`) | USB CDC-ACM WDM serial driver exposing `\\.\COM5` (zero `usbd.sys` imports). |
| LPSS I2C, i801 SMBus, PCH SPI, MEI, PMT, GPIO | `i2cdw98.sys`, `i801sm98.sys`, `spiint98.sys`, `mei98.sys`, `ipmt98.sys`, `gpio98.sys` | `i2cdw2k.sys`, `i801sm2k.sys`, `spiint2k.sys`, `mei2k.sys`, `ipmt2k.sys`, `gpio2k.sys` | WDM register/IOCTL drivers (`\\.\LPxxx0`); read-only SPI; SMBus core tested in QEMU (`i801`). |
| Chipset, PCIe RP #7 (`8086:54BE`), UART, ACPI stubs | `lpiota_chipset.inf`, `lpiota_ports.inf`, `lpiota_acpi.inf` | `lpiota_chipset2k.inf`, [lpiota_acpi2k.inf](drivers/chipset/lpiota_acpi2k.inf) | RP #7 delegates to inbox PCI bridge driver to enumerate `10EC:8168`. `lpiota_acpi2k.inf` binds modern ACPI objects (incl. 32× `ACPI\ACPI0007`) to `NO_DRV`. |

## Manual INF Installation (Fallback)

- **Windows 98 SE:** Copy `dist/win98/` to the machine, install `lpiota_chipset.inf` first, then the remaining INFs. Keep `dist/win98/experimental/igfx98_vga.inf` to revert to 640×480 16-color VGA in Safe Mode.
- **Windows 2000 SP4:** Copy `dist/win2k/` to the machine, install `lpiota_chipset2k.inf` first, then the remaining INFs.

## Installer & Repository Constraints

- Do **not** modify `common/lib/libportcls.a`, `common/win98_portcls.def`, `drivers/usb_r8153/r8153_98.inf`, or any external `ReBIOS` source tree.
- `lpiota98.exe` / `lpiota2k.exe` are freestanding Win32 apps with zero CRT DLL dependencies.
