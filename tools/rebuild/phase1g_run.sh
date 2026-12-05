#!/bin/sh
# tools/rebuild/phase1g_run.sh -- phase 1g end to end (as phase 1d's, with each building's 3/4 view: oneframe.py structviews) (Blender and Cycles under nice, one job at a time): the scene (as phase 1b, with
#   the props as identified and the stand-in ground for the drive's other cameras), field 1429 at v2's settings (CPU, 256 samples,
#   AgX Punchy, exposure 0.3), the drive's cameras at fields 1150, 1381 and 1600, the crops, the layout gate, the masks and the review
#   set (tools/rebuild/phase1f_review.py) into REVIEW_DIR. The drive's context frames get an even fill (--context-fill), labelled;
#   field 1429 keeps v2's lighting.   SKIP_<STEP>=1 skips a step.
#   REBUILD_PYTHON: a Python with numpy, scipy and Pillow.   usage: tools/rebuild/phase1g_run.sh [REVIEW_DIR]
set -e
cd "$(dirname "$0")/../.."
B=${BLENDER:-/Applications/Blender.app/Contents/MacOS/Blender}
O=rebuild-assets/oneframe/phase1g
R=${1:-$HOME/Downloads/rush-rebuild-review/phase1g}
T=${THREADS:-6}
run() { nice -n 10 "$B" --background --disable-autoexec --python-exit-code 1 "$@"; }
[ -n "$SKIP_BUILD" ] || run --python tools/rebuild/oneframe.py -- phase1b $O --from rebuild-assets/oneframe/v2/remaster.blend --stretch-base rebuild-assets/oneframe/ingame/base.blend
# (phase 1g) the intersection and floating check on the built scene: OUT/intersections.tsv (and its totals in the log)
[ -n "$SKIP_ISECT" ] || run $O/remaster.blend --python tools/rebuild/intersections.py -- $O/structures.json $O/intersections.tsv
[ -n "$SKIP_AUDIT" ] || { run $O/remaster.blend --python tools/rebuild/game_objects.py -- $O/game_objects.json && run $O/remaster.blend --python tools/rebuild/structures.py -- $O rebuild-assets/oneframe/phase1b/identify; }
[ -n "$SKIP_GATE" ] || { run --python tools/rebuild/oneframe.py -- gate1b $O --threads $T && "$REBUILD_PYTHON" -I tools/rebuild/phase1b_gate.py $O/gate; }
[ -n "$SKIP_CROPS" ] || run --python tools/rebuild/oneframe.py -- crops1b $O --samples 48 --threads $T
[ -n "$SKIP_SV" ] || run --python tools/rebuild/oneframe.py -- structviews $O --samples 32 --threads $T
[ -n "$SKIP_FRAME" ] || run --python tools/rebuild/oneframe.py -- render $O --samples 256 --threads $T
for f in 1150 1381 1600; do
  [ -n "$SKIP_DRIVE" ] || run --python tools/rebuild/oneframe.py -- render $O --samples 256 --threads $T --stretch --camera tools/rebuild/oneframe_camera_f$f.json --tag _f$f --context-fill 3.0
done
[ -n "$SKIP_MASKS" ] || { run $O/remaster.blend --python tools/rebuild/v2b_regions.py -- $O/regions_v2plus.png && run $O/remaster.blend --python tools/rebuild/phase1_masks.py -- $O/buildings.png; }
[ -n "$SKIP_REVIEW" ] || "$REBUILD_PYTHON" -I tools/rebuild/phase1f_review.py $O rebuild-assets/oneframe/phase1 rebuild-assets/oneframe/v2 rebuild-assets/ingame/captures "$R"
mkdir -p "$R" && cp $O/intersections.tsv "$R/" 2>/dev/null
echo PHASE1G_DONE
