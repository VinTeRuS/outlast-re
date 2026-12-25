#!/bin/sh
# Regenerates the extra images (all, or the names given as arguments) (tools/recomp/x_*.py from tools/make_extra_configs.py), three at a time (the recompiler
# is single-threaded). Each needs re/<name>/functions.csv (~/outlast-re-data/ghidra/extras.sh). Unchanged files keep
# their mtime, so make rebuilds only the rest.
cd "$(dirname "$0")/.." || exit 1
one() {
  i=$1; b=$(sed -n 's/.*code at \(0x[0-9a-f]*\).*/\1/p' tools/recomp/x_$i.py)
  T=${TMPDIR:-/tmp}/ol_${i}_old; rm -rf "$T"; mkdir -p build/recomp/$i; cp -a build/recomp/$i "$T"; rm -f build/recomp/$i/*.c
  RECOMP_CONFIG=tools/recomp/x_$i.py python3 -I third_party/recompkit/recomp/data_entries.py > build/recomp_$i.entries.log 2>&1
  X87_EXITS_FILE=build/recomp/x87_exits_$i.json python3 -I third_party/recompkit/recomp/recomp.py --guard-disp --no-ret-target --config tools/recomp/x_$i.py \
    --functions all --split 400 --base $b --out build/recomp/$i > build/recomp_$i.log 2>&1 || echo "FAILED $i"
  n=0; for f in build/recomp/$i/*.c; do x=$(basename $f); if cmp -s $f $T/$x; then touch -r $T/$x $f; else n=$((n+1)); fi; done
  echo "$i: changed $n of $(ls build/recomp/$i/*.c | wc -l)"; rm -rf "$T"
}
{ if [ $# -gt 0 ]; then printf "%s\n" "$@"; else for c in tools/recomp/x_*.py; do c=${c#tools/recomp/x_}; echo ${c%.py}; done; fi; } | {
  while read s; do
    while [ "$(pgrep -c -u "$(id -u)" -f recompkit/recomp/recomp.py)" -ge 3 ]; do sleep 1; done
    one "$s" &
  done
  wait  # in the same subshell as the jobs: a wait after the pipeline would return at once
}
echo extras-done
