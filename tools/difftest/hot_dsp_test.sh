#!/bin/sh
# Builds and runs hot_dsp_test.c against the original code of f_011176b0 / f_01116f60 / f_010fa3c0 (FFT) from the user's OLGame.exe
# (copied at test time, never stored in the repo). Output in build/difftest. Usage: hot_dsp_test.sh [cases]
set -e
cd "$(dirname "$0")/../.."
O=build/difftest; mkdir -p $O
python3 -I - > $O/hot_dsp_orig.h <<'P'
import pefile, os
pe = pefile.PE(os.path.expanduser('~/outlast-re-data/game/Binaries/Win32/OLGame.exe'), fast_load=True)
get = lambda va, n: pe.get_data(va - 0x400000, n)
for name, va, end in (("A", 0x11176b0, 0x1117b0e), ("B", 0x1116f60, 0x11172fe), ("C", 0x10fa2a0, 0x10fad12), ("D", 0x11035c0, 0x11037e7), ("E", 0x10c2360, 0x10c2ae0)):
    print("static const uint32_t k%sVa = 0x%xu;" % (name, va))
    print("static const unsigned char k%s[] = {%s};" % (name, ",".join(str(b) for b in get(va, end - va))))
print("static const struct { uint32_t va; unsigned char bytes[16]; } kConsts[] = {")
for va in (0x1699480, 0x197d8b0, 0x1699070, 0x169f850, 0x1699060) + tuple(range(0x1964c40, 0x1964cd0, 16)):
    print("  {0x%xu, {%s}}," % (va, ",".join(str(b) for b in get(va, 16))))
print("};")
P
gcc -m32 -O2 -msse2 -mfpmath=sse -ffp-contract=off -no-pie -o $O/hot_dsp_test tools/difftest/hot_dsp_test.c -I$O
$O/hot_dsp_test "$@"
