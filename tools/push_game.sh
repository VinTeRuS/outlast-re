#!/bin/sh
# Copies the game data the Android port needs to the phone (Android/data/com.outlastre.game/files/game):
# Binaries/Win32, OLGame, Engine, and the recompiled PhysX/APEX/audio DLLs from ~/outlast-re-data/extra -> game/extra.
# Re-running continues: items already complete on the phone (same size) are skipped.
G=~/outlast-re-data/game
D=/sdcard/Android/data/com.outlastre.game/files/game
set -e
adb shell mkdir -p $D/Binaries $D/extra
push() {  # local, remote
    l=$(du -sbL "$1" | cut -f1)
    r=$(adb shell "du -sb '$2' 2>/dev/null" | cut -f1)
    [ "$l" = "$r" ] && { echo "skip $1"; return; }
    echo "push $1 ($l bytes)"; adb push "$1" "$(dirname "$2")/" >/dev/null
}
push $G/Binaries/Win32 $D/Binaries/Win32
push $G/OLGame $D/OLGame
push $G/Engine $D/Engine
for f in ~/outlast-re-data/extra/*; do push "$f" "$D/extra/$(basename "$f")"; done
adb shell chmod -R a+rwX $D 2>/dev/null || true  # files the app created itself refuse; they are its own anyway
echo done
