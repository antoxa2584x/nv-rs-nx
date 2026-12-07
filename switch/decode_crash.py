#!/usr/bin/env python3
"""Names the crashed thread's frames in an Atmosphère crash report of nv-rs (switch/README.md).

    python3 switch/decode_crash.py target/switch/nv-rs.elf <sdmc:/atmosphere/crash_reports/....log>

An NRO started by the homebrew loader is not in the report's module list, so its load address is
found: the 4 KiB-aligned base at which every return address of the crashed thread (and the other
threads' addresses near them) sits just after a call (BL or BLR) in the ELF. The PC, LR and return
addresses are then named with devkitA64's addr2line (DEVKITPRO, default /opt/devkitpro).
"""

import os
import re
import struct
import subprocess
import sys


def load_segments(elf):
    phoff = struct.unpack_from("<Q", elf, 0x20)[0]
    phentsize, phnum = struct.unpack_from("<HH", elf, 0x36)
    loads = []
    for i in range(phnum):
        p_type, p_flags, p_offset, p_vaddr, _, p_filesz = struct.unpack_from(
            "<IIQQQQ", elf, phoff + i * phentsize
        )
        if p_type == 1:
            loads.append((p_vaddr, p_offset, p_filesz, p_flags))
    return loads


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    elf_path, report_path = sys.argv[1], sys.argv[2]
    elf = open(elf_path, "rb").read()
    report = open(report_path, encoding="utf-8", errors="replace").read()
    loads = load_segments(elf)
    code = [l for l in loads if l[3] & 1]
    end = max(v + s for v, _, s, _ in loads)

    def word_at(vaddr):
        for v, off, size, _ in code:
            if v <= vaddr < v + size - 3:
                return struct.unpack_from("<I", elf, off + vaddr - v)[0]
        return None

    def after_call(addr):
        w = word_at(addr - 4)
        return w is not None and ((w & 0xFC000000) == 0x94000000 or (w & 0xFFFFFC1F) == 0xD63F0000)

    hexes = lambda text, key: [int(a, 16) for a in re.findall(key + r":\s+([0-9a-fA-F]+)", text)]
    crashed = report.split("Thread Report:")[0]
    crashed_ras = hexes(crashed, r"ReturnAddress\[\d+\]")
    if not crashed_ras:
        sys.exit("no return addresses in the crashed thread's part of the report")
    anchor = min(crashed_ras)
    addrs = sorted({a for a in hexes(report, r"ReturnAddress\[\d+\]") if abs(a - anchor) < (1 << 28)})
    lo, hi = min(addrs), max(addrs)
    best = (0, None)
    for base in range((hi - end) // 0x1000 * 0x1000, lo + 1, 0x1000):
        if base < 0:
            continue
        score = sum(after_call(a - base) for a in addrs if 0 <= a - base < end)
        if score > best[0]:
            best = (score, base)
    score, base = best
    if base is None:
        sys.exit("no load address fits")
    print(f"nv-rs loaded at 0x{base:x} ({score} of {len(addrs)} return addresses after a call)")

    pc = hexes(crashed, "PC")[:1]
    lr = hexes(crashed, "LR")[:1]
    frames = [("pc", a) for a in pc] + [("lr", a) for a in lr] + [(f"#{i}", a) for i, a in enumerate(crashed_ras)]
    offsets = [f"0x{a - base:x}" for _, a in frames]
    tool = os.path.join(os.environ.get("DEVKITPRO", "/opt/devkitpro"), "devkitA64/bin/aarch64-none-elf-addr2line")
    out = subprocess.run([tool, "-f", "-C", "-e", elf_path, *offsets], capture_output=True, text=True).stdout
    lines = out.splitlines()
    for (name, a), off, k in zip(frames, offsets, range(0, len(lines), 2)):
        where = lines[k + 1] if k + 1 < len(lines) else "?"
        print(f"{name:>4} {off:>12}  {lines[k]}  {where}")


if __name__ == "__main__":
    main()
