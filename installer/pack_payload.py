#!/usr/bin/env python3
"""
pack_payload.py - Embeds all built LattePanda Iota Win98 drivers & INFs into
a C data module (payload_data.c / payload_data.h) for the self-contained
lpiota98.exe installer, and auto-generates the HWID -> INF matching table
directly from the staged INFs.
"""

import os
import re
import sys

# Component group bitmasks (must match installer/lpiota98.c)
GRP_CHIPSET  = 1 << 0
GRP_EMMC     = 1 << 1
GRP_USB      = 1 << 2
GRP_AUDIO    = 1 << 3
GRP_DISPLAY  = 1 << 4
GRP_NET      = 1 << 5
GRP_PLATFORM = 1 << 6

# Destination kinds (must match installer/lpiota98.c)
DEST_INF         = 0  # Stage in %WINDIR%\LPIOTA98\ only
DEST_EXP_INF     = 1  # Stage in %WINDIR%\LPIOTA98\EXP\ only
DEST_SYS_DRIVERS = 2  # Stage + pre-deploy to %WINDIR%\SYSTEM32\DRIVERS\
DEST_IOSUBSYS    = 3  # Stage + pre-deploy to %WINDIR%\SYSTEM\IOSUBSYS\
DEST_SYSTEM      = 4  # Stage + pre-deploy to %WINDIR%\SYSTEM\

# Complete manifest: (rel_path_in_dist, install_name, group_bit, dest_kind)
PAYLOAD_MANIFEST = [
    # Chipset / Ports / ACPI stubs
    ("lpiota_chipset.inf",           "lpiota_chipset.inf",     GRP_CHIPSET,  DEST_INF),
    ("lpiota_ports.inf",             "lpiota_ports.inf",       GRP_CHIPSET,  DEST_INF),
    ("lpiota_acpi.inf",              "lpiota_acpi.inf",        GRP_CHIPSET,  DEST_INF),
    # eMMC SDHCI
    ("emmc98.inf",                   "emmc98.inf",             GRP_EMMC,     DEST_INF),
    ("emmc98.mpd",                   "emmc98.mpd",             GRP_EMMC,     DEST_IOSUBSYS),
    # USB xHCI + BOT + IOS PDR + peripherals
    ("xhci98.inf",                   "xhci98.inf",             GRP_USB,      DEST_INF),
    ("xhci98.sys",                   "xhci98.sys",             GRP_USB,      DEST_SYS_DRIVERS),
    ("usbstor98.inf",                "usbstor98.inf",          GRP_USB,      DEST_INF),
    ("lpiota_usb_periph.inf",        "lpiota_usb_periph.inf",  GRP_USB,      DEST_INF),
    ("usbsto98.sys",                 "usbsto98.sys",           GRP_USB,      DEST_SYS_DRIVERS),
    ("usbmsc98.pdr",                 "usbmsc98.pdr",           GRP_USB,      DEST_IOSUBSYS),
    # Audio HDA + ALC269VC
    ("hda98.inf",                    "hda98.inf",              GRP_AUDIO,    DEST_INF),
    ("hda98.sys",                    "hda98.sys",              GRP_AUDIO,    DEST_SYS_DRIVERS),
    # Display VBE/GOP + DirectDraw 2D HAL + Safe VGA fallback INF
    ("igfx98.inf",                   "igfx98.inf",             GRP_DISPLAY,  DEST_INF),
    ("igfx98.drv",                   "igfx98.drv",             GRP_DISPLAY,  DEST_SYSTEM),
    ("igfx98.vxd",                   "igfx98.vxd",             GRP_DISPLAY,  DEST_SYSTEM),
    ("vmhal9x.dll",                  "vmhal9x.dll",            GRP_DISPLAY,  DEST_SYSTEM),
    ("experimental/igfx98_vga.inf",  "igfx98_vga.inf",         GRP_DISPLAY,  DEST_EXP_INF),
    # Networking (RTL8168h + RTL8153)
    ("r8168_98.inf",                 "r8168_98.inf",           GRP_NET,      DEST_INF),
    ("r8168_98.sys",                 "r8168_98.sys",           GRP_NET,      DEST_SYSTEM),
    ("r8153_98.inf",                 "r8153_98.inf",           GRP_NET,      DEST_INF),
    ("r8153_98.sys",                 "r8153_98.sys",           GRP_NET,      DEST_SYS_DRIVERS),
    # Platform Buses & RP2040 CDC
    ("rp2040cdc98.inf",              "rp2040cdc98.inf",        GRP_PLATFORM, DEST_INF),
    ("rpcdc98.sys",                  "rpcdc98.sys",            GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("i2cdw98.inf",                  "i2cdw98.inf",            GRP_PLATFORM, DEST_INF),
    ("i2cdw98.sys",                  "i2cdw98.sys",            GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("i801smb98.inf",                "i801smb98.inf",          GRP_PLATFORM, DEST_INF),
    ("i801sm98.sys",                 "i801sm98.sys",           GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("spiint98.inf",                 "spiint98.inf",           GRP_PLATFORM, DEST_INF),
    ("spiint98.sys",                 "spiint98.sys",           GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("mei98.inf",                    "mei98.inf",              GRP_PLATFORM, DEST_INF),
    ("mei98.sys",                    "mei98.sys",              GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("intelpmt98.inf",               "intelpmt98.inf",         GRP_PLATFORM, DEST_INF),
    ("ipmt98.sys",                   "ipmt98.sys",             GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("gpioadl98.inf",                "gpioadl98.inf",          GRP_PLATFORM, DEST_INF),
    ("gpio98.sys",                   "gpio98.sys",             GRP_PLATFORM, DEST_SYS_DRIVERS),
]

PAYLOAD_MANIFEST_WIN2K = [
    # Chipset / ACPI stubs (ordered FIRST so PCIe Root Port #7 8086:54BE enumerates bus 01)
    ("lpiota_chipset2k.inf",         "lpiota_chipset2k.inf",   GRP_CHIPSET,  DEST_INF),
    ("lpiota_acpi2k.inf",            "lpiota_acpi2k.inf",      GRP_CHIPSET,  DEST_INF),
    # eMMC SDHCI (no floppy / txtsetup.oem)
    ("emmc2k.inf",                   "emmc2k.inf",             GRP_EMMC,     DEST_INF),
    ("emmc2k.sys",                   "emmc2k.sys",             GRP_EMMC,     DEST_SYS_DRIVERS),
    # USB xHCI 1.2 + Boot BOT Mass Storage + Billboard stub
    ("xhci2k.inf",                   "xhci2k.inf",             GRP_USB,      DEST_INF),
    ("xhci2k.sys",                   "xhci2k.sys",             GRP_USB,      DEST_SYS_DRIVERS),
    ("usbsto2k.inf",                 "usbsto2k.inf",           GRP_USB,      DEST_INF),
    ("usbsto2k.sys",                 "usbsto2k.sys",           GRP_USB,      DEST_SYS_DRIVERS),
    ("lpiota_usb_periph2k.inf",      "lpiota_usb_periph2k.inf", GRP_USB,     DEST_INF),
    # Audio HDA + ALC269VC
    ("hda2k.inf",                    "hda2k.inf",              GRP_AUDIO,    DEST_INF),
    ("hda2k.sys",                    "hda2k.sys",              GRP_AUDIO,    DEST_SYS_DRIVERS),
    # Display Video Miniport + Shadow-Buffered GDI Display Driver
    ("igfx2k.inf",                   "igfx2k.inf",             GRP_DISPLAY,  DEST_INF),
    ("igfx2k.sys",                   "igfx2k.sys",             GRP_DISPLAY,  DEST_SYS_DRIVERS),
    ("igfx2kd.dll",                  "igfx2kd.dll",            GRP_DISPLAY,  DEST_SYSTEM),
    # Networking (RTL8168h + RTL8153)
    ("r8168_2k.inf",                 "r8168_2k.inf",           GRP_NET,      DEST_INF),
    ("r8168_2k.sys",                 "r8168_2k.sys",           GRP_NET,      DEST_SYS_DRIVERS),
    ("r8153_2k.inf",                 "r8153_2k.inf",           GRP_NET,      DEST_INF),
    ("r8153_2k.sys",                 "r8153_2k.sys",           GRP_NET,      DEST_SYS_DRIVERS),
    # Platform Buses & RP2040 CDC
    ("rp2040cdc2k.inf",              "rp2040cdc2k.inf",        GRP_PLATFORM, DEST_INF),
    ("rpcdc2k.sys",                  "rpcdc2k.sys",            GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("i2cdw2k.inf",                  "i2cdw2k.inf",            GRP_PLATFORM, DEST_INF),
    ("i2cdw2k.sys",                  "i2cdw2k.sys",            GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("i801smb2k.inf",                "i801smb2k.inf",          GRP_PLATFORM, DEST_INF),
    ("i801sm2k.sys",                 "i801sm2k.sys",           GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("spiint2k.inf",                 "spiint2k.inf",           GRP_PLATFORM, DEST_INF),
    ("spiint2k.sys",                 "spiint2k.sys",           GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("mei2k.inf",                    "mei2k.inf",              GRP_PLATFORM, DEST_INF),
    ("mei2k.sys",                    "mei2k.sys",              GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("intelpmt2k.inf",               "intelpmt2k.inf",         GRP_PLATFORM, DEST_INF),
    ("ipmt2k.sys",                   "ipmt2k.sys",             GRP_PLATFORM, DEST_SYS_DRIVERS),
    ("gpioadl2k.inf",                "gpioadl2k.inf",          GRP_PLATFORM, DEST_INF),
    ("gpio2k.sys",                   "gpio2k.sys",             GRP_PLATFORM, DEST_SYS_DRIVERS),
]

HWID_TOKEN_RE = re.compile(r"(?:(?:PCI|USB|ACPI|LPUSBSTOR)\\[A-Z0-9&_]+|\*PNP[0-9A-F]{4})", re.IGNORECASE)


def c_ident(name: str) -> str:
    return "g_blob_" + re.sub(r"[^A-Za-z0-9]", "_", name)


def c_str(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def extract_inf_hwids(inf_path: str) -> list[str]:
    """Extract HWIDs from model install lines (excluding [Strings] and HKR lines)."""
    hwids = []
    seen = set()
    with open(inf_path, "r", encoding="utf-8", errors="replace") as f:
        txt = f.read()
    cur_sec = ""
    for raw_line in txt.splitlines():
        in_q = False
        chars = []
        for ch in raw_line:
            if ch == '"':
                in_q = not in_q
            elif ch == ";" and not in_q:
                break
            chars.append(ch)
        st = "".join(chars).strip()
        if not st:
            continue
        if st.startswith("[") and st.endswith("]"):
            cur_sec = st[1:-1].strip().lower()
            continue
        if cur_sec == "strings" or st.upper().startswith("HKR,"):
            continue
        if "=" not in st:
            continue
        rhs = st.split("=", 1)[1]
        for tok in HWID_TOKEN_RE.findall(rhs):
            tu = tok.upper()
            if tu not in seen:
                seen.add(tu)
                hwids.append(tu)
    return hwids


def main() -> int:
    args = sys.argv[1:]
    target_os = "win98"
    if len(args) >= 2 and args[0] == "--os":
        target_os = args[1].lower()
        args = args[2:]
    if len(args) != 3 or target_os not in ("win98", "win2k", "winxp64"):
        print("Usage: pack_payload.py [--os win98|win2k|winxp64] <dist_dir> <out_h> <out_c>", file=sys.stderr)
        return 1

    dist_dir, out_h, out_c = args[0], args[1], args[2]
    manifest = PAYLOAD_MANIFEST_WIN2K if target_os in ("win2k", "winxp64") else PAYLOAD_MANIFEST
    hdr_name = os.path.basename(out_h)
    guard = re.sub(r"[^A-Za-z0-9]", "_", hdr_name).upper()
    os.makedirs(os.path.dirname(os.path.abspath(out_h)), exist_ok=True)
    os.makedirs(os.path.dirname(os.path.abspath(out_c)), exist_ok=True)

    payload_rows = []
    hwid_rows = []
    seen_hwids = set()
    total_bytes = 0

    for rel_path, install_name, group_bit, dest_kind in manifest:
        full_path = os.path.join(dist_dir, rel_path)
        if not os.path.isfile(full_path):
            print(f"pack_payload.py error: missing {full_path}", file=sys.stderr)
            return 1
        with open(full_path, "rb") as f:
            raw = f.read()
        total_bytes += len(raw)
        sym = c_ident(install_name)
        payload_rows.append((sym, install_name, group_bit, dest_kind, raw))

        if dest_kind == DEST_INF:
            for hw in extract_inf_hwids(full_path):
                if hw not in seen_hwids:
                    seen_hwids.add(hw)
                    hwid_rows.append((hw, install_name, group_bit))

    h_lines = [
        "/* Auto-generated by installer/pack_payload.py — do not edit manually. */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        "#define GRP_CHIPSET   (1u << 0)",
        "#define GRP_EMMC      (1u << 1)",
        "#define GRP_USB       (1u << 2)",
        "#define GRP_AUDIO     (1u << 3)",
        "#define GRP_DISPLAY   (1u << 4)",
        "#define GRP_NET       (1u << 5)",
        "#define GRP_PLATFORM  (1u << 6)",
        "#define GRP_ALL       0x7Fu",
        "",
        "#define DEST_INF         0u",
        "#define DEST_EXP_INF     1u",
        "#define DEST_SYS_DRIVERS 2u",
        "#define DEST_IOSUBSYS    3u",
        "#define DEST_SYSTEM      4u",
        "",
        "typedef struct PAYLOAD_ENTRY {",
        "    const char          *name;",
        "    unsigned int         group_mask;",
        "    unsigned int         dest_kind;",
        "    unsigned int         size;",
        "    const unsigned char *data;",
        "} PAYLOAD_ENTRY;",
        "",
        "typedef struct HWID_ENTRY {",
        "    const char  *hwid;",
        "    const char  *inf_name;",
        "    unsigned int group_bit;",
        "} HWID_ENTRY;",
        "",
        f"#define PAYLOAD_COUNT      {len(payload_rows)}u",
        f"#define PAYLOAD_TOTAL_SIZE {total_bytes}u",
        f"#define HWID_COUNT         {len(hwid_rows)}u",
        "",
        "extern const PAYLOAD_ENTRY g_PayloadEntries[PAYLOAD_COUNT];",
        "extern const HWID_ENTRY    g_HwidEntries[HWID_COUNT];",
        "",
        f"#endif /* {guard} */",
        "",
    ]

    with open(out_h, "w", encoding="utf-8") as fh:
        fh.write("\n".join(h_lines))

    c_lines = [
        "/* Auto-generated by installer/pack_payload.py — do not edit manually. */",
        f'#include "{hdr_name}"',
        "",
    ]
    for sym, install_name, _, _, raw in payload_rows:
        c_lines.append(f"static const unsigned char {sym}[{len(raw)}] = {{")
        for off in range(0, len(raw), 16):
            chunk = raw[off : off + 16]
            c_lines.append("    " + ",".join(f"0x{b:02x}" for b in chunk) + ",")
        c_lines.append("};")
        c_lines.append("")

    c_lines.append("const PAYLOAD_ENTRY g_PayloadEntries[PAYLOAD_COUNT] = {")
    for sym, install_name, group_bit, dest_kind, raw in payload_rows:
        c_lines.append(
            f"    {{ {c_str(install_name)}, 0x{group_bit:02x}u, {dest_kind}u, {len(raw)}u, {sym} }},"
        )
    c_lines.append("};")
    c_lines.append("")

    c_lines.append("const HWID_ENTRY g_HwidEntries[HWID_COUNT] = {")
    for hw, inf_name, group_bit in hwid_rows:
        c_lines.append(f"    {{ {c_str(hw)}, {c_str(inf_name)}, 0x{group_bit:02x}u }},")
    c_lines.append("};")
    c_lines.append("")

    with open(out_c, "w", encoding="utf-8") as fc:
        fc.write("\n".join(c_lines))

    print(f"pack_payload ({target_os}): packed {len(payload_rows)} files ({total_bytes} B), {len(hwid_rows)} HWIDs")
    return 0


if __name__ == "__main__":
    sys.exit(main())
