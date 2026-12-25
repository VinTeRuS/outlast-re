# Recompiler settings for Outlast (GOG 1.0a, OLGame.exe; sha256 in re/target.sha256), read by third_party/recompkit.
# Helper addresses from third_party/recompkit/tools/find_helpers.py.
import os

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
IMAGE = os.environ.get("OUTLASTRE_EXE", "~/outlast-re-data/game/Binaries/Win32/OLGame.exe")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "extra_functions.txt")
SETJMP_TARGETS = set()
LONGJMP_TARGETS = set()
SETJMP_IAT = {0x015b05a0}   # MSVCR100 _setjmp3
LONGJMP_IAT = {0x015b059c}  # MSVCR100 longjmp
INLINE_HELPERS = {0x01435000: "allmul", 0x014351b0: "chkstk16", 0x014351c6: "chkstk8", 0x014351e0: "chkstk",
                  0x014353f0: "allshl", 0x01435500: "aullshr"}
INLINE_IMPORTS = {}
NATIVE_ALWAYS = True
NATIVE_OVERRIDES = {0x011176b0, 0x01116f60, 0x010fa3c0, 0x011035c0, 0x010c2360, 0x010c28e0,  # FMOD DSP: src/native/hot_dsp.h
                    0x01123b20}  # lzo1x_decompress_safe: src/native/hot_lzo.cpp
TRACE_HOOKS = True
ICACHE = True
PRE_HOOKS = {0xff2550: "Hook_ApplySystemSettings"}  # Outlast video settings apply: our render size (game_imports.cpp)
GATE_HOOKS = {}
