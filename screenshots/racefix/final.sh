#!/bin/bash
# final.sh: the checks on the final build (build_fix3, 03baad7c8b315778; served on :8575 with the lobby on :8873)
R=~/Source/rush-2049-online-lanes/racefix
M=$R/build_fix3/rush2049_match.mjs
cd $R/wt/online && RUSH_MATCH_MODULE=$M nice npx vitest run > $R/logs/final_unit_online.log 2>&1; echo "unit online rc $? $(grep -E '^ +Tests ' $R/logs/final_unit_online.log)"
cd $R/wt/web/online && RUSH_MATCH_MODULE=$M nice npx vitest run > $R/logs/final_unit_webonline.log 2>&1; echo "unit web/online rc $? $(grep -E '^ +Tests ' $R/logs/final_unit_webonline.log)"
cd $R/wt/online && RUSH_MATCH_MODULE=$R/build_base/rush2049_match.mjs RUSH_MATCH_MODULE_NEW=$M RUSH_RESOURCES=../Rush2049-Mac/Resources nice npx tsx $R/revalidate_check.ts > $R/logs/final_revalidate.log 2>&1; echo "revalidate rc $? $(grep '"ok"' $R/logs/final_revalidate.log)"
cd $R && nice ./native_build.sh > logs/final_native_build.log 2>&1; echo "native build rc $?"
RB=$R/rbbin/rollback_test; RES=$R/wt/Rush2049-Mac/Resources; O=$R/native
(cd $R/wt/online && NET_GAME=$R/rbbin/net_game nice npx vitest run -c vitest.native.config.ts > $O/final_native_match.log 2>&1; echo "native match rc $? $(grep -E '^ +Tests ' $O/final_native_match.log)")
run() { name=$1; shift; env "$@" > $O/$name.log 2>&1; echo "$name rc $? $(grep -h '^RESULT\|mismatches=' $O/$name.log | tr '\n' ' ')"; }
run final_race_sa10 RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 6 --humans 2 --fields 900 --start-after 10 --delay 8 --force-every 50 --force-depth 8 --view --hash-out $O/final_race_sa10.txt
run final_jitter_sa10 RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 8 --humans 4 --fields 900 --start-after 10 --view --local-seats 1 --host-view-jitter
run final_vs0_sa10 RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 8 --humans 4 --fields 900 --start-after 10 --view --view-seat 0 --local-seats 1 --hash-out $O/final_vs0_sa10.txt
run final_vs2_sa10 RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 8 --humans 4 --fields 900 --start-after 10 --view --view-seat 2 --local-seats 1 --hash-out $O/final_vs2_sa10.txt
echo "view seat 0 vs 2: $(cmp -s $O/final_vs0_sa10.txt $O/final_vs2_sa10.txt && echo identical || echo DIFFER)"
RUSH_SOUND_TRACE=1 RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 8 --humans 1 --fields 300 --start-after 10 --view > $O/sound_start_after_10.log 2>&1
echo "sound sa10: $(grep -E 'id (75|76|77|78) ' $O/sound_start_after_10.log | grep -v resim | tr '\n' ';')"
cd $R
export URL=http://localhost:8575/ LOBBY=http://localhost:8873
for a in "final_p1_av --pages 1 --laps 1 --track 0 --sound 1 --video 1" "final_p2_av --pages 2 --laps 1 --track 0 --sound 1 --video 1" "final_p2_pagepath --pages 2 --laps 1 --track 0"; do
  ./run_e2e.sh $a > /dev/null 2>&1; n=${a%% *}; echo "$n: $(grep -E 'PASS|FAIL' runs/$n.out | tail -1)"
done
run final_fin8_sa10 RB_BUILD_AT_SUBMIT=1 nice $RB $RES --cars 8 --humans 8 --fields 13500 --start-after 10 --autopilot --local-seats 3 --view --view-seat 0 --force-every 50 --force-depth 12
echo FINALDONE
