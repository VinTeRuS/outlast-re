#!/usr/bin/env python3
"""Strings (UTF-16 or ASCII) that a function of OLGame.exe references through immediates: ini sections and keys,
error texts. Usage: fnstrings.py VA"""
import bisect, csv, os, sys

import capstone, pefile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
pe = pefile.PE(os.path.expanduser("~/outlast-re-data/game/Binaries/Win32/OLGame.exe"), fast_load=True)
img, base = pe.get_memory_mapped_image(), pe.OPTIONAL_HEADER.ImageBase
rows = sorted((int(r["entry"], 16), int(r["size"])) for r in csv.DictReader(open(f"{ROOT}/re/functions.csv")))
va = int(sys.argv[1], 16)
f, size = rows[bisect.bisect_right([s for s, _ in rows], va) - 1]


def text(a):
    o = a - base
    if not 0 <= o < len(img) - 4:
        return None
    w = img[o:o + 400].decode("utf-16-le", "ignore").split("\0")[0]
    if len(w) >= 3 and all(32 <= ord(ch) < 127 for ch in w):
        return "L" + repr(w)
    s = img[o:o + 200].split(b"\0")[0]
    if len(s) >= 4 and all(32 <= ch < 127 for ch in s):
        return repr(s.decode())


for i in capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32).disasm(pe.get_data(f - base, size), f):
    for op in i.op_str.replace(",", " ").replace("]", " ").replace("[", " ").split():
        if op.startswith("0x") and (t := text(int(op, 16))):
            print(f"{i.address:#x} {i.mnemonic} {t}")
