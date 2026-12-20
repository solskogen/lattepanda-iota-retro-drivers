#!/usr/bin/env python3
"""verify_abi.py - Cross-checks DDraw/D3D header constants, FP/SIMD safety, and kernel stack frames."""

import glob
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

SDK_HEADERS = [
    "/usr/x86_64-w64-mingw32/include/ddraw.h",
    "/usr/x86_64-w64-mingw32/include/ddrawi.h",
    "/usr/x86_64-w64-mingw32/include/d3d.h",
    "/usr/x86_64-w64-mingw32/include/d3dcaps.h",
    "/usr/x86_64-w64-mingw32/include/d3dtypes.h",
    "/usr/x86_64-w64-mingw32/include/d3dhal.h",
    "/usr/x86_64-w64-mingw32/include/d3d8types.h",
    "/usr/x86_64-w64-mingw32/include/d3d9types.h",
    "/usr/x86_64-w64-mingw32/include/ddk/ddrawint.h",
    "/usr/x86_64-w64-mingw32/include/ddk/d3dnthal.h",
    "/usr/x86_64-w64-mingw32/include/ddk/d3dhal.h",
]

OUR_HEADERS = [
    os.path.join(ROOT, "drivers/display_igfx2k/inc/ddrawint.h"),
    os.path.join(ROOT, "drivers/display_igfx2k/inc/d3dnthal.h"),
]

PAT_EQ = re.compile(r"\b(D3D[A-Z0-9_]+|DD[A-Z0-9_]+)\s*=\s*(0x[0-9a-fA-F]+|\d+)")
PAT_DEF = re.compile(r"^\s*#\s*define\s+(D3D[A-Z0-9_]+|DD[A-Z0-9_]+)\s+\(?\s*(0x[0-9a-fA-F]+|\d+)")

FORBIDDEN_DD_CAPS_MASK = 0x08208400  # dxg.sys:0x1534f rejects these bits (incl. DDCAPS_GDI=0x400)
MAX_KERNEL_STACK_BYTES = 3072


def check_header_constants():
    sys_vals = {}
    found_sdk = 0
    for h in SDK_HEADERS:
        if not os.path.exists(h):
            continue
        found_sdk += 1
        with open(h, "r", errors="ignore") as f:
            for line in f:
                m = PAT_DEF.match(line)
                if m:
                    sys_vals.setdefault(m.group(1), int(m.group(2), 0))
                for k, v in PAT_EQ.findall(line):
                    sys_vals.setdefault(k, int(v, 0))
    if found_sdk == 0:
        raise RuntimeError("No MinGW SDK headers found to cross-check against")

    our_vals = {}
    for h in OUR_HEADERS:
        with open(h, "r") as f:
            for line in f:
                m = PAT_DEF.match(line)
                if m:
                    our_vals[m.group(1)] = int(m.group(2), 0)

    mismatches = []
    for k, v in sorted(our_vals.items()):
        if k in sys_vals and sys_vals[k] != v:
            mismatches.append((k, hex(v), hex(sys_vals[k])))
    if mismatches:
        msg = "\n".join(f"  {k}: ours={ov} sdk={sv}" for k, ov, sv in mismatches)
        raise RuntimeError(f"Header constant mismatch(es):\n{msg}")

    invariants = {
        "DDCAPS_ZBLTS": 0x00100000,
        "DDRAWISURF_HASPIXELFORMAT": 0x00002000,
        "D3DNTHAL3_VALIDATETEXTURESTAGESTATE": 0x00000004,
        "D3DNTHAL3_DRAWPRIMITIVES2": 0x00000008,
    }
    for k, exp in invariants.items():
        got = our_vals.get(k)
        if got != exp:
            raise RuntimeError(f"ABI invariant failed: {k} = {got!r}, expected {hex(exp)}")

    # Verify igfx2kd.c never sets forbidden dxg.sys ddCaps.dwCaps bits (e.g. DDCAPS_GDI)
    igfx2kd_path = os.path.join(ROOT, "drivers/display_igfx2k/igfx2kd.c")
    with open(igfx2kd_path, "r") as f:
        src = f.read()
    m = re.search(r"pHalInfo->ddCaps\.dwCaps\s*=\s*([^;]+);", src)
    if not m:
        raise RuntimeError("Could not find pHalInfo->ddCaps.dwCaps assignment in igfx2kd.c")
    expr = m.group(1)
    cap_val = 0
    for tok in expr.split("|"):
        t = tok.strip()
        if t in our_vals:
            cap_val |= our_vals[t]
        elif t in sys_vals:
            cap_val |= sys_vals[t]
        else:
            raise RuntimeError(f"Unknown cap token '{t}' in ddCaps.dwCaps = {expr}")
    if cap_val & FORBIDDEN_DD_CAPS_MASK:
        raise RuntimeError(
            f"pHalInfo->ddCaps.dwCaps ({hex(cap_val)}) sets forbidden dxg.sys bits "
            f"({hex(cap_val & FORBIDDEN_DD_CAPS_MASK)})"
        )

    print(f"  [PASS] DDraw/D3D constants ({len(our_vals)} checked, 0 mismatches; ddCaps={hex(cap_val)})")


def check_fp_safety():
    checks = [
        (
            os.path.join(ROOT, "build2k/igfx_d3d_rast.o"),
            re.compile(r"\b(xmm|mm[0-7]|fld|fst|fmul|fadd|fdiv|fsub|cvts|movss|movsd|movaps|movups)\b"),
            "no FP/SIMD instructions",
        ),
        (
            os.path.join(ROOT, "buildxp64/igfx_d3d_rast.o"),
            re.compile(
                r"\b(fld|fst|fmul|fadd|fdiv|fsub|cvts|movss|movsd|"
                r"addss|subss|mulss|divss|addsd|subsd|mulsd|divsd|"
                r"addps|subps|mulps|divps|addpd|subpd|mulpd|divpd|ucomis|comis)\b"
            ),
            "no x87/SSE FP arithmetic instructions",
        ),
    ]
    for obj, pat, desc in checks:
        if not os.path.exists(obj):
            raise RuntimeError(f"Missing object file: {obj} (run 'make win2k winxp64' first)")
        out = subprocess.check_output(["objdump", "-d", obj], text=True)
        bad = []
        for line in out.splitlines():
            if "\t" not in line:
                continue
            parts = line.split("\t")
            if len(parts) < 3:
                continue
            insn = parts[2]
            if pat.search(insn):
                bad.append(line.strip())
        if bad:
            sample = "\n".join(f"  {b}" for b in bad[:10])
            raise RuntimeError(f"FP safety violation in {os.path.relpath(obj, ROOT)}:\n{sample}")
        print(f"  [PASS] {os.path.relpath(obj, ROOT)}: {desc}")


def check_kernel_stack_frames():
    dirs = ["build", "build2k", "buildxp64"]
    re_fn = re.compile(r"^[0-9a-f]+ <([^>]+)>:")
    re_sub = re.compile(r"sub\s+\$0x([0-9a-f]+),%[re]sp")
    violations = []
    worst = (0, "", "")
    scanned = 0

    for d in dirs:
        dpath = os.path.join(ROOT, d)
        if not os.path.isdir(dpath):
            continue
        for obj in sorted(glob.glob(os.path.join(dpath, "*.o"))):
            scanned += 1
            out = subprocess.check_output(
                ["objdump", "-d", obj], text=True, stderr=subprocess.DEVNULL
            )
            fn = ""
            for line in out.splitlines():
                m = re_fn.match(line)
                if m:
                    fn = m.group(1)
                    continue
                m2 = re_sub.search(line)
                if m2:
                    sz = int(m2.group(1), 16)
                    if sz >= 0x80000000:
                        continue
                    rel = os.path.relpath(obj, ROOT)
                    if sz > worst[0]:
                        worst = (sz, rel, fn)
                    if sz >= MAX_KERNEL_STACK_BYTES:
                        violations.append((sz, rel, fn))

    if scanned == 0:
        raise RuntimeError("No kernel .o files found in build/, build2k/, buildxp64/")
    if violations:
        msg = "\n".join(f"  {sz} B  {o}: {fn}" for sz, o, fn in sorted(violations, reverse=True))
        raise RuntimeError(
            f"Kernel stack frame(s) >= {MAX_KERNEL_STACK_BYTES} B found:\n{msg}"
        )
    print(
        f"  [PASS] Kernel stack frames ({scanned} objects < {MAX_KERNEL_STACK_BYTES} B; "
        f"largest: {worst[0]} B in {worst[1]}:{worst[2]})"
    )


def main():
    print("=== ABI, FP-safety, and kernel stack-frame checks ===")
    check_header_constants()
    check_fp_safety()
    check_kernel_stack_frames()
    print("ALL ABI CHECKS PASSED")


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
