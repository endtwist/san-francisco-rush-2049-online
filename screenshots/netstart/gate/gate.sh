#!/bin/bash
# gate.sh: web/test/perf_gate.mjs before (racefix + trace, :8583) and after (netstart, :8585), alternating, 3 runs each, then the check
cd ~/Source/rush-2049-online-lanes/netstart/wt
export PLAYWRIGHT_DIR=~/Source/rush-2049-online-lanes/hostfix/tools/pw PLAYWRIGHT_BROWSERS_PATH=~/Source/rush-2049-online-lanes/hostfix/tools/pw/browsers
G=~/Source/rush-2049-online-lanes/netstart/gate
for k in 1 2 3; do
  for side in before:8583 after:8585; do n=${side%%:*}; port=${side##*:}
    nice node --max-old-space-size=8000 web/test/perf_gate.mjs run --url http://localhost:$port/ --lobby http://localhost:8881 --out $G --runs 1 --name ${n}$k > $G/${n}$k.check 2>&1
    mv $G/${n}${k}_1 $G/${n}$k; mv $G/${n}${k}_1.out $G/${n}$k.out; mv $G/${n}${k}_1.load $G/${n}$k.load
    echo "$n$k: $(cat $G/$n$k.load | tr '\n' ' ')"
  done
done
nice node --max-old-space-size=8000 web/test/perf_gate.mjs check $G/before1 $G/before2 $G/before3 > $G/before.md; echo "before rc $?"
nice node --max-old-space-size=8000 web/test/perf_gate.mjs check $G/after1 $G/after2 $G/after3 > $G/after.md; echo "after rc $?"
nice node --max-old-space-size=8000 web/test/perf_gate.mjs check --json $G/before1 $G/before2 $G/before3 $G/after1 $G/after2 $G/after3 > $G/figures.json
echo GATEDONE
