#!/bin/bash
# shot.sh OUTDIR QUERY   (the lane's web build, headless Chromium)
R=~/Source/rush-2049-online-lanes/rebuild
OUT=$1; Q=$2; GL=${GL:-swiftshader}
cd $R/wt/web && (python3 serve.py --port 8061 --dir build > $R/logs/serve.log 2>&1 &) ; sleep 2
export PLAYWRIGHT_DIR=${PLAYWRIGHT_DIR:?a folder whose node_modules holds playwright} PLAYWRIGHT_BROWSERS_PATH=${PLAYWRIGHT_BROWSERS_PATH:-~/Library/Caches/ms-playwright}
cd $R && node wt/web/test/browser_capture.mjs --url http://localhost:8061/ --query "$Q" --out $OUT --timeout 1500 $([ "$GL" = metal ] && echo --gl metal)
echo "SHOT_EXIT $?"
pkill -f "serve.py --port 8061"
