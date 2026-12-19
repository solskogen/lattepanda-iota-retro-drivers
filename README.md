# LattePanda Iota Drivers (Windows 98 SE & Windows 2000 SP4)

Single-file driver packs for the **LattePanda Iota** (Intel N150 / Alder Lake-N) running under **stock ReBIOS**:

- **Windows 98 / 98SE:** `dist/win98/lpiota98.exe`
- **Windows 2000 SP4:** `dist/win2k/lpiota2k.exe`

> [!IMPORTANT]
> **Real-hardware status (under stock ReBIOS):**
> - **Windows 98 SE:** Working — native-GOP display (with fast Write-Combining), HDMI audio, onboard RTL8168h Ethernet, and `lpiota98.exe`.
> - **Windows 2000 SP4:** Boots directly off a **USB 3.2 Gen 2 SSD (`174C:55AA`)** using `xhci2k` + `usbsto2k` + `/PREPAREBOOT`; all core PCI/USB drivers install cleanly. **Pending re-test:** `igfx2k.sys` display driver (Code 10 fix) and `ACPI\ACPI0007` stub (clears 32 "Unknown device" entries).

## Included Drivers

| Device | Windows 98 SE | Windows 2000 SP4 | Real-Hardware Status |
|---|---|---|---|
| Intel Graphics (`8086:46D4`) | `igfx98.drv` / `igfx98.vxd` + `vmhal9x.dll` | `igfx2k.sys` + inbox `framebuf.dll` | Win98: **working** · Win2k: **pending re-test** |
| Intel xHCI USB 3.2 (`8086:54ED`) | `xhci98.sys` | `xhci2k.sys` | Win98: QEMU tested · Win2k: **working (USB boot)** |
| USB Mass Storage (`08/06/50`) | `usbsto98.sys` + `usbmsc98.pdr` | `usbsto2k.sys` | Win98: QEMU tested · Win2k: **working (USB boot)** |
| USB Hubs & HID | `NO_DRV` + inbox `INPUT.INF` | `NO_DRV` + inbox `HidUsb` | Win2k: **bound** |
| Intel eMMC SDHCI (`8086:54C4`) | `emmc98.mpd` | `emmc2k.sys` | Win98: QEMU tested · Win2k: **bound** |
| Intel HD Audio + HDMI (`8086:54C8`) | `hda98.sys` | `hda2k.sys` | Win98: **HDMI working** · Win2k: **bound** |
| Realtek RTL8168h GbE (`10EC:8168`) | `r8168_98.sys` | `r8168_2k.sys` | Win98: **working** · Win2k: **bound** |
| Realtek RTL8153 USB GbE (`0BDA:8153`) | `r8153_98.sys` | `r8153_2k.sys` | Win2k: **bound** · Win98: static checks |
| RP2040 CDC Serial (`2E8A:0005`) | `rpcdc98.sys` (`COM5`) | `rpcdc2k.sys` (`COM5`) | Win2k: **bound** · Win98: static checks |
| I2C, SMBus, SPI, MEI, PMT, GPIO | `i2cdw98`, `i801sm98`, `spiint98`, `mei98`, `ipmt98`, `gpio98` | `i2cdw2k`, `i801sm2k`, `spiint2k`, `mei2k`, `ipmt2k`, `gpio2k` | Win2k: **bound** (except ACPI-only GPIO) |
| Chipset & ACPI stubs | `lpiota_chipset.inf`, `lpiota_ports.inf`, `lpiota_acpi.inf` | `lpiota_chipset2k.inf`, `lpiota_acpi2k.inf` | Win2k `ACPI0007` stub: **pending re-test** |

*Note:* Native Intel Gen12 3D hardware acceleration is not implemented.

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

## How to Install Windows 2000 SP4

1. Attach the prepared disk (e.g. USB SSD) to a VM (QEMU/KVM or VirtualBox), select the OS partition (**Partition 2**, formatting NTFS or FAT32; leave the `0xEF` EFI partition untouched), and complete **both Part 1 (text mode) and Part 2 (GUI mode)** of Windows 2000 SP4 Setup inside the VM.
2. Inside the VM desktop, copy `dist/win2k/lpiota2k.exe` onto the disk and run:
   ```cmd
   lpiota2k.exe /PREPAREBOOT
   ```
3. Shut down the VM, connect the disk to the **LattePanda Iota**, and boot under **stock ReBIOS**.
4. Once on the desktop on real hardware, run `lpiota2k.exe` normally to install the remaining drivers and reboot.

- **CLI flags:** `/S` (`/SILENT`), `/NOREBOOT`, `/NOIGFX`, `/XHCITAKEOVER`, `/PREPAREBOOT`, `/EXTRACT:<dir>`, `/?` (`/H`).

## Building from Source

```bash
make -j4          # Build both packs and run static checks
make win98        # Build Windows 98 pack only
make win2k        # Build Windows 2000 SP4 pack only
make qemu-tests   # Run bare-metal QEMU hardware-core tests (10/10)
```

Requires `i686-w64-mingw32-gcc`, Open Watcom v2 (`/opt/watcom`), and Python 3.

For architecture, stock ReBIOS internals, test suite details, debugging history, and manual INF installation, see [DEVELOPMENT.md](DEVELOPMENT.md).
