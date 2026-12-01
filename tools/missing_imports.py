#!/usr/bin/env python3
"""Imports of the given PE images (default: OLGame.exe and every extra image) that the native host neither implements
(src/native/*.cpp import tables) nor provides as a recompiled extra image. One line per dll: name, count, names."""
import glob, os, re, sys

import pefile

have = set()
for f in glob.glob(os.path.join(os.path.dirname(__file__), "..", "src", "native", "*.cpp")):
    src = open(f, errors="ignore").read()
    for m in re.finditer(r'\{"([A-Za-z0-9_.]+\.dll)",\s*"([^"]+)"', src):
        have.add((m.group(1).lower(), m.group(2)))
    macros = {}
    for m in re.finditer(r'#define (\w+)\((?:name|n)\)\s*\{"([^"]+\.dll)"', src):
        macros[m.group(1)] = m.group(2).lower()
    for mac, dll in macros.items():
        for m in re.finditer(r"\b" + mac + r"\((\w+)\)", src):
            have.add((dll, m.group(1)))

extra_dir = os.path.expanduser("~/outlast-re-data/extra")
extras = {f.lower() for f in os.listdir(extra_dir)} if os.path.isdir(extra_dir) else set()
paths = sys.argv[1:] or sorted(glob.glob(extra_dir + "/*.dll")) + [
    os.path.expanduser("~/outlast-re-data/game/Binaries/Win32/OLGame.exe")]
miss = {}
for p in paths:
    pe = pefile.PE(p)
    for d in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []):
        dll = d.dll.decode().lower()
        if dll in extras:
            continue
        for i in d.imports:
            n = i.name.decode() if i.name else f"#{i.ordinal}"
            if (dll, n) not in have:
                miss.setdefault(dll, set()).add(n)
for k, v in sorted(miss.items()):
    print(k, len(v), sorted(v))
