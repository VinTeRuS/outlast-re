#!/bin/sh
# Profile-guided optimisation of the recompiled code: counters collected on the desktop, used by the Android build.
# The Android build has no hot spot left (flat profile, top guest function 1.7%), so PGO is the one lever that acts on
# all of it. Front-end PGO (-fprofile-instr-*) counts per AST, so an x86-64 profile fits the arm64 compile.
#   tools/pgo.sh gen      instrumented desktop build (system clang + its runtime) -> build/native-pgo/outlast-native
#   run it to gameplay with an autoplay.txt in the run folder: the scenario's end writes $LLVM_PROFILE_FILE
#   tools/pgo.sh merge F  .profraw -> build/pgo/outlast.profdata (via text: the NDK's clang 19 reads no newer index)
#   tools/pgo.sh android  Android libmain.so with the profile -> build/android-pgo (copy over build/android, then android/build-apk.sh)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd); NDK_BIN=$HOME/Android/Sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin
case ${1:-} in
gen) make -C "$ROOT/src/native" -j4 OUT=../../build/native-pgo CC=clang CXX="clang++ -fprofile-instr-generate" \
        RECOMP_OPT=-O2 RECOMP_EXTRA=-fprofile-instr-generate ;;
merge) mkdir -p "$ROOT/build/pgo"; llvm-profdata merge --text -o "$ROOT/build/pgo/outlast.proftext" "$2"
       "$NDK_BIN/llvm-profdata" merge -o "$ROOT/build/pgo/outlast.profdata" "$ROOT/build/pgo/outlast.proftext" ;;
android) make -C "$ROOT/src/native" -j4 PLATFORM=android OUT=../../build/android-pgo/arm64-v8a \
        RECOMP_EXTRA="-DRECOMP_TSO -fprofile-instr-use=$ROOT/build/pgo/outlast.profdata -Wno-profile-instr-unprofiled" ;;
*) sed -n 2,9p "$0"; exit 2 ;;
esac
