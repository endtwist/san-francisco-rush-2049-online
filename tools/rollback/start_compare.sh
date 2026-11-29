#!/bin/bash
# tools/rollback/start_compare.sh -- the direct match start (game/race/match_start.h) against the menu-driven quick start, per mode.
# For each case both starts run in rollback_test with the same seed and the same scripted pads, and write the race state by name
# (rb_state.c: the race's set-up, then every car's state every 60 ticks) from tick -1 on; the two files must be identical.
#   tools/rollback/start_compare.sh [FIELDS]   (needs tools/rollback/build.sh's rollback_test in $ROLLBACK_OUT, default /tmp/online-rollback/bin)
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ROLLBACK_OUT:-/tmp/online-rollback/bin}/rollback_test"
OUT="${START_COMPARE_OUT:-/tmp/start_compare}"
FIELDS="${1:-1200}"
mkdir -p "$OUT"
# name | the case's options (the quick start reaches: a race of 1 or 2 players, battle of 2, stunt of 1)
CASES=(
  "race_1p|--venue 0 --car 2 --players 1"
  "race_2p|--venue 0 --car 2 --players 2"
  "race_t3_2p|--venue 2 --car 4 --players 2"
  "battle_2p|--venue 6 --car 2 --players 2 --mode battle"
  "battle_b4_2p|--venue 9 --car 3 --players 2 --mode battle"
  "stunt_1p|--venue 14 --car 2 --players 1 --mode stunt"
)
fail=0
for c in "${CASES[@]}"; do
  name="${c%%|*}"; opts="${c#*|}"
  for k in menu direct; do
    flag=""; [ $k = direct ] && flag=--direct
    timeout 900 "$BIN" "$ROOT/Rush2049-Mac/Resources" $flag $opts --fields "$FIELDS" --delay 1 --local-seats 0 --state-out "$OUT/$name.$k.txt" \
      > "$OUT/$name.$k.log" 2>&1 || { echo "START_COMPARE $name: the $k start failed (see $OUT/$name.$k.log)"; fail=1; continue 2; }
  done
  lines=$(wc -l < "$OUT/$name.menu.txt")
  differ=$(diff "$OUT/$name.menu.txt" "$OUT/$name.direct.txt" | grep -c '^<')
  menu_field=$(grep -o 'start_field=[0-9]*' "$OUT/$name.menu.log"); direct_field=$(grep -o 'start_field=[0-9]*' "$OUT/$name.direct.log")
  echo "START_COMPARE $name lines=$lines differ=$differ menu_${menu_field} direct_${direct_field}"
  [ "$differ" = 0 ] || fail=1
done
echo "START_COMPARE $([ $fail = 0 ] && echo ok || echo FAIL)"
exit $fail
