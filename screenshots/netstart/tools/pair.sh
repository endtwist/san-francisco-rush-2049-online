#!/bin/bash
# pair.sh NAME: one row before (the traced racefix base, :8583) then after (:${AFTER_PORT:-8585}) back to back, conditions.txt
cd ~/Source/rush-2049-online-lanes/netstart
C=$(cat conditions.txt)
for side in ${ORDER:-b:8583 a:${AFTER_PORT:-8585}}; do n=${side%%:*}; port=${side##*:}
  echo "== $1_$n load $(uptime | sed 's/.*averages: //') gpu $(ioreg -r -d 1 -w 0 -c IOAccelerator | grep -o '"Device Utilization %"=[0-9]*' | cut -d= -f2)"
  URL=http://localhost:$port/ timeout 1200 ./run_e2e.sh $1_$n $C $EXTRA 2>&1 | grep -E "PASS|FAIL|no net trace|^\| $1"
done
