#!/usr/bin/env python3
"""lld --symbol-ordering-file for libmain.so: the functions a PC gameplay profile saw, hottest first, so the code a
frame runs lies together (instruction cache, iTLB). Needs -ffunction-sections.

  tools/symbol_order.py PC_BINARY ARM_LIB outlast-native.log... > android.order

The logs come from PC runs with OUTLASTRE_CPU_PROFILE=1 OUTLASTRE_CPU_PROFILE_TOP=100000 (the recompiled functions
have the same names on both). Every "profile:" report counts, so pass logs of gameplay runs."""
import bisect, collections, os, re, subprocess, sys

NM = os.path.expanduser("~/Android/Sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm")


def functions(nm, path):
    out = subprocess.run([nm, "-n", "-S", "--defined-only", path], capture_output=True, text=True, check=True).stdout
    return [(int(p[0], 16), int(p[1], 16), p[3]) for p in (l.split() for l in out.splitlines())
            if len(p) == 4 and p[2] in "tTwW"]


def pages(spans):
    return len({a >> 12 for start, size in spans for a in range(start, start + max(size, 1), 4096)} |
               {(start + max(size, 1) - 1) >> 12 for start, size in spans})


def main():
    pc, arm, *logs = sys.argv[1:]
    syms = functions("nm", pc)
    starts = [s[0] for s in syms]
    target = {n: (a, s) for a, s, n in functions(NM, arm)}
    weight = collections.Counter()
    for log in logs:
        for line in open(log, errors="replace"):
            m = re.search(r"profile:((?: c?[0-9a-f]+:\d+)+)\s*$", line)
            if not m:
                continue
            for via, off, count in re.findall(r" (c?)([0-9a-f]+):(\d+)", m[1]):
                off = int(off, 16) + (0 if via else 32)  # the sampled code is bucketed by 64 bytes
                i = bisect.bisect_right(starts, off) - 1
                if i >= 0 and off < starts[i] + syms[i][1] and syms[i][2] in target:
                    weight[syms[i][2]] += int(count)
    hot = sorted(weight, key=lambda n: (-weight[n], n))
    assert hot, "no profile samples in these logs"
    print("\n".join(hot))
    size = sum(target[n][1] for n in hot)
    print(f"{len(hot)} functions, {sum(weight.values())} samples, {size} bytes: {pages(target[n] for n in hot)} "
          f"4 KB pages in ARM_LIB, about {(size + 4095) // 4096} side by side", file=sys.stderr)


main()
