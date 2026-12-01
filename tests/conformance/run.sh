#!/bin/sh
# Builds every test, runs it under Wine and recompiled on the native host, prints PASS/FAIL per test.
# Usage: tests/conformance/run.sh [test ...]   (default: all)
cd "$(dirname "$0")" || exit 1
B=../../build/conf
mkdir -p $B/tmp
export TMPDIR=$PWD/$B/tmp
tests=${*:-$(ls src/*.c | sed 's|src/||; s|\.c$||')}
rm -f $(for t in $tests; do echo $B/$t.result; done)
make -k -j"$(nproc)" $(for t in $tests; do echo $B/$t.result; done) >$B/make.log 2>&1 || true
rc=0
for t in $tests; do
    if [ "$(cat $B/$t.result 2>/dev/null)" = PASS ]; then
        echo "PASS $t"
    else
        echo "FAIL $t"
        rc=1
        if [ -f $B/$t.wine.out ] && [ -f $B/$t.native.out ]; then
            diff $B/$t.wine.out $B/$t.native.out | head -8 | cut -c1-110 | sed 's/^/    /'
        else
            echo "    (build failed, see build/conf/make.log)"
        fi
    fi
done
exit $rc
