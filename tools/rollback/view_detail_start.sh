#!/bin/bash
# tools/rollback/view_detail_start.sh -- two peers whose view detail differs from before the match start (one high quality, one not)
# make the same simulation: rollback_test's direct start (the online match's), with the view on, once without and once with
# --view-detail (gcb_set_view_detail before gcb_match_begin); every field's sim hash must be the same.
#   tools/rollback/view_detail_start.sh [FIELDS]   (needs tools/rollback/build.sh's rollback_test in $ROLLBACK_OUT, default /tmp/online-rollback/bin)
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ROLLBACK_OUT:-/tmp/online-rollback/bin}/rollback_test"
OUT="${VIEW_DETAIL_START_OUT:-/tmp/view_detail_start}"
FIELDS="${1:-120}"
mkdir -p "$OUT"
for k in rom high; do
  flag=""; [ $k = high ] && flag=--view-detail
  timeout 900 "$BIN" "$ROOT/Rush2049-Mac/Resources" --direct --players 2 --view $flag --fields "$FIELDS" --delay 1 --local-seats 0 \
    --hash-out "$OUT/$k.txt" > "$OUT/$k.log" 2>&1 || { echo "VIEW_DETAIL_START FAIL: the $k run failed (see $OUT/$k.log)"; exit 1; }
done
if cmp -s "$OUT/rom.txt" "$OUT/high.txt"; then
  echo "VIEW_DETAIL_START ok ($(wc -l < "$OUT/rom.txt") fields hash alike)"
else
  echo "VIEW_DETAIL_START FAIL: first difference: $(diff "$OUT/rom.txt" "$OUT/high.txt" | grep -m1 '^<')"
  exit 1
fi
