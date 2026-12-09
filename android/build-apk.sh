#!/bin/bash
# Packages the APK without Gradle: SDL's Java activity + ours -> classes.dex, the manifest -> aapt2, native
# libraries for the requested ABIs, then zipalign and apksigner (debug key).
#
# Usage: android/build-apk.sh [abi ...]          (default: arm64-v8a)
# Needs: build/android/<abi>/libmain.so (make -C src/native PLATFORM=android ABI=<abi>) and the libraries from
# android/build-deps.sh in $DEPS_ROOT/<abi>/lib. Output: build/apk/outlast.apk
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
SDK=${ANDROID_HOME:-$HOME/Android/Sdk}
BUILD_TOOLS=${BUILD_TOOLS:-$SDK/build-tools/36.0.0}
PLATFORM_JAR=${PLATFORM_JAR:-$SDK/platforms/android-35/android.jar}
DEPS_ROOT=${DEPS_ROOT:-$HOME/outlast-re-data/android-deps-fsr}  # DXVK fork (VinTeRuS/dxvk android) build
TURNIP_ROOT=${TURNIP_ROOT:-$HOME/outlast-re-data/android-turnip}
SDL_SRC=${SDL_SRC:-$HOME/proto-re-data/android-deps-src/SDL2}
KEYSTORE=${KEYSTORE:-$HOME/.android/debug.keystore}
ABIS=("${@:-arm64-v8a}")

OUT=$ROOT/build/apk
rm -rf "$OUT"
mkdir -p "$OUT/classes" "$OUT/dex" "$OUT/pkg"

# Java: SDL's activity classes plus ours.
javac --release 11 -encoding UTF-8 -nowarn -cp "$PLATFORM_JAR" -d "$OUT/classes" \
    "$SDL_SRC"/android-project/app/src/main/java/org/libsdl/app/*.java "$ROOT"/android/java/com/outlastre/game/*.java
"$BUILD_TOOLS/d8" --release --min-api 26 --lib "$PLATFORM_JAR" --output "$OUT/dex" \
    $(find "$OUT/classes" -name '*.class')

# Resources (launcher icon; tools/make_icon.py draws it).
"$BUILD_TOOLS/aapt2" compile --dir "$ROOT/android/res" -o "$OUT/res.zip"
# The game's own icon from the user's own game folder replaces the drawn one (not stored in the repo).
GAME_ICON_DIR=${OUTLASTRE_GAME:-$HOME/outlast-re-data/game}
GAME_RES=()
if ls "$GAME_ICON_DIR"/goggame-*.ico >/dev/null 2>&1; then
    rm -rf "$OUT/res_game"
    python3 -I "$ROOT/tools/icon_from_game.py" "$GAME_ICON_DIR" "$OUT/res_game"
    "$BUILD_TOOLS/aapt2" compile --dir "$OUT/res_game" -o "$OUT/res_game.zip"
    GAME_RES=(-R "$OUT/res_game.zip")
fi
"$BUILD_TOOLS/aapt2" link -o "$OUT/base.apk" -I "$PLATFORM_JAR" --manifest "$ROOT/android/AndroidManifest.xml" \
    -R "$OUT/res.zip" "${GAME_RES[@]}" --auto-add-overlay --min-sdk-version 29 --target-sdk-version 35

cp "$OUT/dex/classes.dex" "$OUT/pkg/"
for abi in "${ABIS[@]}"; do
    mkdir -p "$OUT/pkg/lib/$abi"
    # 0.1.8 shipped a stock DXVK by mistake: the swap chain was recreated (GPU idle wait) every frame -> refuse that
    grep -q DXVK_WINDOW_SIZE "$DEPS_ROOT/$abi/lib/libdxvk_d3d9.so" || { echo "$DEPS_ROOT: libdxvk_d3d9.so is not the DXVK fork" >&2; exit 1; }
    cp "${LIBMAIN_DIR:-$ROOT/build/android/$abi}/libmain.so" "$DEPS_ROOT/$abi"/lib/lib{SDL2,dxvk_d3d9,FAudio}.so "$OUT/pkg/lib/$abi/"
    # DXVK 1.9.2 (android/build-dxvk19.sh) and 1.10.3 (android/build-dxvk110.sh) for GPUs with only Vulkan 1.1:
    # GameActivity.dxvkLibrary loads one of them instead of DXVK 2.x. DXVK19= leaves both out.
    DXVK19=${DXVK19-$HOME/outlast-re-data/android-deps-vk11}
    if [ -n "$DXVK19" ] && [ -e "$DXVK19/$abi/lib/libdxvk_d3d9.so" ]; then
        cp "$DXVK19/$abi/lib/libdxvk_d3d9.so" "$OUT/pkg/lib/$abi/libdxvk_d3d9_19.so"
    fi
    if [ -n "$DXVK19" ] && [ -e "$DXVK19/$abi/lib/libdxvk_d3d9_110.so" ]; then
        cp "$DXVK19/$abi/lib/libdxvk_d3d9_110.so" "$OUT/pkg/lib/$abi/libdxvk_d3d9_110.so"
    fi
    # arm64: libmain.so targets ARMv8.2 + RCpc; the ARMv8.0 build for older cores (make ... ARM_ARCH=armv8-a
    # OUT=../../build/android/arm64-v8a-v80) ships next to it, GameActivity picks one at run time.
    # The Turnip probe program (an executable, named like a library so the installer extracts it with the rest).
    if [ -e "$ROOT/build/android/$abi/libturnipprobe.so" ]; then
        cp "$ROOT/build/android/$abi/libturnipprobe.so" "$OUT/pkg/lib/$abi/"
    fi
    if [ -e "$ROOT/build/android/$abi-v80/libmain.so" ]; then
        cp "$ROOT/build/android/$abi-v80/libmain.so" "$OUT/pkg/lib/$abi/libmain_v80.so"
    fi
    # Adreno: Turnip and the adrenotools hooks (android/build-turnip.sh), when built
    if [ "$abi" = arm64-v8a ] && [ -e "$TURNIP_ROOT/lib/libvulkan_freedreno.so" ]; then
        cp "$TURNIP_ROOT"/lib/*.so "$OUT/pkg/lib/$abi/"
    fi
    # 0.1.9 shipped without Turnip (libmain built while android-turnip was missing): every Adreno crashed at start
    if [ "$abi" = arm64-v8a ]; then
        for f in "$OUT/pkg/lib/$abi/libvulkan_freedreno.so"; do [ -e "$f" ] || { echo "no Turnip in the APK" >&2; exit 1; }; done
        for f in "$OUT/pkg/lib/$abi"/libmain.so "$OUT/pkg/lib/$abi"/libmain_v80.so; do [ -e "$f" ] || continue; grep -q LoadTurnip "$f" || { echo "$f: built without Turnip" >&2; exit 1; }; done
    fi
    "$SDK"/ndk/*/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip --strip-unneeded "$OUT/pkg/lib/$abi"/*.so
done
(cd "$OUT/pkg" && zip -q -r "$OUT/base.apk" classes.dex lib)

"$BUILD_TOOLS/zipalign" -P 16 -f 4 "$OUT/base.apk" "$OUT/aligned.apk"
"$BUILD_TOOLS/apksigner" sign --ks "$KEYSTORE" --ks-pass pass:android --key-pass pass:android \
    --out "$OUT/outlast.apk" "$OUT/aligned.apk"
ls -la "$OUT/outlast.apk"
