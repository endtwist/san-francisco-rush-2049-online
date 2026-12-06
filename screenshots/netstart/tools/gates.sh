#!/bin/bash
# gates.sh: online_e2e race / battle / stunt and a whole race at the NYC-Irvine link, on the after build (:8585)
cd ~/Source/rush-2049-online-lanes/netstart
for a in "gate_battle --mode battle --race-seconds 45" "gate_stunt --mode stunt" "gate_race_nyc --delay 15 --jitter 10 --loss 0.005"; do
  URL=http://localhost:8585/ timeout 1500 ./run_e2e.sh $a > /dev/null 2>&1; n=${a%% *}
  echo "$n: $(grep -E 'PASS|FAIL' runs/$n.out | tail -1)"; grep -A8 "FAIL:" runs/$n.out | grep -E "^\[e2e [0-9.]+ s\]   " | head -6
done
