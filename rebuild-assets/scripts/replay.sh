#!/bin/bash
# replay.sh MODE OUTDIR [extra query]
R=~/Source/rush-2049-online-lanes/rebuild
MODE=$1; OUT=$2; EXTRA=${3:-}
cd $R/wt/web && (python3 serve.py --port 8095 --dir build > $R/logs/serve95.log 2>&1 &) ; sleep 2
export PLAYWRIGHT_DIR=${PLAYWRIGHT_DIR:?a folder whose node_modules holds playwright} PLAYWRIGHT_BROWSERS_PATH=${PLAYWRIGHT_BROWSERS_PATH:-~/Library/Caches/ms-playwright}
cd $R/wt && node tools/parity/replay.mjs --url http://127.0.0.1:8095/ --mode $MODE --script $R/parity-cache/drive.script --fields 1147:3:160 --out $OUT --w 1920 --h 1080 $( [ -n "$EXTRA" ] && echo --query "$EXTRA" ) --timeout 3000 ${R2SET:+--r2set $R2SET}
echo "REPLAY_EXIT $?"
pkill -f "serve.py --port 8095"
