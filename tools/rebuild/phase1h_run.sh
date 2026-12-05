#!/bin/sh
# tools/rebuild/phase1h_run.sh -- phase 1h end to end, as phase 1g (tools/rebuild/phase1g_run.sh), and:
#   - the structures phase 1g's audit graded worse than phase 1f's restored from phase 1f's scene first (tools/rebuild/phase1h_restore.txt,
#     oneframe.py --restore-from), then fixed forward with everything else (the lot clip, its floating leftovers pruned, the road clear)
#   - the intersection and floating check's totals in the log (INTERSECT_TOTALS)
#   - the no-regression check (tools/rebuild/regress_check.py) once the self-audit is in $O/review/audit: against phase 1g's audit,
#     and phase 1f's for what phase 1g did not grade; a structure, crop or frame graded worse fails the run (exit 1)
#   Blender and Cycles under nice, one job at a time. SKIP_<STEP>=1 skips a step. REBUILD_PYTHON: a Python with numpy, scipy, Pillow.
#   usage: tools/rebuild/phase1h_run.sh [REVIEW_DIR]
set -e
cd "$(dirname "$0")/../.."
B=${BLENDER:-/Applications/Blender.app/Contents/MacOS/Blender}
O=rebuild-assets/oneframe/phase1h
R=${1:-$HOME/Downloads/rush-rebuild-review/phase1h}
T=${THREADS:-6}
export REVIEW_PHASE="phase 1h"
run() { nice -n 10 "$B" --background --disable-autoexec --python-exit-code 1 "$@"; }
mkdir -p $O
[ -n "$SKIP_BUILD" ] || run --python tools/rebuild/oneframe.py -- phase1b $O --from rebuild-assets/oneframe/v2/remaster.blend \
  --stretch-base rebuild-assets/oneframe/ingame/base.blend \
  --restore-from rebuild-assets/oneframe/phase1f/remaster.blend --restore-list tools/rebuild/phase1h_restore.txt
[ -n "$SKIP_ISECT" ] || run $O/remaster.blend --python tools/rebuild/intersections.py -- $O/structures.json $O/intersections.tsv | grep -E "^(GROUND|OVERLAP_PAIRS)" | sed 's/^/INTERSECT_TOTALS /'
[ -n "$SKIP_AUDIT" ] || { run $O/remaster.blend --python tools/rebuild/game_objects.py -- $O/game_objects.json && run $O/remaster.blend --python tools/rebuild/structures.py -- $O rebuild-assets/oneframe/phase1b/identify; }
[ -n "$SKIP_GATE" ] || { run --python tools/rebuild/oneframe.py -- gate1b $O --threads $T && "$REBUILD_PYTHON" -I tools/rebuild/phase1b_gate.py $O/gate; }
[ -n "$SKIP_CROPS" ] || run --python tools/rebuild/oneframe.py -- crops1b $O --samples 48 --threads $T
[ -n "$SKIP_SV" ] || run --python tools/rebuild/oneframe.py -- structviews $O --samples 32 --threads $T ${SV_ONLY:+--only $SV_ONLY}
[ -n "$SKIP_FRAME" ] || run --python tools/rebuild/oneframe.py -- render $O --samples 256 --threads $T
# (phase 1h lane 5: the drive frames' light retargeted to the original GL frames' levels (tools/rebuild/lum_check.py; context fill 3.0
# read about 2x GL on walls and sky and 3.5-4.5x on the road): a dim fill, the ground's fill alone, 0.7 EV down, the sky's light 0.8,
# the lit windows 2x -- the walls dark and the lit windows the accents)
DRIVE_LIGHT=${DRIVE_LIGHT:-"--context-fill 0.8 --ground-fill 0.3 --exposure -0.4 --world-scale 0.8 --window-glow 2.0"}
for f in ${DRIVE_FIELDS:-1150 1381 1387 1429 1600}; do
  [ -n "$SKIP_DRIVE" ] || run --python tools/rebuild/oneframe.py -- render $O --samples 256 --threads $T --stretch --camera tools/rebuild/oneframe_camera_f$f.json --tag _f$f $DRIVE_LIGHT
done
[ -n "$SKIP_MASKS" ] || { run $O/remaster.blend --python tools/rebuild/v2b_regions.py -- $O/regions_v2plus.png && run $O/remaster.blend --python tools/rebuild/phase1_masks.py -- $O/buildings.png; }
[ -n "$SKIP_REVIEW" ] || "$REBUILD_PYTHON" -I tools/rebuild/phase1f_review.py $O rebuild-assets/oneframe/phase1 rebuild-assets/oneframe/v2 rebuild-assets/ingame/captures "$R"
mkdir -p "$R" && cp $O/intersections.tsv "$R/" 2>/dev/null || true
if [ -z "$SKIP_REGRESS" ] && [ -d $O/review/audit ]; then
  python3 -I tools/rebuild/regress_check.py $O/review/audit rebuild-assets/oneframe/phase1g/review/audit --out $O/review/regress_vs_1g.tsv || { echo PHASE1H_REGRESSION; exit 1; }
fi
echo PHASE1H_DONE
