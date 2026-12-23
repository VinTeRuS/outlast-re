#!/bin/sh
# Headless run with scripted input and screenshots: run-input.sh SECS "INPUT" "SHOT_FRAMES"
# INPUT = "<frame>:<SDL key name>,<frame>:click:<x>,<y>,wait:<text>,..." (user32.cpp), shots land in $RUN_DIR/shot_<frame>.png
#   Frames are absolute until a "wait:<text>" entry: the script then pauses (after the entries before it finished) until a
#   line containing <text> (no commas) is logged, and the frames after it count from that moment ("+60:Return").
#   Example: "wait:ActivateLevel dlc_mainmenugame,+100:Down,+160:Return"  (shot frames stay absolute)
T=${1:-120}; ROOT=$(cd "$(dirname "$0")/.." && pwd)
RUN_DIR=${RUN_DIR:-$HOME/outlast-re-data/native_run}; mkdir -p "$RUN_DIR"; cd "$RUN_DIR" || exit 1  # one per parallel worker
rm -f shot_*.ppm shot_*.png
OUTLASTRE_INPUT="$2" OUTLASTRE_SHOT="$3" DXVK_CONFIG="d3d9.presentInterval = 0" OUTLASTRE_CREDIT="Outlast Android port by VinTeRuS" OUTLASTRE_AUDIO=${AUDIO:-0} OUTLASTRE_WINDOWED=1 SDL_VIDEODRIVER=x11 \
MESA_VK_WSI_DEBUG=sw SDL_AUDIODRIVER=dummy timeout -s KILL "$T" nice -n 19 xvfb-run -a -s "-screen 0 1280x720x24" \
"$ROOT"/build/native/outlast-native ~/outlast-re-data/game > run.out 2>&1
python3 - <<'P'
from PIL import Image
import glob
for f in sorted(glob.glob('shot_*.ppm')):  # the cwd is RUN_DIR
    Image.open(f).save(f.replace('.ppm','.png')); print(f.replace('.ppm','.png'))
P
