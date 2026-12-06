#!/bin/bash
# det.sh: the native checks on the netstart tree (its game code is racefix's: the racefix lane's binaries, racefix/rbbin): the online native match and rollback_test determinism
# start), and rollback_test determinism from the online start (--start-after 1) and from the solo start (60)
R=~/Source/rush-2049-online-lanes/racefix; N=~/Source/rush-2049-online-lanes/netstart
RB=$R/rbbin/rollback_test
RES=$N/wt/Rush2049-Mac/Resources
O=$N/native
mkdir -p $O
(cd $N/wt/online && NET_GAME=$R/rbbin/net_game nice npx vitest run -c vitest.native.config.ts > $O/native_match.log 2>&1; echo "native_match rc $?"; grep -E "Tests |passed|failed" $O/native_match.log | tail -3)
run() { name=$1; shift; env "$@" > $O/$name.log 2>&1; echo "$name rc $? $(grep -h '^RESULT\|mismatches=' $O/$name.log | tr '\n' ' ')"; }
for sa in 1 60; do
  run race_sa$sa RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 6 --humans 2 --fields 900 --start-after $sa --delay 8 --force-every 50 --force-depth 8 --view --hash-out $O/race_sa$sa.txt
done
run jitter_sa1 RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 8 --humans 4 --fields 900 --start-after 1 --view --local-seats 1 --host-view-jitter
run vs0_sa1 RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 8 --humans 4 --fields 900 --start-after 1 --view --view-seat 0 --local-seats 1 --hash-out $O/vs0_sa1.txt
run vs2_sa1 RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 8 --humans 4 --fields 900 --start-after 1 --view --view-seat 2 --local-seats 1 --hash-out $O/vs2_sa1.txt
echo "view seat 0 vs 2: $(cmp -s $O/vs0_sa1.txt $O/vs2_sa1.txt && echo identical || echo DIFFER)"
run fin8_sa1 RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 8 --humans 8 --fields 13500 --start-after 1 --autopilot --local-seats 3 --view --view-seat 0 --force-every 50 --force-depth 12
echo DETDONE
