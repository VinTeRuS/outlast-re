#!/bin/sh
# Headless run (no window on the user's screen, no sound): run-headless.sh [seconds]
T=${1:-120}; ROOT=$(cd "$(dirname "$0")/.." && pwd)
RUN_DIR=${RUN_DIR:-$HOME/outlast-re-data/native_run}; mkdir -p "$RUN_DIR"; cd "$RUN_DIR" || exit 1  # one per parallel worker
DXVK_CONFIG="d3d9.presentInterval = 0" OUTLASTRE_CREDIT="Outlast Android port by VinTeRuS" OUTLASTRE_AUDIO=${AUDIO:-0} OUTLASTRE_WINDOWED=1 SDL_VIDEODRIVER=x11 \
MESA_VK_WSI_DEBUG=sw SDL_AUDIODRIVER=dummy timeout -s KILL "$T" nice -n 19 xvfb-run -a -s "-screen 0 1280x720x24" \
"$ROOT"/build/native/outlast-native ~/outlast-re-data/game > run.out 2>&1
echo rc=$?; tail -${LINES_TAIL:-25} outlast-native.log
