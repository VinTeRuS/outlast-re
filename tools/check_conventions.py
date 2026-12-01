#!/usr/bin/env python3
"""Static check of host import calling conventions: what each import's call sites in the guest images say (cdecl: the
caller cleans up; stdcall: nothing to clean up) against how many argument dwords the host handler pops (src/native/*.cpp).
A host stub that pops the wrong count silently shifts the guest esp. Exit 1 on any definite mismatch.
Usage: check_conventions.py [-v] [--selftest] [image.dll ...]   (default: OLGame.exe and every extra image)"""
import collections, csv, glob, os, re, struct, sys

sys.path = [p for p in sys.path if os.path.abspath(p or '.') != os.path.dirname(os.path.abspath(__file__))]  # tools/disas.py would shadow the stdlib dis that capstone imports

import capstone
import pefile
from capstone import x86_const as X

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
DATA = os.path.expanduser("~/outlast-re-data")
EXE = DATA + "/game/Binaries/Win32/OLGame.exe"
NORETURN = -1
# Libraries that are cdecl by definition (their ABI, not the call sites, decides).
CDECL_DLLS = {"steam_api.dll", "x3daudio1_7.dll", "xapofx1_5.dll"}


# ---------------------------------------------------------------- guest call sites
def site_info(insns, i, imp, jump_targets, fn_start):
    """('cdecl', args) | ('stdcall', args) | None for the call at insns[i]."""
    n = insns[i + 1] if i + 1 < len(insns) else None
    if n is not None:
        if n.id == X.X86_INS_ADD and n.op_str.startswith("esp, "):
            return "cdecl", int(n.op_str[5:], 0) // 4
        if n.id == X.X86_INS_LEA and n.op_str.startswith("esp, [esp +"):
            return "cdecl", int(n.op_str.rsplit(" ", 1)[1].rstrip("]"), 0) // 4
        if n.id == X.X86_INS_POP and n.op_str in ("ecx", "edx"):  # not esi/edi/...: those are epilogue restores
            k = 0
            while i + 1 + k < len(insns) and insns[i + 1 + k].id == X.X86_INS_POP and insns[i + 1 + k].op_str in ("ecx", "edx"):
                k += 1
            return "cdecl", k
    # No cleanup. A later `add esp` before the next label/return may be a cleanup merged over several cdecl calls.
    for m in insns[i + 1:i + 14]:
        if m.address in jump_targets or m.id in (X.X86_INS_RET, X.X86_INS_JMP):
            break
        if m.id == X.X86_INS_ADD and m.op_str.startswith("esp, "):
            return None
    k = 0
    j = i - 1
    while j >= 0:
        m = insns[j]
        if m.id in (X.X86_INS_CALL, X.X86_INS_RET, X.X86_INS_JMP) or m.group(X.X86_GRP_JUMP):
            break
        if m.id == X.X86_INS_MOV and m.op_str == "ebp, esp":
            break
        if m.id == X.X86_INS_PUSH:
            if m.op_str in ("esi", "edi", "ebx", "ebp") and j - (0 if m.address == fn_start else 0) >= 0 and m.address - fn_start < 16:
                break  # prologue register save
            k += 1
        elif m.id == X.X86_INS_SUB and m.op_str.startswith("esp, "):
            k += int(m.op_str[5:], 0) // 4  # sub esp,8 / fstp qword ptr [esp]
        if m.address in jump_targets:
            if k == 0:
                return None  # arguments may have been pushed before the label
            break
        j -= 1
    return "stdcall", k


def analyze(code, base, iat, thunks, fn_start, cs):
    """Call sites of imports in one function. iat: {va: key}; thunks: {entry va: key}. -> [(va, key, kind, args)]"""
    insns = list(cs.disasm(code, base))
    targets = {t for m in insns if m.group(X.X86_GRP_JUMP) and m.op_str.startswith("0x") for t in [int(m.op_str, 16)]}
    regs, out = {}, []
    for i, m in enumerate(insns):
        key = None
        if m.id == X.X86_INS_CALL and m.operands:
            op = m.operands[0]
            if op.type == X.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0:
                key = iat.get(op.mem.disp & 0xffffffff)
            elif op.type == X.X86_OP_REG:
                key = regs.get(op.reg)
            elif op.type == X.X86_OP_IMM:
                key = thunks.get(op.imm)
            if key:
                r = site_info(insns, i, key, targets, fn_start)
                if r:
                    out.append((m.address, key, *r))
        if m.id == X.X86_INS_MOV and len(m.operands) == 2 and m.operands[0].type == X.X86_OP_REG \
                and m.operands[1].type == X.X86_OP_MEM and m.operands[1].mem.base == 0 and m.operands[1].mem.index == 0 \
                and (m.operands[1].mem.disp & 0xffffffff) in iat:
            regs[m.operands[0].reg] = iat[m.operands[1].mem.disp & 0xffffffff]
            continue
        if m.operands and m.operands[0].type == X.X86_OP_REG and m.id not in (X.X86_INS_CMP, X.X86_INS_TEST, X.X86_INS_PUSH):
            regs.pop(m.operands[0].reg, None)
        if m.id == X.X86_INS_CALL:
            for r in (X.X86_REG_EAX, X.X86_REG_ECX, X.X86_REG_EDX):
                regs.pop(r, None)
    return out


def image_sites(path, host_dlls_ok):
    """{key: [(va, kind, args)]} for every host-provided import of the image."""
    pe = pefile.PE(path, fast_load=True)
    pe.parse_data_directories([pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
    base = pe.OPTIONAL_HEADER.ImageBase
    iat = {}
    for d in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []):
        dll = d.dll.decode().lower()
        if not host_dlls_ok(dll):
            continue
        for imp in d.imports:
            iat[imp.address] = (dll, imp.name.decode() if imp.name else f"#{imp.ordinal}")
    name = os.path.splitext(os.path.basename(path))[0].lower()
    csvp = os.path.join(ROOT, "re", "functions.csv" if name == "olgame" else f"{name}/functions.csv")
    funcs = [(int(r["entry"], 16), int(r["size"])) for r in csv.DictReader(open(csvp))]
    funcs.sort()
    img = pe.get_memory_mapped_image()
    pats = {struct.pack("<I", a) for a in iat}
    cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    cs.detail = True

    def body(e, s):
        return img[e - base:e - base + s]
    thunks = {}
    for e, s in funcs:  # `jmp [IAT]` thunks
        b = body(e, s)
        if s <= 8 and b[:2] == b"\xff\x25" and struct.unpack("<I", b[2:6])[0] in iat:
            thunks[e] = iat[struct.unpack("<I", b[2:6])[0]]
    tpat = {e for e in thunks}
    res = collections.defaultdict(list)
    for e, s in funcs:
        b = body(e, s)
        hit = any(p in b for p in pats)
        if not hit and tpat:
            for m in re.finditer(b"\xe8", b):
                o = m.start()
                if o + 5 <= len(b) and (e + o + 5 + struct.unpack("<i", b[o + 1:o + 5])[0]) & 0xffffffff in tpat:
                    hit = True
                    break
        if hit:
            for va, key, kind, n in analyze(b, e, iat, thunks, e, cs):
                res[key].append((va, kind, n))
    return res


# ---------------------------------------------------------------- host side
def balanced(s, i):
    """s[i] == '(' : index after the matching ')' and the top-level comma-split args."""
    depth, args, start = 0, [], i + 1
    while i < len(s):
        ch = s[i]
        if ch in "\"'":  # string/char literal (a "->" or "<" in an argument must not count as a bracket either)
            i = s.index(ch, i + (3 if s[i + 1] == "\\" else 1))
        elif ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
            if depth == 0:
                args.append(s[start:i].strip())
                return i + 1, args
        elif ch == "," and depth == 1:
            args.append(s[start:i].strip())
            start = i + 1
        i += 1
    return i, args


def strip_comments(s):
    return re.sub(r"//[^\n]*|/\*.*?\*/", lambda m: " " * len(m.group()) if "\n" not in m.group() else "\n" * m.group().count("\n"), s, flags=re.S)


def num(s, consts):
    s = s.strip()
    if re.fullmatch(r"0[xX][0-9a-fA-F]+u?|\d+u?", s):
        return int(s.rstrip("uU"), 0)
    return consts.get(s)


def handler_pops(body, params, consts):
    """Set of pop counts of Return/ReturnF calls in a handler body; None entries = not understood."""
    pops = set()
    for m in re.finditer(r"\b(Return|ReturnF|SockResult|u_Fwd2A|ReturnFStd)\s*\(", body):  # the last three: Return wrappers with the dword count as 3rd argument
        _, a = balanced(body, m.end() - 1)
        if m.group(1) == "ReturnF" or (m.group(1) == "Return" and len(a) < 3):
            pops.add(0)
        else:
            v = a[2]
            pops.add(("P", params.index(v)) if v in params else num(v, consts))
    return pops


def parse_host(files):
    """{(dll, name): set(pops)} with pops None for anything not understood. files: {path: text}."""
    out = collections.defaultdict(set)
    all_funcs = {}
    per_file = {}
    for p, raw in files.items():
        s = strip_comments(raw)
        consts = {m.group(1): int(m.group(2).rstrip("uU"), 0) for m in
                  re.finditer(r"constexpr\s+(?:u?int\d*_t|int|unsigned)\s+(\w+)\s*=\s*(0[xX][0-9a-fA-F]+u?|\d+u?)\s*;", s)}
        funcs = {}  # name -> (params, pops)
        fdef = {}   # macro -> (prefix, param name)
        for m in re.finditer(r"#define\s+(\w+)\((\w+)\)\s+void\s+(\w*)##\2\s*\(\s*Ctx\s*\*", s):
            fdef[m.group(1)] = m.group(3)
        pat = r"(?:template\s*<([^>]*)>\s*)?(?:static\s+)?void\s+(\w+)\s*\(\s*Ctx\s*\*\s*\w*\s*\)\s*\{"
        if fdef:
            pat += r"|\b(" + "|".join(fdef) + r")\((\w+)\)\s*\{"
        for m in re.finditer(pat, s):
            if m.group(2) is not None:
                name, params = m.group(2), re.findall(r"(\w+)\s*(?:,|$)", m.group(1) or "")
            else:
                name, params = fdef[m.group(3)] + m.group(4), []
            end = m.end()
            depth = 1
            while end < len(s) and depth:
                depth += (s[end] == "{") - (s[end] == "}")
                end += 1
            hb = s[m.end():end]
            own = handler_pops(hb, params, consts)
            fwd = [(c[0], int(c[1] or 0)) for c in re.findall(r"\bCallAnsi\(c,\s*(\w+)[^;]*?(?:\},\s*(\d+))?\)\s*;", hb)]
            if not own and not fwd:  # `k_X(c);` tail call of another handler
                extra = sum(int(n) for n in re.findall(r"c->esp \+= (\d+)", hb)) // 4  # leftover arguments dropped afterwards
                fwd = [(f, extra) for f in re.findall(r"\b(\w+)\(c\)\s*;", hb)]
            if not own and not fwd and re.search(r"\b(_?exit|abort|Fatal)\(", hb):
                own = {NORETURN}  # the stack never matters
            funcs[name] = (params, own, fwd)
        # `using`-free forwarding wrappers: a handler without any Return is unknown
        macros, entries = {}, []
        for m in re.finditer(r"#define\s+(\w+)\(([^)]*)\)\s*(\{.*)|#undef\s+(\w+)|\b(\w+)\s*\(", s):
            if m.group(1):
                macros[m.group(1)] = ([a.strip() for a in m.group(2).split(",")], m.group(3))
            elif m.group(4):
                macros.pop(m.group(4), None)
            elif m.group(5) in macros and not s[max(0, m.start() - 8):m.start()].count("#define"):
                line_start = s.rfind("\n", 0, m.start()) + 1
                if s[line_start:m.start()].lstrip().startswith("#"):
                    continue
                _, args = balanced(s, m.end() - 1)
                ps, body = macros[m.group(5)]
                if len(ps) != len(args):
                    continue
                for pn, av in zip(ps, args):
                    body = re.sub(r"##" + pn + r"\b|\b" + pn + r"##", av.strip('"'), body)
                    body = re.sub(r"#" + pn + r"\b", '"' + av.strip('"') + '"', body)
                    body = re.sub(r"\b" + pn + r"\b", av, body)
                body = body.replace("##", "")
                entries += re.findall(r'\{\s*"([\w.]+)"\s*,\s*"([^"]+)"\s*,\s*([\w:]+(?:<[^<>{}]*>)?)\s*\}', body)
        entries += re.findall(r'\{\s*"([\w.]+)"\s*,\s*"([^"]+)"\s*,\s*([\w:]+(?:<[^<>{}]*>)?)\s*\}', s)
        per_file[p] = (funcs, entries, consts)
        for k, v in funcs.items():
            all_funcs.setdefault(k, v)  # shared names (templates like Ret) are identical in every file
    def pops_of(fn, seen=()):
        params, own, fwd = fn
        if own or not fwd:
            return own or {None}
        res = set()
        for callee, extra in fwd:
            t = all_funcs.get(callee)
            if not t or callee in seen:
                return {None}
            res |= {None if x is None or isinstance(x, tuple) else x if x == NORETURN else x + extra for x in pops_of(t, seen + (callee,))}
        return res

    for p, (funcs, entries, consts) in per_file.items():
        for dll, name, expr in entries:
            m = re.fullmatch(r"(\w+)(?:<(.*)>)?", expr)
            fn = m and (funcs.get(m.group(1)) or all_funcs.get(m.group(1)))
            if not fn:
                out[(dll.lower(), name)].add(None)
                continue
            targs = [a.strip() for a in (m.group(2) or "").split(",")] if m.group(2) else []
            for pop in pops_of(fn):
                if isinstance(pop, tuple):
                    pop = num(targs[pop[1]], consts) if pop[1] < len(targs) else None
                out[(dll.lower(), name)].add(pop)
    return out


# ---------------------------------------------------------------- report
_REF = {}


def reference(dll, name):
    """Argument dwords of a stdcall import from its decorated name (_Name@N) or the mingw import libs; None = unknown."""
    m = re.fullmatch(r"_?\w+@(\d+)", name)
    if m:
        return int(m.group(1)) // 4
    if dll not in _REF:  # one nm run per dll, on demand
        import subprocess
        _REF[dll] = {}
        lib = "/usr/i686-w64-mingw32/lib/lib" + dll[:-4] + ".a"
        if os.path.exists(lib):
            out = subprocess.run(["i686-w64-mingw32-nm", "-g", lib], capture_output=True, text=True).stdout
            _REF[dll] = {sym: int(n) // 4 for sym, n in re.findall(r" T _(\w+)@(\d+)$", out, re.M)}
    return _REF[dll].get(name)


def verdict(sites):
    """(kind, args, cdecl votes, stdcall votes, agreeing sites) from the guest call sites alone."""
    c = collections.Counter(n for _, k, n in sites if k == "cdecl")
    s = collections.Counter(n for _, k, n in sites if k == "stdcall")
    if sum(c.values()) > sum(s.values()):
        return "cdecl", 0, sum(c.values()), sum(s.values()), sum(c.values())
    k, n = s.most_common(1)[0]
    return "stdcall", k, sum(c.values()), sum(s.values()), n


def provided_by_extra(dll):
    return os.path.exists(os.path.join(DATA, "extra", dll))


def cached_sites(path):
    """image_sites, cached in build/ until the image or this tool changes (the scan takes minutes)."""
    import hashlib, pickle
    import inspect
    code = "".join(inspect.getsource(f) for f in (site_info, analyze, image_sites))  # not the host-side parser
    tag = hashlib.sha1(f"{path}{os.path.getmtime(path)}{code}".encode()).hexdigest()[:16]
    cp = os.path.join(ROOT, "build", f"conv_{os.path.basename(path)}_{tag}.pkl")
    if os.path.exists(cp):
        return pickle.load(open(cp, "rb"))
    res = dict(image_sites(path, lambda d: not provided_by_extra(d)))
    if os.path.isdir(os.path.dirname(cp)):
        pickle.dump(res, open(cp, "wb"))
    return res


def main(argv):
    verbose = "-v" in argv
    paths = [a for a in argv if not a.startswith("-")] or [EXE] + sorted(glob.glob(DATA + "/extra/*.dll"))
    files = {f: open(f, errors="ignore").read() for f in glob.glob(os.path.join(ROOT, "src/native/*.cpp"))}
    host = parse_host(files)
    agg = collections.defaultdict(list)
    for p in paths:
        for key, sites in cached_sites(p).items():
            agg[key] += sites
    rows = []
    for key, sites in agg.items():
        kind, args, nc, ns, agree = verdict(sites)
        ref = reference(*key)
        # strength: the API's own signature, or caller cleanup seen at several sites, is definite; a pushed-argument
        # count is only a hint (arguments pushed early, merged cleanups).
        if key[0] in CDECL_DLLS:
            want, strong = 0, True
        elif ref is not None:
            want, strong = ref, True
        elif kind == "cdecl":
            want, strong = 0, True
        else:
            want, strong = args, agree >= 2 and agree * 4 >= ns * 3
        h = host.get(key)
        if h and h != {NORETURN}:
            h = h - {NORETURN}
        if h == {NORETURN}:
            continue
        if h is None:
            st = "missing"
        elif None in h:
            st = "unknown"
        elif h == {want}:
            st = "ok"
        elif want in h:
            st = "unknown"
        else:
            st = "mismatch" if strong else "suspect"
        rows.append((st, len(sites), key, want, ref is not None, (kind, nc, ns), h, sites))
    rows.sort(key=lambda r: (-r[1], r[2]))
    bad = 0
    for st, n, key, want, isref, (kind, nc, ns), h, sites in rows:
        if st in ("ok", "missing") and not verbose:
            continue
        dis = [f"{va:#x}:{k}{a}" for va, k, a in sites if (k == "cdecl") != (want == 0) or (k == "stdcall" and a != want)][:3]
        hs = "/".join("?" if x is None else str(x) for x in sorted(h or [], key=str))
        print(f"{st.upper():8} {key[0]}!{key[1]}: {n} sites, want pop {want} ({'API signature' if isref else 'sites ' + kind}; "
              f"cdecl {nc}, stdcall {ns}), host pops {hs}" + (f"; e.g. {dis}" if dis else ""))
        bad += st == "mismatch"
    print(f"{len(rows)} imports with call sites, {bad} definite mismatches, "
          f"{sum(r[0] == 'suspect' for r in rows)} suspect, {sum(r[0] == 'unknown' for r in rows)} unknown")
    return 1 if bad else 0


def selftest():
    cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    cs.detail = True
    iat = {0x1000: ("x.dll", "cdecl_fn"), 0x1004: ("x.dll", "std_fn")}
    code = (b"\x6a\x00\x6a\x01\xff\x15\x00\x10\x00\x00\x83\xc4\x08"  # push 0; push 1; call [cdecl_fn]; add esp,8
            b"\x6a\x05\xff\x15\x04\x10\x00\x00"                      # push 5; call [std_fn]
            b"\x8b\x35\x04\x10\x00\x00\x6a\x00\x6a\x00\xff\xd6\xc3")  # mov esi,[std_fn]; push 0; push 0; call esi; ret
    got = [(k[1], kind, n) for _, k, kind, n in analyze(code, 0x5000, iat, {}, 0x5000, cs)]
    assert got == [("cdecl_fn", "cdecl", 2), ("std_fn", "stdcall", 1), ("std_fn", "stdcall", 2)], got
    src = """#define F(name) void f_##name(Ctx* c)
template <int N, uint32_t V> void Ret(Ctx* c) { Return(c, V, N); }
F(A) { Return(c, 0); }  F(B) { Return(c, 1, 2); }
F(C) { if (x) Return(c, 1, 1); Return(c, 0, 2); }
#define E(name) {"k.dll", #name, f_##name}
const X t[] = { E(A), E(B), {"k.dll", "R", Ret<3, 0>}, {"k.dll", "C", f_C} };"""
    h = parse_host({"t.cpp": src})
    assert h[("k.dll", "A")] == {0} and h[("k.dll", "B")] == {2} and h[("k.dll", "R")] == {3} and h[("k.dll", "C")] == {1, 2}, dict(h)
    assert reference("kernel32.dll", "GetThreadTimes") == 5 and reference("binkw32.dll", "_BinkOpen@8") == 2
    assert verdict([(0, "cdecl", 2), (1, "cdecl", 1), (2, "stdcall", 2)])[:2] == ("cdecl", 0)
    print("selftest ok")


if __name__ == "__main__":
    if "--selftest" in sys.argv:
        selftest()
        sys.exit(0)
    sys.exit(main(sys.argv[1:]))
