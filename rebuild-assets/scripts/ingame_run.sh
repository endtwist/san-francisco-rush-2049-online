#!/bin/bash
# ingame_run.sh STAGES...   the rebuilt stretch for the game, end to end (one heavy job at a time, nice 19):
#   scene    oneframe.py base + remaster of the whole stretch (the drive's eyes, 600 ft) into $R/oneframe/ingame
#   export   oneframe_export.py --bake (v2b's light baked on the GPU) into Rush2049-Mac/Resources/render2/track4, and the hide list
#   build    render2 + the web build + stage (build_all.sh)
#   capture  the recorded drive: render2 (r2) and the original (gl, lq) at 1920x1080 into $R/cap_ingame/{r2,gl,lq}
#   review   tools/rebuild/ingame_review.py into ~/Downloads/rush-rebuild-review/ingame
R=~/Source/rush-2049-online-lanes/rebuild
WT=$R/wt
B=/Applications/Blender.app/Contents/MacOS/Blender
export REBUILD_ROOT=$R REBUILD_PYTHON=$R/tools/venv/bin/python
export PLAYWRIGHT_DIR=${PLAYWRIGHT_DIR:-$HOME/Source/rush-2049-online-lanes/hostfix/tools/pw} PLAYWRIGHT_BROWSERS_PATH=${PLAYWRIGHT_BROWSERS_PATH:-$HOME/Source/rush-2049-online-lanes/hostfix/tools/pw/browsers}
set -o pipefail
for st in "$@"; do
  case $st in
    scene)
      bash $WT/rebuild-assets/scripts/of_run.sh $WT $R/oneframe/ingame base remaster -- --eyes $WT/tools/rebuild/ingame_eyes.json --radius 600 ${SCENE_ARGS:-} || exit 1;;
    export)
      nice -n 19 $B --background --disable-autoexec --python-exit-code 1 --python $WT/tools/rebuild/oneframe_export.py -- \
        $R/oneframe/ingame/remaster.blend $WT/Rush2049-Mac/Resources/render2/track4 --bake --bake-keep $R/oneframe/ingame/lightmap_linear.npy ${EXPORT_ARGS:-} > $R/logs/export.log 2>&1 || { echo EXPORT_FAIL; tail -30 $R/logs/export.log; exit 1; }
      grep -E "^BAKE|^BAKED|^GLTF|^MANIFEST|^TREES|^KEPT" $R/logs/export.log
      nice -n 19 $B --background --disable-autoexec $R/oneframe/ingame/base.blend --python $WT/tools/rebuild/oneframe_replaced.py -- \
        $WT/Rush2049-Mac/Resources/rebuild/track4_replaced.bin > $R/logs/replaced.log 2>&1 || { echo REPLACED_FAIL; exit 1; }
      tail -2 $R/logs/replaced.log;;
    build)
      nice -n 19 bash $WT/rebuild-assets/scripts/build_all.sh > $R/logs/build_all.log 2>&1; tail -2 $R/logs/build_all.log;;
    capture)
      for mode in r2 gl; do
        rm -rf $R/cap_ingame/$mode; mkdir -p $R/cap_ingame/$mode
        nice -n 19 bash $WT/rebuild-assets/scripts/replay.sh $mode $R/cap_ingame/$mode > $R/logs/replay_$mode.log 2>&1; tail -1 $R/logs/replay_$mode.log
      done
      rm -rf $R/cap_ingame/lq; mkdir -p $R/cap_ingame/lq
      nice -n 19 bash $WT/rebuild-assets/scripts/replay.sh gl $R/cap_ingame/lq RUSH_HQ=0 > $R/logs/replay_lq.log 2>&1; tail -1 $R/logs/replay_lq.log;;
    review)
      $R/tools/venv/bin/python -I $WT/tools/rebuild/ingame_review.py $R/cap_ingame/r2 $R/cap_ingame/gl $R/cap_ingame/lq \
        $HOME/Downloads/rush-rebuild-review/oneframe/v2b_remaster_f1429.png $HOME/Downloads/rush-rebuild-review/ingame/orig_1429_n64.png \
        $R/parity-cache/drive.json $HOME/Downloads/rush-rebuild-review/ingame $WT/Rush2049-Mac/Resources/render2/track4/track4_stretch.gltf;;
  esac
done
echo INGAME_RUN_DONE
