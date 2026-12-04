#!/bin/bash
# DXVK 1.10.3 (last 1.x, Vulkan 1.1 baseline) for GPUs whose driver has no Vulkan 1.3. Upstream v1.10.3 plus the
# native layer of dxvk-native 1.9.2b ported onto it (SDL2 WSI, native Windows/DirectX headers, meson native build)
# plus the Android adaptations, all in android/patches/dxvk110-native-android.patch. Shipped as libdxvk_d3d9_110.so
# (soname libdxvk_d3d9.so, like the 1.9 build); GameActivity prefers it over libdxvk_d3d9_19.so on Vulkan 1.1/1.2.
#   android/build-dxvk110.sh -> ~/outlast-re-data/android-deps-vk11/arm64-v8a/lib/libdxvk_d3d9_110.so (then build-apk.sh)
# Needs the deps from android/build-deps.sh (SDL2). DXVK110_TREE=dir builds that source tree as it is (development).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
DEPS=${DEPS_ROOT:-$HOME/outlast-re-data/android-deps}/arm64-v8a
VK11=${VK11_ROOT:-$HOME/outlast-re-data/android-deps-vk11}
SRC=${VK110_SRC:-$HOME/outlast-re-data/dxvk110-src}
TAG=v1.10.3

mkdir -p "$SRC" "$VK11/arm64-v8a/lib"
TREE=${DXVK110_TREE:-$SRC/dxvk-$TAG}
if [ -z "${DXVK110_TREE:-}" ] && [ ! -d "$TREE" ]; then
    curl -sL -o "$SRC/dxvk-$TAG.tar.gz" "https://github.com/doitsujin/dxvk/archive/refs/tags/$TAG.tar.gz"
    mkdir -p "$TREE"
    tar -xzf "$SRC/dxvk-$TAG.tar.gz" -C "$TREE" --strip-components=1
    patch -d "$TREE" -p1 < "$ROOT/android/patches/dxvk110-native-android.patch"
fi
TC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
cat > "$SRC/android-arm64-v8a.cross" <<EOF
[binaries]
c = '$TC/aarch64-linux-android26-clang'
cpp = '$TC/aarch64-linux-android26-clang++'
ar = '$TC/llvm-ar'
strip = '$TC/llvm-strip'
pkg-config = 'pkg-config'

[properties]
pkg_config_libdir = '$DEPS/lib/pkgconfig'
needs_exe_wrapper = true

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'
EOF
rm -rf "$SRC/build110"
# a separate prefix: the 1.9 build installs libdxvk_d3d9.so into $VK11 and must not be overwritten
meson setup "$SRC/build110" "$TREE" --cross-file "$SRC/android-arm64-v8a.cross" --buildtype release \
    --prefix "$SRC/prefix" -Ddxvk_native_force=true -Ddxvk_native_wsi=sdl2 -Denable_dxgi=false \
    -Denable_d3d10=false -Denable_d3d11=false \
    -Dc_args="-I$DEPS/include -I$DEPS/include/SDL2" -Dcpp_args="-I$DEPS/include -I$DEPS/include/SDL2" \
    -Dc_link_args="-L$DEPS/lib -static-libstdc++" -Dcpp_link_args="-L$DEPS/lib -static-libstdc++"
ninja -C "$SRC/build110" -j"${JOBS:-3}"
ninja -C "$SRC/build110" install
cp "$SRC/prefix/lib/libdxvk_d3d9.so" "$VK11/arm64-v8a/lib/libdxvk_d3d9_110.so"
