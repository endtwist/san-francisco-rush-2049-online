#!/bin/bash
# phase2_run.sh STAGES...   phase 2: the approved phase 1f scene in the game on render2, end to end (one heavy job at a time, nice):
#   export   tools/rebuild/phase2_export.py (prep, bake, export) from rebuild-assets/oneframe/phase1f/remaster.blend into $R/p2/out,
#            installed into Rush2049-Mac/Resources/render2/track4 (tools/render2/scene_install.py), and the hide list (work files in $R/p2/work; EXPORT_STAGES to pick stages)
#   build    render2 + the web build + stage (build_all.sh)
#   match    render2's viewer from phase 1f's camera at field 1429 (headless Chrome, WebGPU) against v2_plus_f1429.png, per region
#            (tools/render2/match.py) into $P/match
#   capture  the recorded drive: render2 (r2) and the original (gl, lq) at 1920x1080 into $R/cap_p2/{r2,gl,lq}
#   review   tools/rebuild/ingame_review.py into $P/review
#   fps      tools/render2/ingame_fps.mjs, uncapped and vsync, into $P
# P: ~/Downloads/rush-rebuild-review/phase2
R=~/Source/rush-2049-online-lanes/rebuild
WT=$R/wt
P=${P:-$HOME/Downloads/rush-rebuild-review/phase2}
B=/Applications/Blender.app/Contents/MacOS/Blender
F=$WT/rebuild-assets/oneframe/${PHASE:-phase1g}   # (the current phase's scene; PHASE=phase1h etc.)
export REBUILD_ROOT=$R REBUILD_PYTHON=$R/tools/venv/bin/python
export PLAYWRIGHT_DIR=${PLAYWRIGHT_DIR:-$HOME/Source/rush-2049-online-lanes/hostfix/tools/pw} PLAYWRIGHT_BROWSERS_PATH=${PLAYWRIGHT_BROWSERS_PATH:-$HOME/Source/rush-2049-online-lanes/hostfix/tools/pw/browsers}
mkdir -p $R/logs $R/p2/work $P
set -o pipefail
for st in "$@"; do
  case $st in
    export)
      nice -n 10 $B --background --disable-autoexec --python-exit-code 1 --python $WT/tools/rebuild/phase2_export.py -- \
        $F/remaster.blend $R/p2/out $R/p2/work --stages ${EXPORT_STAGES:-prep,bake,export} ${EXPORT_ARGS:-} \
        > $R/logs/p2_export.log 2>&1 || { echo EXPORT_FAIL; tail -30 $R/logs/p2_export.log; exit 1; }
      grep -E "^(STRETCH|ROOMS|CLASSES|ATLAS|PAGE|LIGHTMAP|BAKED|KEPT|HIDE|GLTF|MANIFEST|EXPORT)" $R/logs/p2_export.log | cut -c1-200
      # (the export's work folder $R/p2/out -> the scene's folder: only the files the scene names)
      python3 -I $WT/tools/render2/scene_install.py $R/p2/out $WT/Rush2049-Mac/Resources/render2/track4 || exit 1;;
    build)
      nice -n 10 bash $WT/rebuild-assets/scripts/build_all.sh > $R/logs/build_all.log 2>&1; tail -2 $R/logs/build_all.log;;
    match)
      [ -f $R/p2/camera_f1429.json ] || nice -n 10 $B --background --disable-autoexec $F/remaster.blend --python $WT/tools/rebuild/phase2_camera.py -- $R/p2/camera_f1429.json > /dev/null 2>&1
      Q=$(python3 -c "import json;print(json.load(open('$R/p2/camera_f1429.json'))['query'])")
      (cd $WT && python3 web/serve.py --port 8096 --dir . > $R/logs/serve96.log 2>&1 &) ; sleep 2
      rm -rf $R/p2/shot; mkdir -p $R/p2/shot
      (cd $WT && node tools/render2/shoot.mjs --url http://127.0.0.1:8096/render2/web/viewer.html --out $R/p2/shot --cams v2 --frames 96 \
        --query "scene=../../Rush2049-Mac/Resources/render2/track4&$Q${MATCH_QUERY:+&$MATCH_QUERY}") 2>&1 | tail -3
      pkill -f "serve.py --port 8096"
      $R/tools/venv/bin/python -I $WT/tools/render2/match.py $R/p2/shot/r2_v2.png $F/review/v2_plus_f1429.png $F/regions_v2plus.png $P/match \
        ${PREV:+$PREV};;
    capture)
      for mode in r2 gl; do
        rm -rf $R/cap_p2/$mode; mkdir -p $R/cap_p2/$mode
        nice -n 10 bash $WT/rebuild-assets/scripts/replay.sh $mode $R/cap_p2/$mode > $R/logs/p2_replay_$mode.log 2>&1; tail -1 $R/logs/p2_replay_$mode.log
      done
      rm -rf $R/cap_p2/lq; mkdir -p $R/cap_p2/lq
      nice -n 10 bash $WT/rebuild-assets/scripts/replay.sh gl $R/cap_p2/lq RUSH_HQ=0 > $R/logs/p2_replay_lq.log 2>&1; tail -1 $R/logs/p2_replay_lq.log;;
    review)
      $R/tools/venv/bin/python -I $WT/tools/rebuild/ingame_review.py $R/cap_p2/r2 $R/cap_p2/gl $R/cap_p2/lq \
        $F/review/v2_plus_f1429.png $HOME/Downloads/rush-rebuild-review/ingame/orig_1429_n64.png \
        $R/parity-cache/drive.json $P/review $WT/Rush2049-Mac/Resources/render2/track4/track4_stretch.gltf;;
    fps)
      (cd $WT/web && python3 serve.py --port 8097 --dir build > $R/logs/serve97.log 2>&1 &) ; sleep 2
      for v in 0 1; do
        (cd $WT && node tools/render2/ingame_fps.mjs --url http://127.0.0.1:8097/ --script $R/parity-cache/drive.script --vsync $v --from 1150 --to 1620 \
          --out $P/fps_$([ $v = 1 ] && echo vsync || echo uncapped).json) 2>&1 | tail -2
      done
      pkill -f "serve.py --port 8097";;
  esac
done
echo PHASE2_RUN_DONE
