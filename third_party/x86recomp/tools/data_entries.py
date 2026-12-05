#!/usr/bin/env python3
"""Function entries Ghidra missed: code addresses referenced only from data (CRT initializer tables, vtables,
callbacks) or from instruction immediates (`push offset callback`). Writes re/extra_functions.txt, read by recomp.py.

A candidate is a 4-byte value anywhere in the image that points into .text, outside every known function body,
and looks like a function start (16-byte aligned, preceded by int3/ret/nop padding, or a `jmp rel32` thunk of the
incremental-linking table, whose target is added too). False positives only cost some dead recompiled code: nothing
calls them."""
import bisect
import os
import struct
import sys

import capstone
import pefile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import recomp  # noqa: E402  (config loading: tools/recomp/game.py or RECOMP_CONFIG)


def main():
    recomp.load_config(recomp.default_config())
    pe = pefile.PE(recomp.IMAGE, fast_load=True)
    base = pe.OPTIONAL_HEADER.ImageBase
    text = pe.sections[0]
    code_secs = [x for x in pe.sections if x.Characteristics & 0x20000000] or [text]  # executable sections
    lo = base + code_secs[0].VirtualAddress
    hi = base + code_secs[-1].VirtualAddress + code_secs[-1].Misc_VirtualSize
    code = bytearray(hi - lo)  # .text .. .textnc as one range, gaps zero
    for x in code_secs:
        d = x.get_data()[:x.Misc_VirtualSize]
        o = base + x.VirtualAddress - lo
        code[o:o + len(d)] = d
    code = bytes(code)
    cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    starts, ends = [], {}
    with open(recomp.FUNCTIONS_CSV) as f:
        next(f)
        for row in f:
            p = row.split(",")
            va = int(p[0], 16)
            starts.append(va)
            ends[va] = va + int(p[1])
    starts.sort()

    end_set = set(ends.values())  # right after a known function (e.g. a fallback stub after its jmp)

    def inside(v):
        i = bisect.bisect_right(starts, v) - 1
        return i >= 0 and v < ends[starts[i]]

    def jmp_target(v):
        off = v - lo
        if not 0 <= off < len(code) - 5 or code[off] != 0xE9:
            return None
        t = (v + 5 + int.from_bytes(code[off + 1:off + 5], "little", signed=True)) & 0xFFFFFFFF
        return t if lo <= t < hi else None

    def looks_like_start(v):
        off = v - lo
        if code[off] in (0xCC, 0x00):
            return False
        if jmp_target(v):  # incremental-linking thunk table: back-to-back `jmp rel32`
            return True
        return v % 16 == 0 or code[off - 1] in (0xCC, 0xC3, 0x90) or code[off - 3] == 0xC2 or v in end_set or code[off - 5] == 0xE9 or code[off - 2] == 0xEB

    found = set()
    for s in pe.sections:
        data = s.get_data()
        step = 1 if s in code_secs else 4  # immediates in code are unaligned
        for o in range(0, len(data) - 3, step):
            v = int.from_bytes(data[o:o + 4], "little")
            # right after a ret/ret N counts even inside a Ghidra body: Ghidra glues such functions to the previous one
            after_ret = lo + 3 <= v < hi and (code[v - lo - 1] == 0xC3 or code[v - lo - 3] == 0xC2)
            if lo <= v < hi and v not in ends and (not inside(v) or after_ret):
                if looks_like_start(v):
                    found.add(v)
                elif s not in code_secs and code[v - lo] not in (0xCC, 0x00):
                    # a run of code pointers in data (CRT initializer tables, vtables): every slot is an entry
                    prev = int.from_bytes(data[o - 4:o], "little") if o >= 4 else 0
                    nxt = int.from_bytes(data[o + 4:o + 8], "little")
                    if lo <= prev < hi or lo <= nxt < hi:
                        found.add(v)
                elif o % 4 == 0 and code[v - lo] not in (0xCC, 0x00):
                    # system DLLs (msvcr100) keep their initializer tables in .text: an aligned run of three or more
                    # code pointers counts there too
                    ptr = [0 <= k <= len(data) - 4 and lo <= int.from_bytes(data[k:k + 4], "little") < hi
                           for k in range(o - 8, o + 12, 4)]  # slots o-8 .. o+8; ptr[2] is v itself
                    if (ptr[0] and ptr[1]) or (ptr[1] and ptr[3]) or (ptr[3] and ptr[4]):
                        found.add(v)
    # Functions Ghidra merged into the body of the previous one: MSVC pads between functions with int3 and starts the
    # next one 16-byte aligned; int3 never occurs inside a function body.
    merged = 0
    for off in range(16, len(code) - 1, 16):
        if code[off] == 0xCC or code[off - 1] != 0xCC:
            continue
        v = lo + off
        if v not in ends and inside(v):
            found.add(v)
            merged += 1
    print(f"{merged} starts inside Ghidra function bodies (merged functions)")

    # MSVC C++ EH (docs/exceptions.md): the CRT calls catch and unwind funclets by address from the FuncInfo tables,
    # and jumps to each catch's continuation (the `mov eax, imm32` before its ret) in the middle of the parent.
    def rd(va, n=1):
        try:
            return struct.unpack(f"<{n}I", pe.get_data(va - base, 4 * n))
        except Exception:
            return None

    funclets, conts = set(), set()
    for s in pe.sections:
        data = s.get_data()
        for o in range(0, len(data) - 35, 4):
            magic = int.from_bytes(data[o:o + 4], "little")
            if not 0x19930520 <= magic <= 0x19930522:
                continue
            fi = struct.unpack("<9I", data[o:o + 36])
            _, nstates, umap, ntry, tmap = fi[:5]
            if nstates > 0x400 or ntry > 0x100 or (nstates and not rd(umap)) or (ntry and not rd(tmap)):
                continue
            for k in range(nstates):
                action = (rd(umap + 8 * k, 2) or (0, 0))[1]
                if lo <= action < hi:
                    funclets.add(action)
            for k in range(ntry):
                _, _, _, nc, harr = rd(tmap + 20 * k, 5) or (0,) * 5
                for j in range(nc if nc < 64 else 0):
                    h = rd(harr + 16 * j + 12)
                    if h and lo <= h[0] < hi:
                        funclets.add(h[0])
                        # linear sweep of the catch funclet: every `mov eax, imm32; ret` exit
                        a, prev = h[0], None
                        # (up to 8 KiB: a catch with many branches ran past 600 bytes and lost its exit, a crash
                        # in Outlast's Whistleblower code that the base game never reached)
                        for ins in cs.disasm(code[a - lo:a - lo + 8192], a):
                            if ins.mnemonic == "ret":
                                if prev is None or prev.mnemonic != "mov" or not prev.op_str.startswith("eax, 0x"):
                                    break
                                conts.add(int(prev.op_str.split(", ")[1], 16))
                            prev = ins
    for v in funclets | conts:
        if lo <= v < hi and v not in ends:
            found.add(v)
    print(f"{len(funclets)} EH funclets, {len(conts)} catch continuations")

    # SEH __try (docs/exceptions.md item 6): `push scopetable; call __SEH_prolog4`. The EH4 scope table is 16 bytes of
    # cookie offsets, then {enclosing level, filter, handler} records: filters and __finally blocks are called, __except
    # blocks are jumped to (_EH4_TransferToHandler) in the middle of the function.
    seh_prologs = set()
    with open(recomp.FUNCTIONS_CSV) as f:
        next(f)
        for row in f:
            p = row.split(",")
            if len(p) > 4 and p[4].startswith("__SEH_prolog4"):
                seh_prologs.add(int(p[0], 16))
    seh = set()
    for off in range(5, len(code) - 5):
        if code[off] != 0xE8 or code[off - 5] != 0x68:
            continue
        if (lo + off + 5 + int.from_bytes(code[off + 1:off + 5], "little", signed=True)) & 0xFFFFFFFF not in seh_prologs:
            continue
        table = int.from_bytes(code[off - 4:off], "little")
        for k in range(64):
            rec = rd(table + 16 + 12 * k, 3)
            if not rec or not (rec[0] == 0xFFFFFFFE or rec[0] < k) or not lo <= rec[2] < hi:
                break
            seh |= {v for v in rec[1:] if lo <= v < hi}
    # Inline EH4 frames (no __SEH_prolog4 call): `push -2; push scopetable; push handler` right after the prologue.
    inline = 0
    for off in range(0, len(code) - 12):
        if code[off] != 0x6A or code[off + 1] != 0xFE or code[off + 2] != 0x68 or code[off + 7] != 0x68:
            continue
        table = int.from_bytes(code[off + 3:off + 7], "little")
        recs = set()
        for k in range(64):
            rec = rd(table + 16 + 12 * k, 3)
            if not rec or not (rec[0] == 0xFFFFFFFE or rec[0] < k) or not lo <= rec[2] < hi:
                break
            recs |= {v for v in rec[1:] if lo <= v < hi}
        if recs:
            inline += 1
            seh |= recs
    for v in seh:
        if v not in ends:
            found.add(v)
    print(f"{len(seh_prologs)} __SEH_prolog4, {inline} inline EH4 frames, {len(seh)} SEH filters/handlers")

    # Every export in code is an entry: other images call it through their IAT, even when Ghidra merged it into the
    # function before it (msvcr100 __libm_sse2_powf).
    pe.parse_data_directories([0])
    exports = {base + e.address for e in getattr(getattr(pe, "DIRECTORY_ENTRY_EXPORT", None), "symbols", [])}
    for v in exports:
        if lo <= v < hi and v not in ends:
            found.add(v)

    # Thunk targets: the real function, often never referenced by anything else.
    for v in list(found) + starts:
        t = jmp_target(v)
        if t and t not in ends and not inside(t):
            found.add(t)
    out = recomp.EXTRA_FUNCTIONS
    with open(out, "w") as f:
        f.write("# Function entries missing from functions.csv (tools/recomp/data_entries.py)\n")
        for v in sorted(found):
            f.write(f"{v:08x}\n")
    print(f"{len(found)} extra entries -> {out}")


if __name__ == "__main__":
    sys.exit(main())
