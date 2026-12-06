#!/bin/bash
# run_e2e.sh NAME [online_e2e args...]: one 2-page online_e2e run into netstart/runs/NAME on Metal (URL default the traced base :8583,
# LOBBY :8881), then the trace summary (web/test/net_trace.mjs)
name=$1; shift
export PLAYWRIGHT_DIR=~/Source/rush-2049-online-lanes/hostfix/tools/pw PLAYWRIGHT_BROWSERS_PATH=~/Source/rush-2049-online-lanes/hostfix/tools/pw/browsers
L=~/Source/rush-2049-online-lanes/netstart
R=$L/runs
mkdir -p $R
cd $L/wt
echo "load before: $(uptime | sed 's/.*averages: //')" > $R/$name.load
nice node web/test/online_e2e.mjs --pages 2 --url ${URL:-http://localhost:8583/} --lobby ${LOBBY:-http://localhost:8881} --out $R/$name --gl metal "$@" > $R/$name.out 2>&1
echo "exit $?" >> $R/$name.out
echo "load after: $(uptime | sed 's/.*averages: //')" >> $R/$name.load
tail -3 $R/$name.out
node web/test/net_trace.mjs $R/$name > $R/$name.trace.md 2>&1; cat $R/$name.trace.md
