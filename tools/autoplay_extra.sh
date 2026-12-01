#!/bin/sh
# Local only (.git/info/exclude): frame-rate summary of an autoplay run directory.
L=$1/outlast-native.log
echo "--- fps"
grep -oE "perf: frame [0-9]+, [0-9.]+ fps" "$L" | awk '{f=$4+0; s+=f; n++; if(n==1||f<mn)mn=f; if(f>mx)mx=f} END {if(n) printf "%d samples, avg %.1f, min %.1f, max %.1f\n", n, s/n, mn, mx}'
grep -E "perf: (render thread|longest|stall)" "$L" | tail -4
