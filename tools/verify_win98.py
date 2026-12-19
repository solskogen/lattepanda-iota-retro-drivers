#!/usr/bin/env python3
"""
verify_win98.py - Strict Windows 98 / 98SE Binary & INF Validator
Verifies:
  - Every PE32 driver (.sys, .mpd):
      * i386 machine, PE32 format, NATIVE subsystem, OS/Subsys v4.0
      * Valid PE checksum, non-empty .reloc section, non-zero entry point
      * Every imported DLL & symbol is in the strict Windows 98SE WDM 1.0 / NDIS /
        PortCls / ScsiPort / USBD export whitelist (NO XP-only APIs, NO msvcrt/kernel32!)
  - 16-bit NE display driver (.drv):
      * Valid MZ+NE headers, Windows 4.00 target, DLL flag, DISPLAY module name,
        required Win98 GDI exports+ordinals, Win98 module imports, VERSIONINFO
  - 32-bit LE MiniVDD / IOS Port Driver (.vxd, .pdr):
      * Valid MZ+LE headers, VxD module flags, zero imports, OBJ_EXECUTABLE|OBJ_BIG
        with base=0, valid Entry Table ordinal 1 DDB (SDK=0x0400, DDB_Name, Control)
  - INF files:
      * Every referenced driver file (including igfx98.inf drv/minivdd) exists in dist/win98/
      * Every hardware PCI/USB/ACPI ID present on this LattePanda Iota is covered
"""

import glob
import os
import re
import struct
import sys

# Strict Windows 98 / 98SE kernel export whitelists (verified against real Win98 SE binaries)
WIN98_WHITELIST = {
    "ntoskrnl.exe": {
        # Pool & Memory
        "ExAllocatePool",
        "ExFreePool",
        "MmMapIoSpace",
        "MmUnmapIoSpace",
        "MmAllocateContiguousMemory",
        "MmFreeContiguousMemory",
        "MmGetPhysicalAddress",
        "MmMapLockedPages",
        # I/O Manager & PnP
        "IoCreateDevice",
        "IoDeleteDevice",
        "IoCreateSymbolicLink",
        "IoDeleteSymbolicLink",
        "IoAttachDeviceToDeviceStack",
        "IoDetachDevice",
        "IoBuildDeviceIoControlRequest",
        "IoAllocateIrp",
        "IoFreeIrp",
        "IoCancelIrp",
        "ObfReferenceObject",
        "IoConnectInterrupt",
        "IoDisconnectInterrupt",
        "IoInvalidateDeviceRelations",
        "IoOpenDeviceRegistryKey",
        "IoReleaseCancelSpinLock",
        "IofCallDriver",
        "IofCompleteRequest",
        # Power
        "PoCallDriver",
        "PoStartNextPowerIrp",
        "PoSetPowerState",
        # Kernel Sync / DPC / Timers
        "KeInitializeEvent",
        "KeSetEvent",
        "KeClearEvent",
        "KeWaitForSingleObject",
        "KeInitializeSpinLock",
        "KeInitializeDpc",
        "KeInsertQueueDpc",
        "KeRemoveQueueDpc",
        "KeInitializeTimer",
        "KeSetTimerEx",
        "KeCancelTimer",
        "KeDelayExecutionThread",
        "KeQuerySystemTime",
        "KeInitializeMutex",
        "KeReleaseMutex",
        # Executive & RTL & Registry
        "ExQueueWorkItem",
        "RtlInitUnicodeString",
        "RtlCompareMemory",
        "ZwClose",
        "ZwQueryValueKey",
    },
    "hal.dll": {
        "KeStallExecutionProcessor",
        "KfAcquireSpinLock",
        "KfReleaseSpinLock",
        "KeGetCurrentIrql",
    },
    "ndis.sys": {
        "NdisInitializeWrapper",
        "NdisTerminateWrapper",
        "NdisMRegisterMiniport",
        "NdisMSetAttributesEx",
        "NdisMMapIoSpace",
        "NdisMUnmapIoSpace",
        "NdisMRegisterInterrupt",
        "NdisMDeregisterInterrupt",
        "NdisMAllocateSharedMemory",
        "NdisMFreeSharedMemory",
        "NdisMAllocateMapRegisters",
        "NdisMFreeMapRegisters",
        "NdisMQueryAdapterResources",
        "NdisMInitializeTimer",
        "NdisMSetPeriodicTimer",
        "NdisMCancelTimer",
        "NdisMSleep",
        "NdisAllocateMemory",
        "NdisFreeMemory",
        "NdisAllocateSpinLock",
        "NdisFreeSpinLock",
        "NdisAcquireSpinLock",
        "NdisReleaseSpinLock",
        "NdisDprAcquireSpinLock",
        "NdisDprReleaseSpinLock",
        "NdisQueryBuffer",
        "NdisReadPciSlotInformation",
        "NdisWritePciSlotInformation",
        "NdisOpenConfiguration",
        "NdisCloseConfiguration",
        "NdisReadNetworkAddress",
        "NdisMGetDeviceProperty",
        "NdisMSendComplete",
        "NdisMSendResourcesAvailable",
        "NdisMIndicateStatus",
        "NdisMIndicateStatusComplete",
        "NdisMRegisterAdapterShutdownHandler",
        "NdisMDeregisterAdapterShutdownHandler",
    },
    "portcls.sys": {
        "PcInitializeAdapterDriver",
        "PcAddAdapterDevice",
        "PcNewPort",
        "PcNewInterruptSync",
        "PcNewServiceGroup",
        "PcRegisterSubdevice",
        "PcRegisterPhysicalConnection",
    },
    "scsiport.sys": {
        "ScsiPortInitialize",
        "ScsiPortNotification",
        "ScsiPortGetDeviceBase",
        "ScsiPortGetPhysicalAddress",
        "ScsiPortGetUncachedExtension",
        "ScsiPortGetBusData",
        "ScsiPortSetBusDataByOffset",
        "ScsiPortStallExecution",
        "ScsiPortMoveMemory",
        "ScsiPortCompleteRequest",
    },
}


WIN98_USER_WHITELIST = {
    "kernel32.dll": {
        "CloseHandle",
        "CopyFileA",
        "CreateDirectoryA",
        "CreateFileA",
        "CreateProcessA",
        "DeleteFileA",
        "DeviceIoControl",
        "DisableThreadLibraryCalls",
        "ExitProcess",
        "FindClose",
        "FindFirstFileA",
        "FindNextFileA",
        "GetCommandLineA",
        "GetFileSize",
        "GetLastError",
        "GetModuleHandleA",
        "GetPrivateProfileStringA",
        "GetShortPathNameA",
        "GetTickCount",
        "GetWindowsDirectoryA",
        "MoveFileA",
        "SetErrorMode",
        "SetFileAttributesA",
        "Sleep",
        "WaitForSingleObject",
        "WriteFile",
        "WritePrivateProfileStringA",
        "lstrlenA",
        "lstrcmpiA",
    },
    "user32.dll": {
        "CreateWindowExA",
        "DefWindowProcA",
        "DestroyWindow",
        "DispatchMessageA",
        "EnableWindow",
        "ExitWindowsEx",
        "GetDlgItem",
        "GetMessageA",
        "GetSysColor",
        "GetSysColorBrush",
        "GetSystemMetrics",
        "IsDialogMessageA",
        "LoadCursorA",
        "LoadIconA",
        "MessageBoxA",
        "PeekMessageA",
        "PostQuitMessage",
        "RegisterClassA",
        "SendMessageA",
        "SetFocus",
        "SetWindowTextA",
        "ShowWindow",
        "TranslateMessage",
        "UpdateWindow",
    },
    "gdi32.dll": {
        "GetStockObject",
        "SetBkColor",
        "SetBkMode",
    },
    "advapi32.dll": {
        "RegCloseKey",
        "RegCreateKeyExA",
        "RegDeleteValueA",
        "RegEnumKeyExA",
        "RegOpenKeyExA",
        "RegQueryValueExA",
        "RegSetValueExA",
    },
}


def compute_pe_checksum(data: bytes, checksum_offset: int) -> int:
    total = 0
    orig_len = len(data)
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


def rva_to_off(rva, sections):
    for vaddr, vsize, raw_off, raw_size in sections:
        if vaddr <= rva < vaddr + max(vsize, raw_size):
            return raw_off + (rva - vaddr)
    return None


def read_cstr(data, off):
    end = data.find(b"\x00", off)
    if end < 0:
        return ""
    return data[off:end].decode("ascii", errors="replace")


def _verify_pe_common(path, whitelist, expected_subsys, subsys_label, require_relocs, tag, expect_dll=False):
    errors = []
    with open(path, "rb") as f:
        data = f.read()

    if len(data) < 0x100 or data[:2] != b"MZ":
        return [f"{path}: Invalid MZ header"]

    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off : pe_off + 4] != b"PE\x00\x00":
        return [f"{path}: Missing PE signature"]

    coff_off = pe_off + 4
    machine, nsec, _, _, _, opt_size, chars = struct.unpack_from("<HHIIIHH", data, coff_off)
    if machine != 0x014C:
        errors.append(f"Machine 0x{machine:04x} != i386")
    if require_relocs and (chars & 0x0001):
        errors.append("IMAGE_FILE_RELOCS_STRIPPED is set (Win98 requires .reloc)")
    if expect_dll:
        if not (chars & 0x2000):
            errors.append("IMAGE_FILE_DLL is not set on DLL")
    elif chars & 0x2000:
        errors.append("IMAGE_FILE_DLL is set on binary")

    opt_off = coff_off + 20
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != 0x010B:
        errors.append(f"Not PE32 (magic=0x{magic:04x})")

    entry_rva = struct.unpack_from("<I", data, opt_off + 16)[0]
    if entry_rva == 0:
        errors.append("Entry point RVA is 0")

    os_maj, os_min = struct.unpack_from("<HH", data, opt_off + 40)
    sub_maj, sub_min = struct.unpack_from("<HH", data, opt_off + 48)
    csum = struct.unpack_from("<I", data, opt_off + 64)[0]
    subsys = struct.unpack_from("<H", data, opt_off + 68)[0]
    dll_chars = struct.unpack_from("<H", data, opt_off + 70)[0]

    if (os_maj, os_min) != (4, 0) or (sub_maj, sub_min) != (4, 0):
        errors.append(f"OS/Subsys version ({os_maj}.{os_min}/{sub_maj}.{sub_min}) != 4.0")
    if subsys != expected_subsys:
        errors.append(f"Subsystem {subsys} != {subsys_label} ({expected_subsys})")
    if dll_chars != 0:
        errors.append(f"DllCharacteristics 0x{dll_chars:04x} != 0")
    expected_csum = compute_pe_checksum(data, opt_off + 64)
    if csum == 0:
        errors.append("PE checksum is 0")
    elif csum != expected_csum:
        errors.append(f"PE checksum mismatch: header=0x{csum:08x} expected=0x{expected_csum:08x}")

    # Data directories
    dd_off = opt_off + 96
    exp_rva, exp_size = struct.unpack_from("<II", data, dd_off)
    imp_rva, imp_size = struct.unpack_from("<II", data, dd_off + 8)
    reloc_rva, reloc_size = struct.unpack_from("<II", data, dd_off + 40)
    if imp_rva == 0 or imp_size == 0:
        errors.append("Missing import directory")
    if require_relocs and (reloc_rva == 0 or reloc_size == 0):
        errors.append("Missing base relocation table (.reloc)")

    # Sections
    sec_off = opt_off + opt_size
    sections = []
    for i in range(nsec):
        so = sec_off + i * 40
        vsize, vaddr, raw_size, raw_off = struct.unpack_from("<IIII", data, so + 8)
        sections.append((vaddr, vsize, raw_off, raw_size))

    imports_summary = {}
    if imp_rva and imp_size:
        ioff = rva_to_off(imp_rva, sections)
        if ioff is None:
            errors.append("Cannot map import directory RVA")
        else:
            while ioff + 20 <= len(data):
                oft, ts, fwd, name_rva, ft = struct.unpack_from("<IIIII", data, ioff)
                if name_rva == 0 and ft == 0:
                    break
                dll_off = rva_to_off(name_rva, sections)
                if dll_off is None:
                    errors.append(f"Cannot map import DLL name RVA 0x{name_rva:x}")
                    break
                dll_name = read_cstr(data, dll_off).lower()
                allowed = whitelist.get(dll_name)
                if allowed is None:
                    errors.append(f"Forbidden DLL import for Win98: {dll_name}")
                thunk_rva = oft if oft else ft
                toff = rva_to_off(thunk_rva, sections)
                if toff is None:
                    errors.append(f"Cannot map import thunk RVA 0x{thunk_rva:x} for {dll_name}")
                    break
                syms = []
                while toff + 4 <= len(data):
                    val = struct.unpack_from("<I", data, toff)[0]
                    if val == 0:
                        break
                    if val & 0x80000000:
                        ord_num = val & 0xFFFF
                        syms.append(f"ord#{ord_num}")
                        errors.append(f"Ordinal import not allowed for Win98: {dll_name}!ord#{ord_num}")
                    else:
                        hoff = rva_to_off(val, sections)
                        if hoff is None or hoff + 2 >= len(data):
                            errors.append(f"Cannot map import hint/name RVA 0x{val:x} for {dll_name}")
                            break
                        sym = read_cstr(data, hoff + 2)
                        syms.append(sym)
                        if allowed is not None and sym not in allowed:
                            errors.append(f"Non-Win98 import {dll_name}!{sym}")
                    toff += 4
                imports_summary[dll_name] = imports_summary.get(dll_name, 0) + len(syms)
                ioff += 20

    if not require_relocs:
        if not errors:
            imp_str = ", ".join(f"{k}({v})" for k, v in sorted(imports_summary.items()))
            print(f"  [PASS {tag}] {os.path.basename(path):18s} {len(data):6d} B  csum=0x{csum:08x}  imports: {imp_str}")
        return errors

    # Strict per-driver isolation checks
    bname = os.path.basename(path).lower()
    if bname == "r8168_98.sys" and set(imports_summary.keys()) != {"ndis.sys"}:
        errors.append(f"Pure NDIS miniport must import ONLY ndis.sys, got {sorted(imports_summary.keys())}")
    if bname == "emmc98.mpd" and set(imports_summary.keys()) != {"scsiport.sys"}:
        errors.append(f"IOS SCSI miniport must import ONLY scsiport.sys, got {sorted(imports_summary.keys())}")
    if bname == "xhci98.sys" and "usbd.sys" in imports_summary:
        errors.append(f"xHCI monolithic bus driver must have zero usbd.sys imports, got {sorted(imports_summary.keys())}")

    if bname == "vmhal9x.dll":
        if exp_rva == 0 or exp_size == 0:
            errors.append("vmhal9x.dll missing export directory")
        else:
            eoff = rva_to_off(exp_rva, sections)
            if eoff is None or eoff + 40 > len(data):
                errors.append("Cannot map vmhal9x.dll export directory RVA")
            else:
                num_names = struct.unpack_from("<I", data, eoff + 24)[0]
                names_rva = struct.unpack_from("<I", data, eoff + 32)[0]
                noff = rva_to_off(names_rva, sections)
                exp_names = []
                if noff is not None:
                    for ni in range(num_names):
                        srva = struct.unpack_from("<I", data, noff + ni * 4)[0]
                        soff = rva_to_off(srva, sections)
                        if soff is not None:
                            exp_names.append(read_cstr(data, soff))
                if "DriverInit" not in exp_names:
                    errors.append(f"vmhal9x.dll missing undecorated DriverInit export (got {exp_names})")

    if not errors:
        imp_str = ", ".join(f"{k}({v})" for k, v in sorted(imports_summary.items()))
        print(f"  [PASS {tag}] {os.path.basename(path):18s} {len(data):6d} B  csum=0x{csum:08x}  imports: {imp_str}")
    return errors


def verify_pe(path):
    return _verify_pe_common(path, WIN98_WHITELIST, 1, "NATIVE", True, "PE32")


def verify_dll(path):
    return _verify_pe_common(path, WIN98_USER_WHITELIST, 2, "WINDOWS_GUI", True, "DLL32", expect_dll=True)


def verify_exe(path):
    return _verify_pe_common(path, WIN98_USER_WHITELIST, 2, "WINDOWS_GUI", False, "EXE32")


REQUIRED_DISPLAY_EXPORTS = {
    "BITBLT": 1,
    "CONTROL": 3,
    "DISABLE": 4,
    "ENABLE": 5,
    "REENABLE": 31,
    "INQUIRE": 101,
    "SETCURSOR": 102,
    "MOVECURSOR": 103,
    "CHECKCURSOR": 104,
    "GETDRIVERRESOURCEID": 450,
    "USERREPAINTDISABLE": 500,
    "VALIDATEMODE": 700,
}

ALLOWED_NE_IMPORTS = {"KERNEL", "DIBENG", "GDI", "USER", "KEYBOARD"}


def _read_ne_name_table(data, start, limit):
    entries = []
    pos = start
    while pos < limit and pos < len(data):
        ln = data[pos]
        if ln == 0:
            break
        if pos + 1 + ln + 2 > len(data):
            break
        name = data[pos + 1 : pos + 1 + ln].decode("ascii", errors="replace")
        ordv = struct.unpack_from("<H", data, pos + 1 + ln)[0]
        entries.append((name, ordv))
        pos += 1 + ln + 2
    return entries


def verify_ne(path):
    errors = []
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 0x80 or data[:2] != b"MZ":
        return [f"{path}: Invalid MZ header"]
    ne_off = struct.unpack_from("<I", data, 0x3C)[0]
    if ne_off + 0x40 > len(data) or data[ne_off : ne_off + 2] != b"NE":
        return [f"{path}: Missing NE signature"]

    mod_flags = struct.unpack_from("<H", data, ne_off + 0x0C)[0]
    seg_cnt = struct.unpack_from("<H", data, ne_off + 0x1C)[0]
    modref_cnt = struct.unpack_from("<H", data, ne_off + 0x1E)[0]
    nres_size = struct.unpack_from("<H", data, ne_off + 0x20)[0]
    seg_tbl_off, res_tbl_off, rname_tbl_off, modref_tbl_off, imp_tbl_off = struct.unpack_from(
        "<HHHHH", data, ne_off + 0x22
    )
    nres_off = struct.unpack_from("<I", data, ne_off + 0x2C)[0]
    align_shift = struct.unpack_from("<H", data, ne_off + 0x32)[0]
    target_os = data[ne_off + 0x36]
    exp_win_ver = struct.unpack_from("<H", data, ne_off + 0x3E)[0]

    if target_os != 2:
        errors.append(f"NE TargetOS={target_os} != Windows (2)")
    if exp_win_ver != 0x0400:
        errors.append(f"NE ExpectedWinVer=0x{exp_win_ver:04x} != 0x0400")
    if not (mod_flags & 0x8000):
        errors.append(f"NE ModFlags=0x{mod_flags:04x} missing DLL/driver bit (0x8000)")
    if seg_cnt < 2:
        errors.append("NE must have CODE and DGROUP segments")

    rel_cnt = 0
    for seg_idx in range(seg_cnt):
        seg_sec, seg_len, seg_flags, _ = struct.unpack_from(
            "<HHHH", data, ne_off + seg_tbl_off + seg_idx * 8
        )
        seg_num = seg_idx + 1
        if not (seg_flags & 0x0100):
            if seg_num == 1:
                errors.append("NE Segment 1 missing RELOCINFO (0x0100) for DGROUP/DIBENG fixups")
            continue
        actual_seg_len = 65536 if seg_len == 0 else seg_len
        seg_rel_off = (seg_sec << align_shift) + actual_seg_len
        if seg_rel_off + 2 > len(data):
            errors.append(f"NE Segment {seg_num} relocation offset 0x{seg_rel_off:x} out of bounds")
            continue
        seg_rel_cnt = struct.unpack_from("<H", data, seg_rel_off)[0]
        if seg_num == 1:
            rel_cnt = seg_rel_cnt
            if rel_cnt < 30:
                errors.append(f"NE Segment 1 relocation count too low ({rel_cnt})")
        if seg_rel_off + 2 + seg_rel_cnt * 8 > len(data):
            errors.append(f"NE Segment {seg_num} relocation table truncated")
            continue
        for r in range(seg_rel_cnt):
            _, rflags, roff, p1, _ = struct.unpack_from("<BBHHH", data, seg_rel_off + 2 + r * 8)
            if (rflags & 0x03) == 0:  # INTERNALREF
                if p1 == 0 or (p1 != 0xFF and p1 > seg_cnt):
                    errors.append(
                        f"NE Segment {seg_num} reloc #{r} at 0x{roff:04x} references invalid segment {p1} (seg_cnt={seg_cnt})"
                    )

    # Resident & Nonresident Name Tables
    rnames = _read_ne_name_table(data, ne_off + rname_tbl_off, ne_off + modref_tbl_off)
    mod_names = [n for n, o in rnames if o == 0]
    if not mod_names or mod_names[0].upper() != "DISPLAY":
        errors.append(f"NE Resident Names ordinal 0 is {mod_names!r}, expected 'DISPLAY'")

    nnames = _read_ne_name_table(data, nres_off, nres_off + nres_size) if nres_off else []
    exports = {}
    for name, ordv in rnames + nnames:
        if ordv != 0:
            exports[name.upper()] = ordv

    for req_name, req_ord in REQUIRED_DISPLAY_EXPORTS.items():
        got_ord = exports.get(req_name)
        if got_ord is None:
            errors.append(f"NE missing required DISPLAY export '{req_name}@{req_ord}'")
        elif got_ord != req_ord:
            errors.append(f"NE export '{req_name}' has ordinal {got_ord}, expected {req_ord}")

    # Module Reference & Imported Names Table
    imports = []
    for i in range(modref_cnt):
        imp_off = struct.unpack_from("<H", data, ne_off + modref_tbl_off + i * 2)[0]
        abs_imp = ne_off + imp_tbl_off + imp_off
        if abs_imp >= len(data):
            errors.append(f"NE modref[{i}] out of bounds")
            continue
        ln = data[abs_imp]
        mod = data[abs_imp + 1 : abs_imp + 1 + ln].decode("ascii", errors="replace").upper()
        imports.append(mod)
        if mod not in ALLOWED_NE_IMPORTS:
            errors.append(f"NE forbidden import module '{mod}' (allowed: {sorted(ALLOWED_NE_IMPORTS)})")
    if "DIBENG" not in imports:
        errors.append(f"NE DISPLAY driver does not import DIBENG (imports={imports})")

    # Resource Table (verify VERSIONINFO 0x8010 present)
    rtypes = set()
    res_pos = ne_off + res_tbl_off + 2  # skip rscAlignShift
    while res_pos + 8 <= ne_off + rname_tbl_off:
        rt = struct.unpack_from("<H", data, res_pos)[0]
        if rt == 0:
            break
        rc = struct.unpack_from("<H", data, res_pos + 2)[0]
        rtypes.add(rt)
        res_pos += 8 + rc * 12
    if 0x8010 not in rtypes:
        errors.append("NE Resource Table missing RT_VERSION (0x8010)")

    if not errors:
        print(
            f"  [PASS NE16] {os.path.basename(path):18s} {len(data):6d} B  "
            f"segs={seg_cnt}  exports={len(exports)}  imports={','.join(imports)}  "
            f"relocs={rel_cnt}  winver=0x{exp_win_ver:04x}"
        )
    return errors


EXPECTED_LE_DDB_NAMES = {
    "igfx98.vxd": b"IGFX98  ",
    "usbmsc98.pdr": b"USBMSC98",
}


def verify_le(path):
    errors = []
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 0x100 or data[:2] != b"MZ":
        return [f"{path}: Invalid MZ header"]
    le_off = struct.unpack_from("<I", data, 0x3C)[0]
    if le_off + 0x88 > len(data) or data[le_off : le_off + 2] != b"LE":
        return [f"{path}: Missing LE signature"]

    os_type = struct.unpack_from("<H", data, le_off + 0x0A)[0]
    mod_flags = struct.unpack_from("<I", data, le_off + 0x10)[0]
    page_sz = struct.unpack_from("<I", data, le_off + 0x28)[0]
    obj_off = struct.unpack_from("<I", data, le_off + 0x40)[0]
    obj_cnt = struct.unpack_from("<I", data, le_off + 0x44)[0]
    pmap_off = struct.unpack_from("<I", data, le_off + 0x48)[0]
    ent_off = struct.unpack_from("<I", data, le_off + 0x5C)[0]
    fpag_off = struct.unpack_from("<I", data, le_off + 0x68)[0]
    imp_cnt = struct.unpack_from("<I", data, le_off + 0x74)[0]
    dp_off = struct.unpack_from("<I", data, le_off + 0x80)[0]

    if os_type != 4:
        errors.append(f"LE OS type {os_type} != Windows 386 (4)")
    if not (mod_flags & 0x00020000):
        errors.append(f"LE module flags 0x{mod_flags:08x} missing VxD flag (0x00020000)")
    if imp_cnt != 0:
        errors.append(f"LE module must have 0 imports (got {imp_cnt})")
    if obj_cnt < 1:
        errors.append("LE module has no objects")
    if page_sz == 0:
        errors.append("LE page size is 0")

    # Object Table checks
    objs = []
    for i in range(obj_cnt):
        o_pos = le_off + obj_off + i * 24
        if o_pos + 24 > len(data):
            errors.append(f"LE object[{i+1}] out of bounds")
            break
        vs, base, fl, pidx, pcnt, _ = struct.unpack_from("<IIIIII", data, o_pos)
        objs.append((vs, base, fl, pidx, pcnt))
        if base != 0:
            errors.append(f"LE object[{i+1}] relocation base 0x{base:08x} != 0")
        if not (fl & 0x0004):
            errors.append(f"LE object[{i+1}] flags 0x{fl:08x} missing OBJ_EXECUTABLE (0x0004)")
        if not (fl & 0x2000):
            errors.append(f"LE object[{i+1}] flags 0x{fl:08x} missing OBJ_BIG (0x2000)")

    # Entry Table ordinal 1 -> VXD_DDB resolution
    ddb_name_str = "?"
    if not errors and objs:
        epos = le_off + ent_off
        if epos + 9 > len(data):
            errors.append("LE Entry Table truncated")
        else:
            cnt, etype = struct.unpack_from("<BB", data, epos)
            eobj = struct.unpack_from("<H", data, epos + 2)[0]
            efl, eoff = struct.unpack_from("<BI", data, epos + 4)
            if cnt < 1 or etype != 3:
                errors.append(f"LE Entry 1 bundle cnt={cnt} type={etype} != ENTRY32 (3)")
            elif not (1 <= eobj <= len(objs)):
                errors.append(f"LE Entry 1 object={eobj} out of range (1..{len(objs)})")
            elif not (efl & 0x01):
                errors.append(f"LE Entry 1 flags=0x{efl:02x} missing exported bit")
            else:
                _, _, _, pidx, _ = objs[eobj - 1]
                rel_page = eoff // page_sz
                in_page = eoff % page_sz
                pm_idx0 = (pidx - 1) + rel_page
                pm_entry = le_off + pmap_off + pm_idx0 * 4
                if pm_entry + 4 > len(data):
                    errors.append("LE Object Page Map entry out of bounds")
                else:
                    b0, b1, b2, _ = data[pm_entry : pm_entry + 4]
                    phys_page = ((b1 << 8) | b2) if b0 == 0 else struct.unpack_from("<H", data, pm_entry)[0]
                    ddb_off = dp_off + (phys_page - 1) * page_sz + in_page
                    if phys_page == 0 or ddb_off + 28 > len(data):
                        errors.append(f"LE DDB file offset 0x{ddb_off:x} out of bounds")
                    else:
                        ddb_sdk = struct.unpack_from("<H", data, ddb_off + 4)[0]
                        ddb_name = data[ddb_off + 12 : ddb_off + 20]
                        ddb_ctrl = struct.unpack_from("<I", data, ddb_off + 24)[0]
                        ddb_name_str = ddb_name.decode("ascii", errors="replace")
                        if ddb_sdk != 0x0400:
                            errors.append(f"LE DDB_SDK_Version 0x{ddb_sdk:04x} != 0x0400")
                        expected_name = EXPECTED_LE_DDB_NAMES.get(os.path.basename(path).lower())
                        if expected_name is not None:
                            if ddb_name != expected_name:
                                errors.append(f"LE DDB_Name {ddb_name!r} != {expected_name!r}")
                        elif any(b < 0x20 or b > 0x7E for b in ddb_name):
                            errors.append(f"LE DDB_Name non-printable: {ddb_name!r}")

                        # DDB_Control_Proc may be 0 on disk when the proc is at offset 0 of
                        # Object 1 and relocated at load time by an LE fixup record.
                        has_page_fixup = False
                        fp_entry = le_off + fpag_off + pm_idx0 * 4
                        if fp_entry + 8 <= len(data):
                            fp0, fp1 = struct.unpack_from("<II", data, fp_entry)
                            has_page_fixup = fp1 > fp0
                        if ddb_ctrl == 0 and not has_page_fixup:
                            errors.append("LE DDB_Control_Proc is 0 with no page fixups")

    if not errors:
        print(
            f"  [PASS LE32] {os.path.basename(path):18s} {len(data):6d} B  "
            f"objs={obj_cnt}  DDB='{ddb_name_str}'  flags=0x{mod_flags:08x}"
        )
    return errors


REQUIRED_HWIDS = [
    # PCI devices on LattePanda Iota
    "PCI\\VEN_8086&DEV_461C",
    "PCI\\VEN_8086&DEV_46D4",
    "PCI\\VEN_8086&DEV_467D",
    "PCI\\VEN_8086&DEV_54ED",
    "PCI\\VEN_8086&DEV_54EF",
    "PCI\\VEN_8086&DEV_54E8",
    "PCI\\VEN_8086&DEV_54E0",
    "PCI\\VEN_8086&DEV_54C4",
    "PCI\\VEN_8086&DEV_54BE",
    "PCI\\VEN_8086&DEV_5481",
    "PCI\\VEN_8086&DEV_54C8",
    "PCI\\VEN_8086&DEV_54A3",
    "PCI\\VEN_8086&DEV_54A4",
    "PCI\\VEN_10EC&DEV_8168",
    # USB devices currently attached (custom INFs)
    "USB\\VID_0BDA&PID_8153",
    "USB\\VID_2E8A&PID_0005",
    "USB\\VID_090C&PID_1000",
    "USB\\VID_05E3&PID_0761",
    "USB\\VID_05E3&PID_0608",
    "USB\\VID_0BDA&PID_5412",
    "USB\\VID_0BDA&PID_5411",
    "USB\\VID_0BDA&PID_5418",
    # ACPI devices
    "ACPI\\INTC1057",
    "ACPI\\INT33A1",
    "ACPI\\INT340E",
    "ACPI\\INTC1099",
    "ACPI\\PNP0103",
    "ACPI\\PNP0501",
    "ACPI\\PNP0C0C",
    "ACPI\\PNP0C0E",
    "ACPI\\ACPI000C",
    "ACPI\\ACPI000E",
]

# USB HID mouse/keyboard are bound directly by Windows 98 inbox INPUT.INF via the
# USB\Class_03&SubClass_01&Prot_01/02 compatible IDs emitted by xhci98.sys.
INBOX_COVERED_HWIDS = [
    "USB\\VID_1C4F&PID_0034",
    "USB\\VID_05AC&PID_024F",
]


INBOX_DRIVER_FILES = {"serial.vxd"}

HWID_RE = re.compile(r"\b(?:PCI|USB|ACPI)\\[A-Z0-9&_]+", re.IGNORECASE)
DOS_83_PART_RE = re.compile(r"^[A-Za-z0-9_$~-]+$")


def is_valid_dos_83(filename: str) -> bool:
    """Windows 98 16-bit SETUPX.DLL requires copied driver filenames to fit DOS 8.3."""
    base = os.path.basename(filename)
    if base.count(".") != 1:
        return False
    stem, ext = base.split(".", 1)
    if not (1 <= len(stem) <= 8 and 1 <= len(ext) <= 3):
        return False
    return bool(DOS_83_PART_RE.match(stem) and DOS_83_PART_RE.match(ext))


def verify_infs(dist_dir):
    """Check every INF (recursively) references files present in its own directory;
    HWID coverage is computed from the top-level (default install) INFs only."""
    errors = []
    top_infs = sorted(glob.glob(os.path.join(dist_dir, "*.inf")))
    all_infs = sorted(glob.glob(os.path.join(dist_dir, "**", "*.inf"), recursive=True))
    if not top_infs:
        return [f"No INF files found in {dist_dir}"]

    top_files = {f.lower() for f in os.listdir(dist_dir)}
    top_hwids = {}  # hwid_upper -> list of rel inf paths
    top_mfgs = {}   # mfg_lower -> set of rel inf paths
    for inf in all_infs:
        inf_dir = os.path.dirname(inf)
        rel_inf = os.path.relpath(inf, dist_dir)
        is_top = inf in top_infs
        local_files = {f.lower() for f in os.listdir(inf_dir)}
        with open(inf, "r", encoding="utf-8", errors="replace") as f:
            txt = f.read()
        cur_sec = ""
        raw_mfgs = []
        strings_map = {}
        for raw_line in txt.splitlines():
            # Strip ; comments (respecting quotes)
            in_q = False
            clean_chars = []
            for ch in raw_line:
                if ch == '"':
                    in_q = not in_q
                elif ch == ";" and not in_q:
                    break
                clean_chars.append(ch)
            st = "".join(clean_chars).strip()
            if not st:
                continue
            if st.startswith("[") and st.endswith("]"):
                cur_sec = st[1:-1].strip().lower()
                continue
            if cur_sec == "sourcedisksfiles" and "=" in st:
                fname = st.split("=")[0].strip().strip('"').lower()
                if fname:
                    if not is_valid_dos_83(fname):
                        errors.append(f"{rel_inf}: [SourceDisksFiles] entry '{fname}' violates DOS 8.3")
                    if fname not in local_files:
                        errors.append(f"{rel_inf}: Missing staged file '{fname}'")
            if is_top:
                if cur_sec == "manufacturer" and "=" in st:
                    lhs = st.split("=", 1)[0].strip().strip('"')
                    if lhs:
                        raw_mfgs.append(lhs)
                if cur_sec == "strings" and "=" in st:
                    k, v = st.split("=", 1)
                    strings_map[k.strip().lower()] = v.strip().strip('"')
                m = re.match(r"^HKR,DEFAULT,(?:drv|minivdd),,([^,\s]+)", st, flags=re.IGNORECASE)
                if m:
                    ref = m.group(1).strip().strip('"').lower()
                    if ref:
                        if not is_valid_dos_83(ref):
                            errors.append(f"{rel_inf}: HKR,DEFAULT reference '{ref}' violates DOS 8.3")
                        if ref not in top_files:
                            errors.append(f"{rel_inf}: HKR,DEFAULT references missing '{ref}' in {dist_dir}")
                m_drv = re.match(r'^HKR,,(?:NTMPDriver|PortDriver),,\s*"?([^"\r\n]+)"?', st, flags=re.IGNORECASE)
                if m_drv:
                    for part in m_drv.group(1).split(","):
                        ref = part.strip().strip('"').lower()
                        if ref:
                            if not is_valid_dos_83(ref):
                                errors.append(f"{rel_inf}: Driver entry '{ref}' violates DOS 8.3")
                            if ref not in top_files and ref not in INBOX_DRIVER_FILES:
                                errors.append(f"{rel_inf}: Driver entry references missing '{ref}' in {dist_dir}")
                # Collect HWIDs from non-[Strings] sections (and exclude HKR,Ndi,DeviceID informational lines)
                if cur_sec != "strings" and not st.upper().startswith("HKR,"):
                    for hwid in HWID_RE.findall(st):
                        hu = hwid.upper()
                        top_hwids.setdefault(hu, set()).add(rel_inf)

        if is_top:
            for mfg_tok in raw_mfgs:
                if mfg_tok.startswith("%") and mfg_tok.endswith("%") and len(mfg_tok) > 2:
                    resolved = strings_map.get(mfg_tok[1:-1].lower(), mfg_tok)
                else:
                    resolved = mfg_tok
                top_mfgs.setdefault(resolved.strip().lower(), set()).add(rel_inf)

    for mfg, infs in sorted(top_mfgs.items()):
        if len(infs) > 1:
            errors.append(f"Duplicate [Manufacturer] string '{mfg}' across default INFs: {sorted(infs)}")

    for hu, infs in sorted(top_hwids.items()):
        if len(infs) > 1:
            errors.append(f"Duplicate HWID claim for {hu} across default INFs: {sorted(infs)}")

    for hwid in REQUIRED_HWIDS:
        if hwid.upper() not in top_hwids:
            errors.append(f"Hardware ID NOT covered by any default INF: {hwid}")

    for hwid in INBOX_COVERED_HWIDS:
        if hwid.upper() in top_hwids:
            errors.append(f"Inbox HID HWID {hwid} should not be overridden by a custom top-level INF")

    if not errors:
        print(
            f"  [PASS INFs] {len(all_infs)} INF files validated ({len(top_infs)} default); "
            f"{len(REQUIRED_HWIDS)} custom HWIDs + {len(INBOX_COVERED_HWIDS)} inbox-HID HWIDs covered"
        )
    return errors


def main():
    if len(sys.argv) != 2:
        print("Usage: verify_win98.py <dist_dir>", file=sys.stderr)
        return 1

    dist_dir = sys.argv[1]
    all_errors = []

    print("=== Verifying Windows 98 / 98SE Driver Pack ===")
    pe_paths = sorted(
        glob.glob(os.path.join(dist_dir, "**", "*.sys"), recursive=True)
        + glob.glob(os.path.join(dist_dir, "**", "*.mpd"), recursive=True)
    )
    for path in pe_paths:
        if not is_valid_dos_83(path):
            all_errors.append(f"{os.path.basename(path)}: Binary filename violates strict DOS 8.3")
        errs = verify_pe(path)
        for e in errs:
            all_errors.append(f"{os.path.basename(path)}: {e}")

    for path in sorted(glob.glob(os.path.join(dist_dir, "**", "*.drv"), recursive=True)):
        if not is_valid_dos_83(path):
            all_errors.append(f"{os.path.basename(path)}: Binary filename violates strict DOS 8.3")
        errs = verify_ne(path)
        for e in errs:
            all_errors.append(f"{os.path.basename(path)}: {e}")

    le_paths = sorted(
        glob.glob(os.path.join(dist_dir, "**", "*.vxd"), recursive=True)
        + glob.glob(os.path.join(dist_dir, "**", "*.pdr"), recursive=True)
    )
    for path in le_paths:
        if not is_valid_dos_83(path):
            all_errors.append(f"{os.path.basename(path)}: Binary filename violates strict DOS 8.3")
        errs = verify_le(path)
        for e in errs:
            all_errors.append(f"{os.path.basename(path)}: {e}")

    for path in sorted(glob.glob(os.path.join(dist_dir, "**", "*.exe"), recursive=True)):
        if not is_valid_dos_83(path):
            all_errors.append(f"{os.path.basename(path)}: Binary filename violates strict DOS 8.3")
        errs = verify_exe(path)
        for e in errs:
            all_errors.append(f"{os.path.basename(path)}: {e}")

    for path in sorted(glob.glob(os.path.join(dist_dir, "**", "*.dll"), recursive=True)):
        if not is_valid_dos_83(path):
            all_errors.append(f"{os.path.basename(path)}: Binary filename violates strict DOS 8.3")
        errs = verify_dll(path)
        for e in errs:
            all_errors.append(f"{os.path.basename(path)}: {e}")

    all_errors.extend(verify_infs(dist_dir))

    if all_errors:
        print("\nVERIFICATION FAILED:")
        for e in all_errors:
            print(f"  [FAIL] {e}")
        return 1

    print("\nALL STATIC CHECKS PASSED (binary format, Win98 import whitelist, INF/HWID coverage).")
    print("NOTE: Static checks complete; see README.md for live Win98 SE QEMU and bare-metal test status.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
