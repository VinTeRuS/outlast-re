#!/usr/bin/env python3
"""Disassembles a function of OLGame.exe (or an extra image: --img msvcr100) by its original VA, using the Ghidra
function list for its extent. --grep TEXT prints only matching instructions with 6 lines of context before.
Usage: dis.py VA [--img NAME] [--head N] [--grep TEXT]"""
import argparse, bisect, csv, os

import capstone, pefile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ap = argparse.ArgumentParser()
ap.add_argument("va", type=lambda v: int(v, 16))
ap.add_argument("--img", default="")
ap.add_argument("--head", type=int, default=0)
ap.add_argument("--grep", default="")
a = ap.parse_args()
if a.img:
    path, csvp = os.path.expanduser(f"~/outlast-re-data/extra/{a.img}.dll"), f"{ROOT}/re/{a.img.lower()}/functions.csv"
else:
    path, csvp = os.path.expanduser("~/outlast-re-data/game/Binaries/Win32/OLGame.exe"), f"{ROOT}/re/functions.csv"
pe = pefile.PE(path, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
rows = sorted((int(r["entry"], 16), int(r["size"])) for r in csv.DictReader(open(csvp)))
starts = [s for s, _ in rows]
f, size = rows[bisect.bisect_right(starts, a.va) - 1]
ins = list(capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32).disasm(pe.get_data(f - base, size), f))
print(f"function {f:#x} size {size:#x}, {len(ins)} instructions")
show = range(len(ins))
if a.grep:
    show = sorted({k for j, i in enumerate(ins) if a.grep in f"{i.mnemonic} {i.op_str}" for k in range(max(j - 6, 0), j + 2)})
elif a.head:
    show = range(min(a.head, len(ins)))
for k in show:
    print(f"{ins[k].address:#x} {ins[k].mnemonic} {ins[k].op_str}")
