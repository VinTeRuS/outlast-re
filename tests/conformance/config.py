# Recompiler config for the conformance tests (see tools/recomp/game.py): one exe per run, chosen by CONF_EXE / CONF_CSV.
import os

IMAGE = os.environ["CONF_EXE"]
FUNCTIONS_CSV = os.environ["CONF_CSV"]
EXTRA_FUNCTIONS = "/nonexistent"
# setjmp/longjmp helpers of the test (hand-written asm in t.h), addresses from the symbol table
SETJMP_TARGETS = {int(a, 16) for a in os.environ.get("CONF_SETJMP", "").split()}
LONGJMP_TARGETS = {int(a, 16) for a in os.environ.get("CONF_LONGJMP", "").split()}
INLINE_HELPERS = {}
