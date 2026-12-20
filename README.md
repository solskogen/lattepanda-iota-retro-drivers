# LattePanda Iota Drivers (Windows 98 SE, Windows 2000 SP4, Windows XP x86 & XP x64)

Single-file driver packs for the **LattePanda Iota** (Intel N150 / Alder Lake-N) running under **stock ReBIOS**:

- **Windows 98 / 98SE:** `dist/win98/lpiota98.exe`
- **Windows 2000 SP4 & Windows XP (32-bit, SP2/SP3):** `dist/win2k/lpiota2k.exe`
- **Windows XP Professional x64 Edition (NT 5.2, AMD64):** `dist/winxp64/lpiotaxp64.exe`

> [!IMPORTANT]
> **Real-hardware status (under stock ReBIOS):**
> - **Windows 98 SE:** Working — native-GOP display (with fast Write-Combining), HDMI audio, onboard RTL8168h Ethernet, and `lpiota98.exe`.
> - **Windows 2000 SP4:** Working — boots directly off a **USB 3.2 Gen 2 SSD (`174C:55AA`)** using `xhci2k` + `usbsto2k` + `/PREPAREBOOT`; accelerated `igfx2k.sys` + shadow-buffered `igfx2kd.dll` (4-CPU WC MTRR), HDMI audio, and `ACPI\ACPI0007` stub all verified on real hardware.
> - **Windows XP (32-bit, SP2/SP3):** Prepared to share `dist/win2k/lpiota2k.exe` (NTx86.5.1 ACPI INF filtering, NDIS 5.1 OIDs, `xhci2k.sys` SafeBoot); real-hardware XP testing pending.
> - **Windows XP x64 (NT 5.2, AMD64):** Working — verified on real 16 GB LattePanda Iota hardware under stock ReBIOS (`dist/winxp64/lpiotaxp64.exe`): accelerated `igfx2k.sys` + SSE2/XP-batched shadow `igfx2kd.dll` (~3.9 GB/s WC VRAM with `DEF_TYPE = MT_WB` preserving WB caching above 4 GiB), DirectDraw 2D HAL with virtual resolution/color-depth switching, built-in software Direct3D 7/8/9 HAL (`dxdiag` DirectDraw/Direct3D tests and fullscreen 3D screensavers working), HDMI audio with software Master Volume (`-12 dB` default), `ipmt2k.sys` Intel HWP autonomous turbo, and `ACPI\ACPI0007` stub (0% idle / ~2–6% window-drag CPU).

## Included Drivers

| Device | Windows 98 SE | Win2k / XP x86 / XP x64 | Real-Hardware Status |
|---|---|---|---|
| Intel Graphics (`8086:46D4`) | `igfx98.drv` / `igfx98.vxd` + `vmhal9x.dll` | `igfx2k.sys` + `igfx2kd.dll` | Win98: **working** · Win2k: **working (WC MTRR + shadow)** · XP x64: **working (WC + >4 GiB WB + DDraw 2D HAL + SW D3D 7/8/9 HAL + virtual 16/32-bit modes)** |
| Intel xHCI USB 3.2 (`8086:54ED`) | `xhci98.sys` | `xhci2k.sys` | Win98: QEMU tested · Win2k / XP x64: **working (USB boot)** |
| USB Mass Storage (`08/06/50`) | `usbsto98.sys` + `usbmsc98.pdr` | `usbsto2k.sys` | Win98: QEMU tested · Win2k / XP x64: **working (USB boot)** |
| USB Hubs & HID | `NO_DRV` + inbox `INPUT.INF` | `NO_DRV` + inbox `HidUsb` | Win2k / XP x64: **bound** |
| Intel eMMC SDHCI (`8086:54C4`) | `emmc98.mpd` | `emmc2k.sys` | Win98: QEMU tested · Win2k / XP x64: **bound** |
| Intel HD Audio + HDMI (`8086:54C8`) | `hda98.sys` | `hda2k.sys` | Win98: **HDMI working** · Win2k / XP x64: **HDMI working (SW Master Vol, -12 dB default)** |
| Realtek RTL8168h GbE (`10EC:8168`) | `r8168_98.sys` | `r8168_2k.sys` | Win98: **working** · Win2k / XP x64: **bound** |
| Realtek RTL8153 USB GbE (`0BDA:8153`) | `r8153_98.sys` | `r8153_2k.sys` | Win2k / XP x64: **bound** · Win98: static checks |
| RP2040 CDC Serial (`2E8A:0005`) | `rpcdc98.sys` (`COM5`) | `rpcdc2k.sys` (`COM5`) | Win2k / XP x64: **bound** · Win98: static checks |
| I2C, SMBus, SPI, MEI, PMT, GPIO | `i2cdw98`, `i801sm98`, `spiint98`, `mei98`, `ipmt98`, `gpio98` | `i2cdw2k`, `i801sm2k`, `spiint2k`, `mei2k`, `ipmt2k`, `gpio2k` | Win2k / XP x64: **bound** (`ipmt2k` enables HWP; GPIO ACPI-only) |
| Chipset & ACPI stubs | `lpiota_chipset.inf`, `lpiota_ports.inf`, `lpiota_acpi.inf` | `lpiota_chipset2k.inf`, `lpiota_acpi2k.inf` | Win2k: **working** · XP/XP x64: keeps inbox `PNP0C0C`/`PNP0C0E`, installs `ACPI0007` stub (**working on XP x64**) |

*Note:* Native Intel Gen12 3D hardware acceleration is not implemented (Win2k/XP/XP x64 use `igfx2kd.dll`'s built-in DX7-class CPU Direct3D 7/8/9 HAL; Win98 uses `vmhal9x.dll`).

## Preparing the Drive & Installing ReBIOS

In UEFI setup on the LattePanda Iota, disable **Secure Boot** and make sure **Intel VT-x** and **Intel VT-d (IOMMU)** are enabled.

Use an **MBR (`msdos`)** partition table (not GPT) with two primary partitions. **Partition order does not matter** — UEFI finds the `0xEF` partition in any slot, SeaBIOS boots whichever partition has the `boot` (active) flag, and Windows ignores `0xEF` so the OS partition still becomes `C:`. Putting the EFI partition first is recommended on a fresh disk so you can resize or reformat the OS partition later without moving it:

- **Partition 1 (`0xEF`, 64 MiB FAT32 — or 32 MiB FAT16):** EFI System Partition holding ReBIOS (64 MiB avoids `mkfs.vfat`'s FAT32 minimum-cluster warning and leaves room for optional logs).
- **Partition 2 (`0x0C`, bootable, <= 128 GiB):** OS partition (FAT32 for Windows 98 SE; NTFS or FAT32 for Windows 2000 SP4).

```bash
# Replace /dev/sdX with your target disk (ERASES ALL DATA on /dev/sdX)
sudo parted -s /dev/sdX mklabel msdos \
  mkpart primary fat32 1MiB 65MiB \
  set 1 esp on \
  mkpart primary fat32 65MiB 32833MiB \
  set 2 boot on

# Partition 1: format the EFI System Partition (type 0xEF)
sudo mkfs.vfat -F 32 -n EFI /dev/sdX1

# Partition 2: format FAT32 for Win98 SE (for Win2k SP4, let Setup format NTFS or FAT32)
sudo mkfs.vfat -F 32 -n WIN98 /dev/sdX2
```

Download `rebios.efi` (x86-64) from [ReBIOS Releases](https://github.com/ReBIOS-Project/ReBIOS/releases) and install it to `/EFI/BOOT/BOOTX64.EFI` on Partition 1:

```bash
sudo mkdir -p /mnt/efi
sudo mount /dev/sdX1 /mnt/efi
sudo mkdir -p /mnt/efi/EFI/BOOT
sudo cp rebios.efi /mnt/efi/EFI/BOOT/BOOTX64.EFI
sudo umount /mnt/efi
```

Stock ReBIOS defaults work out of the box (`boot_drive = self` boots the active OS partition automatically; an optional `rebios.ini` can sit beside `BOOTX64.EFI`). Alternatively, flash `rebios-usb.img` to a separate USB stick. Do not use Ventoy.

## How to Install Windows 98 SE

1. Attach the prepared disk to a VM (QEMU/KVM or VirtualBox) and run Part 1 of [win98-quickinstall](https://github.com/oerg866/win98-quickinstall) onto the FAT32 OS partition (**Partition 2**).
2. Copy `dist/win98/lpiota98.exe` onto the disk.
3. Move the disk to the **LattePanda Iota** and boot under **stock ReBIOS** to complete the rest of Windows 98 SE setup on real hardware.
4. Once on the desktop, run `lpiota98.exe` and reboot (`lpiota98.exe` automatically applies the `MaxPhysPage=20000` / `MaxFileCache=65536` safety limits to `SYSTEM.INI`). Leave **Enable xHCI full USB 3.2 takeover** *unchecked* if booting from USB; only enable it for internal eMMC boot.

- **CLI flags:** `/S` (`/SILENT`), `/NOREBOOT`, `/NOIGFX`, `/XHCITAKEOVER`, `/NORAMLIMIT`, `/REINSTALL`, `/EXTRACT:<dir>`, `/?` (`/H`).
- **Safe Mode VGA fallback:** `dist/win98/experimental/igfx98_vga.inf`.

## How to Install Windows 2000 SP4 / Windows XP (32-bit)

1. Attach the prepared disk (e.g. USB SSD) to a VM (QEMU/KVM or VirtualBox), select the OS partition (**Partition 2**, formatting NTFS or FAT32; leave the `0xEF` EFI partition untouched), and complete **both Part 1 (text mode) and Part 2 (GUI mode)** of Windows 2000 SP4 or Windows XP (32-bit, SP2/SP3) Setup inside the VM.
2. Inside the VM desktop, copy `dist/win2k/lpiota2k.exe` onto the disk and run:
   ```cmd
   lpiota2k.exe /PREPAREBOOT
   ```
   *(On Windows XP, click **Continue Anyway** on any unsigned-driver logo-testing prompts, or set Driver Signing to **Ignore** beforehand.)*
3. Shut down the VM, connect the disk to the **LattePanda Iota**, and boot under **stock ReBIOS**.
4. Once on the desktop on real hardware, run `lpiota2k.exe` normally to install the remaining drivers and reboot.

- **CLI flags:** `/S` (`/SILENT`), `/NOREBOOT`, `/NOIGFX`, `/XHCITAKEOVER`, `/PREPAREBOOT`, `/EXTRACT:<dir>`, `/?` (`/H`).
- **Windows XP notes:**
  - **32-bit XP (SP2/SP3):** Uses the same `dist/win2k/lpiota2k.exe` pack (no separate `dist/winxp` needed). On NT 5.1+, `lpiota_acpi2k.inf` (`[AcpiDevices.NTx86.5.1]`) and `lpiota2k.exe` automatically skip `ACPI\PNP0C0C` and `ACPI\PNP0C0E` so XP keeps its native inbox `machine.inf` drivers, while keeping the `ACPI\ACPI0007` stub (not matched by inbox `cpu.inf`).
  - **XP Professional x64 Edition (NT 5.2, AMD64):** Use the native 64-bit `dist/winxp64/lpiotaxp64.exe` installer (same `/PREPAREBOOT` workflow and CLI flags). All INFs are `NTamd64`-decorated; `lpiota_acpi2k.inf` omits `PNP0C0C`/`PNP0C0E` and includes the `ACPI\ACPI0007` stub. Windows XP x64 does not enforce Kernel Mode Code Signing (KMCS), so the unsigned x64 `.sys`/`.dll` binaries load natively.

## Building from Source

```bash
make -j4          # Build all three packs (win98, win2k, winxp64) and run static checks
make win98        # Build Windows 98 pack only
make win2k        # Build Windows 2000 SP4 / XP x86 pack only
make winxp64      # Build Windows XP x64 pack only
make host-tests   # Run host ASan+UBSan, ABI, FP-safety, and stack-frame tests
make qemu-tests   # Run bare-metal QEMU hardware-core tests (10/10)
```

Requires `i686-w64-mingw32-gcc`, `x86_64-w64-mingw32-gcc`, Open Watcom v2 (`/opt/watcom`), and Python 3.

For architecture, stock ReBIOS internals, test suite details, debugging history, and manual INF installation, see [DEVELOPMENT.md](DEVELOPMENT.md).
