#!/usr/bin/env python3
"""
fixlink.py - Post-link fixer for Open Watcom NE (.drv) and LE (.vxd) binaries.

Implements the two Open Watcom post-link fixups from JHRobotics/fixlink (MIT-0):
  -40     Set NE header expected Windows version to 0x0400 (required so Win9x
          DIBENG enables Win9x font smoothing and national fonts; Watcom wrc
          lacks MS 16-bit RC.EXE's -40 flag).
  -vxd32  Fix Open Watcom wlink LE VxD object table entries: every VxD object
          must have OBJ_EXECUTABLE (0x0004) set and base virtual address = 0
          (flat VxD memory model).
"""

import struct
import sys

MZ_SIGN = 0x5A4D
NE_SIGN = 0x454E
LE_SIGN = 0x454C
OBJ_EXECUTABLE = 0x0004


def get_new_header_offset(data: bytes) -> int:
    if len(data) < 0x40:
        raise ValueError("File too small for MZ header")
    sig, last_bytes, blocks = struct.unpack_from("<HHH", data, 0)
    if sig != MZ_SIGN:
        raise ValueError(f"Invalid MZ signature: 0x{sig:04x}")
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if e_lfanew != 0:
        return e_lfanew
    off = blocks * 512
    if last_bytes:
        off -= 512 - last_bytes
    return off


def fix_ne_win40(path: str) -> None:
    with open(path, "r+b") as f:
        data = bytearray(f.read())
        ne_off = get_new_header_offset(data)
        if ne_off + 0x40 > len(data):
            raise ValueError("Truncated NE header")
        sig = struct.unpack_from("<H", data, ne_off)[0]
        if sig != NE_SIGN:
            raise ValueError(f"Expected NE signature at 0x{ne_off:x}, got 0x{sig:04x}")
        old_ver = struct.unpack_from("<H", data, ne_off + 0x3E)[0]
        if old_ver != 0x0400:
            struct.pack_into("<H", data, ne_off + 0x3E, 0x0400)
            f.seek(ne_off + 0x3E)
            f.write(struct.pack("<H", 0x0400))
            print(f"fixlink -40 {path}: NE.expctwinver 0x{old_ver:04X} -> 0x0400")
        else:
            print(f"fixlink -40 {path}: NE.expctwinver already 0x0400")


def fix_le_vxd32(path: str) -> None:
    with open(path, "r+b") as f:
        data = bytearray(f.read())
        le_off = get_new_header_offset(data)
        if le_off + 0xC4 > len(data):
            raise ValueError("Truncated LE header")
        sig = struct.unpack_from("<H", data, le_off)[0]
        if sig != LE_SIGN:
            raise ValueError(f"Expected LE signature at 0x{le_off:x}, got 0x{sig:04x}")
        obj_tbl_off, obj_cnt = struct.unpack_from("<II", data, le_off + 0x40)
        for i in range(obj_cnt):
            entry_off = le_off + obj_tbl_off + i * 24
            size, addr, flags, mapidx, mapsize, reserved = struct.unpack_from("<IIIIII", data, entry_off)
            new_flags = flags | OBJ_EXECUTABLE
            new_addr = 0
            if addr != new_addr or flags != new_flags:
                struct.pack_into("<IIIIII", data, entry_off, size, new_addr, new_flags, mapidx, mapsize, reserved)
                f.seek(entry_off)
                f.write(struct.pack("<IIIIII", size, new_addr, new_flags, mapidx, mapsize, reserved))
                print(
                    f"fixlink -vxd32 {path}: LE obj#{i} (addr=0x{addr:X}, flags=0x{flags:08X})"
                    f" -> (addr=0x{new_addr:X}, flags=0x{new_flags:08X})"
                )


def main() -> int:
    if len(sys.argv) != 3 or sys.argv[1] not in ("-40", "-vxd32"):
        print("Usage: fixlink.py <-40|-vxd32> <binary>", file=sys.stderr)
        return 1
    mode, path = sys.argv[1], sys.argv[2]
    try:
        if mode == "-40":
            fix_ne_win40(path)
        else:
            fix_le_vxd32(path)
    except Exception as exc:
        print(f"fixlink error on {path}: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
