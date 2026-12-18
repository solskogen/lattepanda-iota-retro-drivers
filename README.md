# Windows 98 / 98SE Driver Pack for LattePanda Iota (Intel N150 / Alder Lake-N)

Windows 98 / 98SE drivers for all PCI, USB, and ACPI devices found on this LattePanda Iota, cross-compiled with:

- **`i686-w64-mingw32-gcc`**: 32-bit WDM, NDIS 4.0, and ScsiPort drivers (`.sys`, `.mpd`)
- **Open Watcom v2** (`/opt/watcom`): 16-bit NE display driver ([igfx98.drv](drivers/display_igfx/rules.mk)), 32-bit LE MiniVDD (`igfx98.vxd`), and 32-bit LE IOS Port Driver ([usbmsc98.pdr](drivers/usb_storage/usbmsc98.c))

Register layouts, initialization sequences, and controller protocols are adapted from the matching Linux v6.12 kernel drivers (and VMDisp9x MIT for VBE/GOP display).

> [!IMPORTANT]
> **Live Windows 98 SE QEMU testing passed for all 4 QEMU-testable driver stacks; physical LattePanda Iota hardware remains untested.**
> Static verification (`make verify`), 10/10 bare-metal i386 QEMU hardware-core tests (`make qemu-tests`), and live Windows 98 SE runs in QEMU (booted from read-only qcow2 overlays with scratch QEMU PCI/USB test HWIDs) have verified OS integration for graphics, xHCI + USB Mass Storage, HD Audio, and SDHCI MMIO initialization. Drivers with no QEMU device model (`r8168_98.sys`, `r8153_98.sys`, `rpcdc98.sys`, LPSS I2C, SPI, MEI, PMT, GPIO; and live SMBus) and real Alder Lake-N silicon quirks remain untested on physical hardware.

## What Has Been Verified

1. **Live Windows 98 SE under QEMU (`-cpu pentium3 -m 256`, read-only qcow2 overlays):**
   - **USB xHCI + BOT + IOS Port Driver ([xhci98.sys](drivers/usb_xhci/xhci98.c) + [usbsto98.sys](drivers/usb_storage/usbstor98.c) + [usbmsc98.pdr](drivers/usb_storage/usbmsc98.c)):** On `qemu-xhci` (`1B36:000D`) with SuperSpeed 5000 Mb/s `usb-storage` (`46F4:0001`), dynamically loaded `usbmsc98.pdr` without reboot, mounted FAT32 volume on `E:`, and verified live file read (`type e:\hello.txt`) and write/readback (`echo ok > e:\test.txt`).
   - **Intel HD Audio ([hda98.sys](drivers/audio_hda/hda98.c)):** On `intel-hda` (`8086:2668`) + `hda-duplex`, booted cleanly with zero BSOD, active CORB/RIRB verb ring (`49` verbs processed) and `WALCLK`, `"This device is working properly."` in Device Manager, active Speaker tray icon, and `LattePanda Iota HD Audio Wave` Playback and Recording Preferred devices in Multimedia Properties.
   - **Display VBE/GOP Driver ([igfx98.drv](drivers/display_igfx/init.c) + [igfx98.vxd](drivers/display_igfx/vxd_main.c)):** On QEMU `-vga std` (`1234:1111`), initialized 75 VBE 3.0 modes and active WRAM->LFB async blitting (`FBHDA_t`), switched resolution live via `ReEnable` from `640x480` to `1024x768` (High Color 16-bit active; 16/256/16-bit/24-bit/32-bit listed in Display Properties), and showed `"This device is working properly."` in Device Manager.
   - **eMMC SDHCI Miniport ([emmc98.mpd](drivers/emmc_sdhci/emmc98.c)):** On `sdhci-pci` (`1B36:0007`), booted cleanly with zero BSOD and programmed live SDHCI MMIO registers (`0xfebf1000`: 3.0V power, 400 kHz clock, CMD1 OCR, interrupt enables). *Caveat:* QEMU SeaBIOS INT 13h SMM hangs at POST when `-device emmc` is attached (`sd-bus` also rejects hotplug), so live Win98 SE verified controller/MMIO/CMD1 init while full 3 GiB eMMC ADMA2/PIO block R/W is covered by the bare-metal `emmc` test.
2. **Static verification (`make verify` / [tools/verify_win98.py](tools/verify_win98.py)):**
   - Every PE32 `.sys`/`.mpd` binary is validated for i386 NATIVE v4.0 headers, valid PE checksum, non-empty `.reloc`, strict DOS 8.3 binary filenames, and strict Windows 98SE export whitelists (`r8168_98.sys` imports ONLY `ndis.sys`; `emmc98.mpd` imports ONLY `scsiport.sys`; `xhci98.sys` has zero `usbd.sys` imports; all 3 USB client drivers have zero `usbd.sys` imports).
   - `igfx98.drv` is validated for NE Windows 4.00 DLL headers, module name `DISPLAY`, required GDI exports/ordinals, `KERNEL`/`DIBENG` imports, `RT_VERSION`, and in-bounds segment relocation targets.
   - `igfx98.vxd` (`IGFX98  `) and `usbmsc98.pdr` (`USBMSC98`) are validated for LE Win386 VxD headers, zero external imports, `OBJ_EXECUTABLE|OBJ_BIG` objects at base `0`, and valid Entry 1 `VXD_DDB` (`SDK=0x0400`).
   - INF files are checked for complete staged files and coverage of all 32 custom-INF HWIDs plus 2 inbox-HID HWIDs (`USB\VID_1C4F&PID_0034` and `USB\VID_05AC&PID_024F`).
3. **Bare-metal i386 QEMU hardware-core tests (`make qemu-tests` / [tests/qemu/Makefile](tests/qemu/Makefile)) — 10/10 PASS:**
   - `smoke`: Multiboot bring-up, PCI scan, TSC timing calibration.
   - `xhci`: [common/hwcore/xhci_core.c](common/hwcore/xhci_core.c) against `qemu-xhci` with a 10-device 3-tier USB hub tree (SS + FS BOT read/write + data/EP0 stall recovery, 6 HID devices + interrupt-IN cancellation, deconfigure/port reset, 286 events).
   - `bot`: [common/hwcore/usb_bot.c](common/hwcore/usb_bot.c) across 14 transport/SCSI/error-recovery/multi-LUN/MBR+superfloppy test groups.
   - `xhci_bot`: [common/hwcore/xhci_core.c](common/hwcore/xhci_core.c) wired directly to [common/hwcore/usb_bot.c](common/hwcore/usb_bot.c) (`usb_bot_ops_t`) against QEMU `qemu-xhci` with root SuperSpeed + behind-hub Full-Speed `usb-storage` drives (MBR + FAT32 partition parsing, R/W round-trip, BOT reset recovery, and multi-TD `xhci_cancel_td` regression).
   - `emmc`: [common/hwcore/sdhci_core.c](common/hwcore/sdhci_core.c) against QEMU `sdhci-pci` + 3 GiB `emmc` (`>2 GiB` LBA 5000000, multi-descriptor 5-page SG ADMA2, 64 KiB ADMA2, async IRQ, PIO fallback, Intel quirk re-init).
   - `hda` & `hda_micro`: [common/hwcore/hda_core.c](common/hwcore/hda_core.c) against QEMU `intel-hda` (`hda-duplex` and `hda-micro`: CORB/RIRB codec discovery, widget path parsing, format encoding, dB <-> amp gain/mute verification, output/input stream `LPIB` and `BCIS` interrupts).
   - `hda_alc269`: [common/hwcore/hda_core.c](common/hwcore/hda_core.c) against a mock MMIO/CORB/RIRB model of the LattePanda Iota Realtek ALC269VC (`0x10EC0269`, subsystem `0x1C6C1249`: DAC `0x02`/`0x03`, HP `0x15`, SPK `0x14`, MIC `0x18`, EAPD, and HP jack-sense unsolicited auto-mute/unmute).
   - `hda_hdmi`: [common/hwcore/hda_core.c](common/hwcore/hda_core.c) against a mock dual-codec HDA topology (`0x10EC0269` ALC269VC at CAD #0 + `0x8086281C` Intel AlderLake-P HDMI at CAD #2 with hidden pins unlocked by `0x781`, CEA-861 Audio InfoFrame DIP, ASP slot mapping, mirror format changes, and independent HP auto-mute).
   - `i801`: [common/hwcore/i801_core.c](common/hwcore/i801_core.c) against Q35 ICH9 SMBus (`8086:2930`) with QEMU `i2c-ddc` EDID EEPROM (`0x50`), `i2c-echo` (`0x52`), and absent-target (`0x33`) error reporting.

## Real Windows 98 SE Bugs Discovered & Fixed in Live Testing

1. **Strict DOS 8.3 driver binary names:** 16-bit `SETUPX.DLL` cannot copy >8.3 driver binaries; renamed 5 binaries to `usbsto98.sys`, `gpio98.sys`, `i801sm98.sys`, `ipmt98.sys`, and `rpcdc98.sys` and enforced this rule in [tools/verify_win98.py](tools/verify_win98.py).
2. **`USBD.SYS` decorated stdcall exports:** Real Win98 SE `USBD.SYS` exports `_USBD_*@N`, causing `NTKERN.VXD` Code 2 when linking `-lusbd`. Replaced `usbd.sys` imports across [usbsto98.sys](drivers/usb_storage/usbstor98.c), [r8153_98.sys](drivers/usb_r8153/r8153_98.c), and [rpcdc98.sys](drivers/usb_rp2040_cdc/rp2040cdc98.c) with pure-C URBs in [common/win98_usbd_helper.h](common/win98_usbd_helper.h).
3. **`usbmsc98.pdr` dynamic loading & IOS drive letter assignment:** `IOS.VXD` only auto-scans `*.vxd` and `*.mpd`; added a `VXDLDR_LoadDevice` (`0x00270001`) thunk in [usbstor98.c](drivers/usb_storage/usbstor98.c), `DDB_Reference_Data` + `DRP_MINIMIZE`, and `ISP_DRIVE_LETTER_PICK` (`ISP_func = 16`) in [usbmsc98.c](drivers/usb_storage/usbmsc98.c) so USB drives mount on the next free letter instead of overwriting `C:`.
4. **`emmc98.mpd` unmapped high PCI BARs in `SCSIPORT.PDR`:** Disassembly of Win98 SE `SCSIPORT.PDR` showed `ScsiPortGetDeviceBase` returns the raw physical BAR without page-table mapping; added a VMM `_MapPhysToLinear` (`0x0001006C`) thunk in [emmc98.c](drivers/emmc_sdhci/emmc98.c) (`"54C4"` uppercase PCI match) while still importing ONLY `scsiport.sys`.
5. **`hda98.sys` `SYSAUDIO` WaveCyclic topology & INF disk ID:** `SYSAUDIO(04)` faulted on zero-node pin-to-pin WaveCyclic connections; added `KSNODETYPE_DAC` / `KSNODETYPE_ADC` nodes and audio bridge pin categories in [hda98.c](drivers/audio_hda/hda98.c) and changed `hda98.inf` disk ID `1` -> `222` to avoid colliding with inbox `ks.inf`/`wdmaudio.inf`.
6. **`igfx98.drv` Open Watcom 2.0 out-of-bounds NE relocation:** `extern __based(__segname("_TEXT")) *pText` emitted an empty 3rd segment stripped by `wlink` while leaving a dangling `seg=3` relocation rejected by `KRNL386`; locked `_TEXT` via `RestoreDesktopMode`'s selector in [init.c](drivers/display_igfx/init.c) and added NE relocation bounds checking to [tools/verify_win98.py](tools/verify_win98.py).

## Can Windows 98 Run on This Board at All?

You need all of the following platform prerequisites before any driver matters:

- **CSM / legacy BIOS boot:** Windows 98 cannot boot directly via UEFI; LattePanda Iota requires a CSM shim (e.g., CSMWrap) providing INT 10h / VBE (or GOP-backed single-mode VESA) and INT 13h.
- **Boot disk via INT 13h:** The onboard eMMC controller (`8086:54C4`) is SDHCI, not IDE/AHCI. Until `emmc98.mpd` loads during protected-mode IOS init, Windows 98 accesses it via MS-DOS / INT 13h compatibility mode.
- **<= 512 MB RAM visible to Windows:** Set `MaxPhysPage=20000` in `SYSTEM.INI [386Enh]`, alongside standard fast-CPU fixes (e.g. FIX95CPU / PATCHMEM).
- **Non-ACPI installation (`setup /p i`):** Windows 98 `ACPI.SYS` dates from ACPI 1.0 and will typically fail on a modern Alder Lake-N DSDT. In non-ACPI mode `ACPI\*` nodes are not enumerated, so `gpio98.sys` (`gpioadl98.inf`) and `lpiota_acpi.inf` are unused.
- **USB takeover vs BIOS legacy emulation:** `xhci98.inf` sets `EnableXhciTakeover=00` by default (passive monitor mode) so BIOS/CSM legacy USB INT 13h emulation stays intact — required if booting `C:` from a USB drive. Setting `EnableXhciTakeover=01` (or selecting the xHCI takeover option in `lpiota98.exe`) hands xHCI over to `xhci98.sys` for full USB 3.2 root/hub enumeration and Windows 98 inbox HID (`INPUT.INF`), which should only be used when booting `C:` from internal eMMC.

## Status by Device

| Device | Driver / INF | Verification & Honest Status |
|---|---|---|
| Intel Graphics (`8086:46D4`) | `igfx98.drv` + `igfx98.vxd` + `vmhal9x.dll` ([igfx98.inf](drivers/display_igfx/igfx98.inf)) | Open Watcom VBE 2.0/3.0 + UEFI GOP DIBENG display driver & MiniVDD (adapted from VMDisp9x) paired with freestanding 32-bit DirectDraw 2D HAL ([vmhal9x.dll](drivers/display_igfx/vmhal9x.c)) + SoftGPU/OpenGL ICD hooks (native Intel Gen12 3D hardware accel is not implemented; SoftGPU/Mesa3D can be dropped in on top of `igfx98` for CPU-rendered 3D). **VBE/ReEnable verified live in Win98 SE under QEMU** (`-vga std`, `1024x768`); `vmhal9x.dll` and real N150/GOP silicon remain untested on hardware. Fallback safe INF in `dist/experimental/igfx98_vga.inf`. |
| Intel xHCI (`8086:54ED`) | [xhci98.sys](drivers/usb_xhci/xhci98.c) (`xhci98.inf`) | Monolithic Win98 xHCI 1.2 host + multi-tier hub WDM bus driver (imports no `usbd.sys`). **Verified live in Win98 SE under QEMU** (`qemu-xhci`, SuperSpeed BOT enumeration & PDO/URB dispatch) + bare-metal `xhci`, `xhci_bot`; **untested on real `8086:54ED` silicon**. |
| USB Mass Storage (`090C:1000`, `05E3:0761`, class `08/06/50`) | [usbsto98.sys](drivers/usb_storage/usbstor98.c) + [usbmsc98.pdr](drivers/usb_storage/usbmsc98.c) (`usbstor98.inf`, `lpiota_usb_periph.inf`) | BOT transport + native Win98 LE IOS Port Driver (`USBMSC98`) loaded via `VXDLDR_LoadDevice` with `ISP_DRIVE_LETTER_PICK` (no WinME `NTMAP.SYS` needed). **Verified live in Win98 SE under QEMU** (FAT32 R/W on `E:` without reboot) + bare-metal `bot`, `xhci_bot`. |
| External USB Hubs & Billboard (`05E3:0608`, `0BDA:5411/5412/5418`, `USB\Class_09`) | [lpiota_usb_periph.inf](drivers/usb_storage/lpiota_usb_periph.inf) | Bound as `NO_DRV` (`DevLoader=*CONFIGMG`) because `xhci98.sys` manages external hubs internally and avoids `usbhub.sys` conflicts. **Bare-metal 3-tier hub tree verified in QEMU** (`xhci`, `xhci_bot`); untested on Win98 + physical hubs. |
| USB HID Mouse & Keyboard (`1C4F:0034`, `05AC:024F`) | Windows 98 inbox `INPUT.INF` | Left to inbox Win98 HID drivers via `USB\Class_03&SubClass_01&Prot_01/02` compatible IDs emitted by `xhci98.sys`. |
| Intel eMMC SDHCI (`8086:54C4`) | [emmc98.mpd](drivers/emmc_sdhci/emmc98.c) (`emmc98.inf`) | 8-bit HS 50 MHz IOS SCSI miniport with 32-bit ADMA2 SG DMA + IRQ + PIO fallback (imports ONLY `scsiport.sys`; VMM `_MapPhysToLinear` BAR mapping). **Verified live in Win98 SE under QEMU** (`sdhci-pci` clean boot, live MMIO/CMD1 init; no attached QEMU `emmc` due to SeaBIOS SMM hang) + full block R/W in bare-metal `emmc`; **untested on real `8086:54C4` silicon**. |
| Intel HD Audio + ALC269VC + HDMI (`8086:54C8`) | [hda98.sys](drivers/audio_hda/hda98.c) (`hda98.inf`) | PortCls WaveCyclic + Topology with DAC/ADC nodes, dynamic widget graph DFS, working volume/mute nodes, HP jack-sense auto-mute, simultaneous secondary Intel HDMI codec (`0x8086281C`) mirroring, and Intel iGPU Display Audio (`00:02.0` PW2/ELD/N-CTS) bring-up under UEFI GOP. **Analog audio verified live in Win98 SE under QEMU** (`intel-hda` + `hda-duplex`); bare-metal `hda`, `hda_micro`, `hda_alc269`, `hda_hdmi` PASS; **HDMI output on real `8086:54C8`/`8086:46D4` silicon untested**. |
| Realtek RTL8168h GbE (`10EC:8168`) | [r8168_98.sys](drivers/ethernet_r8168/r8168_98.c) (`r8168_98.inf`) | Pure NDIS 4.0 miniport ported from Linux v6.12 `r8169` (`RTL_GIGA_MAC_VER_46`, MAC/PHY OCP, ERI, ePHY, eFuse ADC bias, CRC32 multicast; imports ONLY `ndis.sys`). Firmware patch (`rtl8168h-2.fw`) omitted. **Statically verified only (no QEMU model).** |
| Realtek RTL8153 USB GbE (`0BDA:8153`) | [r8153_98.sys](drivers/usb_r8153/r8153_98.c) (`r8153_98.inf`) | NDIS-WDM USB Ethernet miniport ported from Linux v6.12 `r8152` (Interrupt-IN + passive timer link state, CRC32 multicast, async TX/RX, zero `usbd.sys` imports). Firmware patch omitted. **Statically verified only (no QEMU model).** |
| RP2040 MicroPython CDC (`2E8A:0005`) | [rpcdc98.sys](drivers/usb_rp2040_cdc/rp2040cdc98.c) (`rp2040cdc98.inf`) | USB CDC-ACM WDM serial driver exposing `\\DosDevices\\COM5` (`\\.\COM5` Win32 serial APIs; background Bulk-IN RX ring buffer, `SERIAL_TIMEOUTS`, handflow/purge/status IOCTLs, zero `usbd.sys` imports). Not a Win98 VCOMM `.vxd` port driver. **Statically verified only.** |
| LPSS I2C, i801 SMBus, PCH SPI, MEI, PMT, GPIO | `i2cdw98.sys`, `i801sm98.sys` (`i801smb98.inf`), `spiint98.sys`, `mei98.sys`, `ipmt98.sys` (`intelpmt98.inf`), `gpio98.sys` (`gpioadl98.inf`) | WDM register/IOCTL drivers (`\\.\LPxxx0`); read-only SPI; GPIO loads in ACPI mode only. SMBus core (`i801_core.c`) **verified in bare-metal QEMU** (`i801`); remaining WDM drivers **statically verified only**. |
| Chipset, PCIe RP #7, UART, ACPI stubs | `lpiota_chipset.inf`, `lpiota_ports.inf`, `lpiota_acpi.inf` | RP #7 (`8086:54BE`) uses `DelReg` `[PCI_BRIDGE_DRV]` matching Windows 98 `MACHINE2.INF` so `PCI.VXD` natively enumerates bus 01 (`10EC:8168`); `PNP0501` binds inbox `serial.vxd`; remaining chipset/ACPI platform devices map to `NO_DRV`. |

## Building and Testing

```bash
# Build all 17 driver binaries, pack dist/lpiota98.exe, and run static verification (writes output to dist/)
make clean && make

# Run all 10 bare-metal i386 QEMU hardware-core tests
make qemu-tests
```

## Installing

### Recommended: All-in-One Installer (`dist/lpiota98.exe`)

`dist/lpiota98.exe` is a single-file, self-contained Windows 98 / 98SE GUI and CLI installer (DOS 8.3 filename, freestanding Win32 with standard `KERNEL32`/`USER32`/`GDI32`/`ADVAPI32` imports only) embedding all 17 driver binaries, 18 default INFs, and `experimental/igfx98_vga.inf`.

1. Copy `dist/lpiota98.exe` to the Windows 98 / 98SE machine and run it.
2. Leave all 7 driver groups checked (or uncheck any group you want to skip) and click **Install Drivers** (or **Extract Only** to unpack the driver pack into `%WINDIR%\LPIOTA98\`). **Enable xHCI full USB 3.2 takeover (internal eMMC boot only, NOT USB)** is unchecked by default so booting Windows 98 from a USB drive remains safe; only enable it when booting `C:` from internal eMMC. (If you previously installed full takeover on a USB-booted Windows 98 system and hit a `Disk write error` on reboot, boot Safe Mode and run the updated `lpiota98.exe` with the takeover checkbox left unchecked — it updates existing `Class\USB` registry entries back to `EnableXhciTakeover=00`.)
3. The installer pre-deploys binaries to `SYSTEM32\DRIVERS`, `SYSTEM\IOSUBSYS`, and `SYSTEM` (with `WININIT.INI` `[Rename]` fallback for locked files), stages files into `%WINDIR%\LPIOTA98\` (removing redundant `CopyFiles`/`SourceDisks*` copy prompts on staged default INFs), cleans stale `%WINDIR%\INF\OTHER\LattePanda Iota*.inf` copies, registers `%WINDIR%\LPIOTA98` in `DevicePath`/`OtherDevicePath`, flushes `DRVIDX.BIN`/`DRVDATA.BIN`, queues matching `HKLM\Enum` devices (`CONFIGFLAG_REINSTALL`), updates `EnableXhciTakeover` on existing `Class\USB` keys when the USB group is selected, writes `%WINDIR%\LPIOTA98\INSTALL.LOG`, checks `SYSTEM.INI` `[386Enh] MaxPhysPage`, and prompts to restart Windows so PnP binds the drivers cleanly on startup.

Command-line switches (case-insensitive):

- `/S` or `/SILENT`: Unattended silent install (writes `%WINDIR%\LPIOTA98\INSTALL.LOG`).
- `/NOREBOOT`: Suppress the restart prompt after installation.
- `/NOIGFX`: Exclude the `igfx98.drv` / `igfx98.vxd` display driver.
- `/XHCITAKEOVER`: Enable full `xhci98.sys` USB 3.2 takeover (`EnableXhciTakeover=01`, internal eMMC boot only; NOT USB boot).
- `/EXTRACT:<dir>`: Unpack raw INFs and binaries to `<dir>` (with `EXP\igfx98_vga.inf`) without modifying the system.
- `/?` or `/H`: Display command-line usage.

`lpiota98.exe` has been verified live in Windows 98 SE under QEMU (GUI mode, `/EXTRACT`, `/S /NOREBOOT`, and cold-boot PnP binding of `igfx98`, `xhci98`, `hda98`, and `emmc98`). Real LattePanda Iota hardware validation remains separate.

### Manual INF Installation (Fallback)

1. Copy the contents of `dist/` to the Windows 98 / 98SE machine.
2. In Device Manager, install `lpiota_chipset.inf` first so PCIe Root Port #7 enumerates `10EC:8168`.
3. Install `emmc98.inf`, `r8168_98.inf`, `hda98.inf`, `xhci98.inf`, `usbstor98.inf`, `lpiota_usb_periph.inf`, `r8153_98.inf`, `rp2040cdc98.inf`, `lpiota_ports.inf`, `igfx98.inf`, and the remaining platform INFs.
4. Keep `dist/experimental/igfx98_vga.inf` handy if you need to revert graphics to inbox 640x480 16-color VGA in Safe Mode.
