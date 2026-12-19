#!/usr/bin/env python3
"""
pe_fixup.py - Normalize mingw-w64 PE32 kernel driver binaries (.sys / .mpd)
for strict Windows 98 / 98SE PELDR / NTKERN.VXD / SCSIPORT.PDR compatibility.

Operations:
  1. Sets MajorOperatingSystemVersion=4, MinorOperatingSystemVersion=0
  2. Sets MajorSubsystemVersion=4, MinorSubsystemVersion=0
  3. Ensures Subsystem = IMAGE_SUBSYSTEM_NATIVE (1)
  4. Clears IMAGE_FILE_DLL (0x2000) and NX/DYNAMIC_BASE DllCharacteristics
  5. Recomputes and writes the standard PE32 image CheckSum
"""

import struct
import sys


def compute_pe_checksum(data: bytes, checksum_offset: int) -> int:
    total = 0
    orig_len = len(data)
    # Pad to even length if needed
    if orig_len & 1:
        data = data + b"\x00"
    length = len(data)

    for i in range(0, length, 2):
        if i == checksum_offset or i == checksum_offset + 2:
            continue
        word = struct.unpack_from("<H", data, i)[0]
        total += word
        total = (total & 0xFFFF) + (total >> 16)

    total = (total & 0xFFFF) + (total >> 16)
    return (total + orig_len) & 0xFFFFFFFF


def fixup_pe(path: str, gui: bool = False, dll: bool = False, native_dll: bool = False, win2k: bool = False) -> None:
    with open(path, "rb") as f:
        buf = bytearray(f.read())

    if len(buf) < 0x40 or buf[0:2] != b"MZ":
        raise ValueError(f"{path}: Not a valid MZ/PE binary")

    pe_off = struct.unpack_from("<I", buf, 0x3C)[0]
    if pe_off + 24 + 96 > len(buf) or buf[pe_off : pe_off + 4] != b"PE\x00\x00":
        raise ValueError(f"{path}: Missing or truncated PE header")

    # COFF File Header (20 bytes after PE\0\0)
    coff_off = pe_off + 4
    machine, num_sections, _, _, _, opt_size, chars = struct.unpack_from(
        "<HHIIIHH", buf, coff_off
    )
    if machine != 0x014C:
        raise ValueError(f"{path}: Expected i386 machine (0x014c), got 0x{machine:04x}")
    if (not gui or dll or native_dll) and (chars & 0x0001):
        raise ValueError(f"{path}: IMAGE_FILE_RELOCS_STRIPPED is set")
    if opt_size < 96 or pe_off + 24 + opt_size > len(buf):
        raise ValueError(f"{path}: Invalid OptionalHeader size {opt_size}")

    # Set EXECUTABLE_IMAGE (0x0002) and 32BIT_MACHINE (0x0100); keep IMAGE_FILE_DLL for --dll / --native-dll
    if dll or native_dll:
        chars |= 0x2102
    else:
        chars &= ~0x2000
        chars |= 0x0102
    struct.pack_into("<H", buf, coff_off + 18, chars)

    # Optional Header (PE32 magic 0x010B)
    opt_off = coff_off + 20
    magic = struct.unpack_from("<H", buf, opt_off)[0]
    if magic != 0x010B:
        raise ValueError(f"{path}: Expected PE32 magic 0x010b, got 0x{magic:04x}")

    ver_major = 5 if win2k else 4
    # MajorOSVersion (+40), MinorOSVersion (+42)
    struct.pack_into("<HH", buf, opt_off + 40, ver_major, 0)
    # MajorSubsystemVersion (+48), MinorSubsystemVersion (+50)
    struct.pack_into("<HH", buf, opt_off + 48, ver_major, 0)
    # Subsystem (+68) = IMAGE_SUBSYSTEM_WINDOWS_GUI (2) or IMAGE_SUBSYSTEM_NATIVE (1)
    # Note: --native-dll (kernel GDI display driver DLL) MUST stay NATIVE (1).
    subsys = 2 if (gui or (dll and not native_dll)) else 1
    struct.pack_into("<H", buf, opt_off + 68, subsys)
    # DllCharacteristics (+70) = 0 for clean Win98 PELDR loading
    struct.pack_into("<H", buf, opt_off + 70, 0)

    # Recompute PE checksum (+64 in Optional Header)
    csum_off = opt_off + 64
    struct.pack_into("<I", buf, csum_off, 0)
    csum = compute_pe_checksum(bytes(buf), csum_off)
    struct.pack_into("<I", buf, csum_off, csum)

    with open(path, "wb") as f:
        f.write(buf)


def main() -> int:
    args = sys.argv[1:]
    gui = False
    dll = False
    native_dll = False
    win2k = False
    while args and args[0].startswith("--"):
        opt = args.pop(0)
        if opt == "--gui":
            gui = True
        elif opt == "--dll":
            dll = True
        elif opt == "--native-dll":
            native_dll = True
        elif opt == "--win2k":
            win2k = True
        else:
            print(f"Unknown option: {opt}", file=sys.stderr)
            return 1
    if not args:
        print("Usage: pe_fixup.py [--gui|--dll|--native-dll] [--win2k] <binary> [...]", file=sys.stderr)
        return 1
    for path in args:
        fixup_pe(path, gui=gui, dll=dll, native_dll=native_dll, win2k=win2k)
    return 0


if __name__ == "__main__":
    sys.exit(main())
