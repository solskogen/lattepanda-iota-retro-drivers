#!/usr/bin/env python3
"""
fix_le_pdr.py - Post-link LE VxD/PDR object table fixup for Open Watcom wlink.

Open Watcom wlink emits non-zero object relocation base addresses (0x10000,
0x11000) and omits OBJ_EXECUTABLE (0x0004) on data objects in LE VxD outputs.
Windows 98 VXDLDR expects flat VxD objects with relocation base = 0 and
OBJ_EXECUTABLE set (matching JHRobotics/fixlink -vxd32).
"""

import struct
import sys

OBJ_EXECUTABLE = 0x0004


def fix_pdr(path: str) -> None:
    with open(path, "r+b") as f:
        data = bytearray(f.read())
        if len(data) < 0x40 or data[:2] != b"MZ":
            raise ValueError(f"{path}: invalid MZ header")
        le_off = struct.unpack_from("<I", data, 0x3C)[0]
        if le_off + 0xC4 > len(data) or data[le_off : le_off + 2] != b"LE":
            raise ValueError(f"{path}: invalid LE header at 0x{le_off:x}")
        obj_tbl_off, obj_cnt = struct.unpack_from("<II", data, le_off + 0x40)
        for i in range(obj_cnt):
            ent = le_off + obj_tbl_off + i * 24
            vsize, base, flags, pgi, pgc, rsv = struct.unpack_from("<IIIIII", data, ent)
            new_base = 0
            new_flags = flags | OBJ_EXECUTABLE
            if base != new_base or flags != new_flags:
                struct.pack_into("<IIIIII", data, ent, vsize, new_base, new_flags, pgi, pgc, rsv)
        f.seek(0)
        f.write(data)


def main() -> int:
    if len(sys.argv) != 2:
        print("Usage: fix_le_pdr.py <file.pdr>", file=sys.stderr)
        return 1
    fix_pdr(sys.argv[1])
    return 0


if __name__ == "__main__":
    sys.exit(main())
