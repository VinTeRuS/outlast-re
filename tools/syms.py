#!/usr/bin/env python3
# syms.py f_<va> | 0xOFF ... (SYMS_EXE=unstripped libmain.so for Android reports; the report's "guest function" line is f_<va>) : host offsets from "crash: #NN ... outlast-native+0xOFF" -> f_<guest va> (+ Ghidra name)
import subprocess, sys, bisect, csv, os
exe = os.path.expanduser(os.environ.get("SYMS_EXE", "~/outlast-re/build/native/outlast-native"))
syms = []
for l in subprocess.run(["nm", "-n", exe], capture_output=True, text=True).stdout.splitlines():
    p = l.split()
    if len(p) == 3 and p[1] in "tT": syms.append((int(p[0], 16), p[2]))
addrs = [a for a, _ in syms]
names = {}
for f in ("functions.csv", "physxcore/functions.csv", "nxcooking/functions.csv"):
    for r in csv.reader(open(os.path.expanduser("~/outlast-re/re/decomp/" + f))):
        names[r[0]] = r[4]
for a in sys.argv[1:]:
    if a.startswith("f_"):
        print(a, names.get(a[2:], "")); continue
    v = int(a, 16); i = bisect.bisect_right(addrs, v) - 1
    n = syms[i][1]
    g = n[2:] if n.startswith("f_") else ""
    print(a, n, names.get(g, ""))
