#!/bin/bash
# run_e2e.sh NAME [online_e2e args...]: one online_e2e run into racefix/runs/NAME (URL default the base build :8571, LOBBY :8871)
name=$1; shift
export PLAYWRIGHT_DIR=~/Source/rush-2049-online-lanes/hostfix/tools/pw PLAYWRIGHT_BROWSERS_PATH=~/Source/rush-2049-online-lanes/hostfix/tools/pw/browsers
R=~/Source/rush-2049-online-lanes/racefix/runs
mkdir -p $R
cd ~/Source/rush-2049-online-lanes/racefix/wt
nice node web/test/online_e2e.mjs --url ${URL:-http://localhost:8571/} --lobby ${LOBBY:-http://localhost:8871} --invite $(cat ../invite.txt) --out $R/$name --gl metal "$@" > $R/$name.out 2>&1
echo "exit $?" >> $R/$name.out
tail -4 $R/$name.out
