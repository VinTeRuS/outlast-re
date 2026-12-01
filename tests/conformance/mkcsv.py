#!/usr/bin/env python3
"""mingw `nm -S` output on stdin -> functions.csv for recomp.py (va,size,thunk), text symbols only."""
import sys

funcs = {}
for line in sys.stdin:
    p = line.split()
    if len(p) < 3 or p[-2] not in ("T", "t") or p[-1].startswith("."):
        continue
    va = int(p[0], 16)
    size = int(p[1], 16) if len(p) == 4 else 1  # asm labels have no size: decoded up to the next entry
    funcs[va] = max(funcs.get(va, 1), size)
print("va,size,thunk,name")  # a 4th column: the recompiler compares the 3rd field to "false" and a line end would break it
for va, size in sorted(funcs.items()):
    print(f"{va:08x},{size},false,f")
