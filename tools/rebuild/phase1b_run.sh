#!/bin/sh
# tools/rebuild/phase1b_run.sh -- phase 1b end to end (Blender and Cycles under nice, one job at a time):
#   the scene (v2's, its sidewalks and wash as phase 1, every building of the stretch from its own spec), field 1429 at v2's settings
#   (CPU, 256 samples, AgX Punchy, exposure 0.3), the drive's cameras at fields 1150, 1381 and 1600, a crop set per facade key, the
#   masks, and the review set (tools/rebuild/phase1b_review.py) into REVIEW_DIR.
#   REBUILD_PYTHON: a Python with numpy, scipy and Pillow.   usage: tools/rebuild/phase1b_run.sh [REVIEW_DIR]
set -e
cd "$(dirname "$0")/../.."
B=${BLENDER:-/Applications/Blender.app/Contents/MacOS/Blender}
O=rebuild-assets/oneframe/phase1b
R=${1:-$HOME/Downloads/rush-rebuild-review/phase1b}
T=${THREADS:-6}
run() { nice -n 10 "$B" --background --disable-autoexec --python-exit-code 1 "$@"; }
[ -n "$SKIP_BUILD" ] || run --python tools/rebuild/oneframe.py -- phase1b $O --from rebuild-assets/oneframe/v2/remaster.blend --stretch-base rebuild-assets/oneframe/ingame/base.blend
[ -n "$SKIP_FRAME" ] || run --python tools/rebuild/oneframe.py -- render $O --samples 256 --threads $T
for f in 1150 1381 1600; do
  [ -n "$SKIP_DRIVE" ] || run --python tools/rebuild/oneframe.py -- render $O --samples 256 --threads $T --stretch --camera tools/rebuild/oneframe_camera_f$f.json --tag _f$f
done
[ -n "$SKIP_CROPS" ] || run --python tools/rebuild/oneframe.py -- crops1b $O --samples 48 --threads $T
[ -n "$SKIP_GATE" ] || { run --python tools/rebuild/oneframe.py -- gate1b $O --threads $T && "$REBUILD_PYTHON" -I tools/rebuild/phase1b_gate.py $O/gate; }
run $O/remaster.blend --python tools/rebuild/v2b_regions.py -- $O/regions_v2plus.png
run $O/remaster.blend --python tools/rebuild/phase1_masks.py -- $O/buildings.png
"$REBUILD_PYTHON" -I tools/rebuild/phase1b_review.py $O rebuild-assets/oneframe/phase1 rebuild-assets/oneframe/v2 rebuild-assets/ingame/captures "$R"
echo PHASE1B_DONE
