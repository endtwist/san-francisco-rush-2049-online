#!/bin/bash
# tools/parity/run.sh — the parity judge of the rebuilt track (tools/parity/README.md). Exits non-zero on any failing check.
#
#   tools/parity/run.sh [--quick] [--out DIR] [--export EXPORT_DIR] [--url URL] [--geom-only] [--selfcheck] [--record] [--fresh-ref] [--whole-track]
#
#   A (always)   tools/parity/geom.py: the export's geometry against the game's own track data (no rendering)
#   B (not with --geom-only)  the recorded drive (tools/parity/record.sh; recorded once into $PARITY_CACHE, again with --record) played
#                back by the web build at URL (tools/parity/replay.mjs): the reference (the game's renderer, high quality, the original
#                track; cached per build and drive, again with --fresh-ref) and render2, then tools/parity/frames.py
#   --quick      A at the same density, B on the race's first 20 s (40 frames: the start, the stretch, the jump over its end crest)
#   --whole-track  render2 draws every race frame (RUSH_RENDER2_TRACK=1), judged everywhere as in the stretch; by default (the
#                shipping default) the game's own high-quality look draws outside the corridor and is judged there on track feel only
#   --selfcheck  B with a second reference run as the frames under test: the judge must pass the game against itself
# Writes DIR/report.md with its images (default /tmp/parity-report/<time>). nice 19; one browser at a time.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PY=${PY:-/opt/homebrew/bin/python3.13}
export PARITY_CACHE="${PARITY_CACHE:-/tmp/parity-cache}"
mkdir -p "$PARITY_CACHE"
# the scene lane's recorded closest eyes (tools/rebuild/camera_eyes.json on online/rebuild) join the camera envelope
[ -z "${PARITY_CAMERA_EYES:-}" ] && [ -f /tmp/online-rebuild/wt/tools/rebuild/camera_eyes.json ] && export PARITY_CAMERA_EYES=/tmp/online-rebuild/wt/tools/rebuild/camera_eyes.json
QUICK=0; WHOLE=0; QUERY=""; OUT=""; EXPORT=""; URL="${PARITY_URL:-http://127.0.0.1:8095/}"; GEOM_ONLY=0; SELF=0; RECORD=0; FRESH=0
while [ $# -gt 0 ]; do
  case "$1" in
    --quick) QUICK=1;; --whole-track) WHOLE=1; QUERY="${QUERY:+$QUERY&}RUSH_RENDER2_TRACK=1";; --query) QUERY="$2"; shift;; --out) OUT="$2"; shift;; --export) EXPORT="$2"; shift;; --url) URL="$2"; shift;;
    --geom-only) GEOM_ONLY=1;; --selfcheck) SELF=1;; --record) RECORD=1;; --fresh-ref) FRESH=1;;
    *) echo "usage: tools/parity/run.sh [--quick] [--out DIR] [--export DIR] [--url URL] [--geom-only] [--selfcheck] [--record] [--fresh-ref]"; exit 2;;
  esac; shift
done
OUT="${OUT:-/tmp/parity-report/$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$OUT"
status=0
EXP_ARG=(); [ -n "$EXPORT" ] && EXP_ARG=(--export "$EXPORT")
DRIVE="$PARITY_CACHE/drive"
TRACE_ARG=(); [ -f "$DRIVE.json" ] && TRACE_ARG=(--trace "$DRIVE.json")

echo "[parity] A: geometry -> $OUT"
nice -n 19 "$PY" -I "$HERE/geom.py" --out "$OUT" ${EXP_ARG[@]+"${EXP_ARG[@]}"} ${TRACE_ARG[@]+"${TRACE_ARG[@]}"} > "$OUT/geom.log" 2>&1 || status=1
grep '^\[parity\]' "$OUT/geom.log"

if [ $GEOM_ONLY = 0 ]; then
  if [ $RECORD = 1 ] || [ ! -f "$DRIVE.script" ]; then
    echo "[parity] B: recording the drive (headless game)"
    "$HERE/record.sh" "$DRIVE" > "$OUT/record.log" 2>&1 || { echo "[parity] recording failed (record.log)"; exit 1; }
    tail -1 "$OUT/record.log"
  fi
  GO=$("$PY" -c "import json;print(json.load(open('$DRIVE.json'))['go_field'])")
  END=$("$PY" -c "import json;print(json.load(open('$DRIVE.json'))['end_field'])")
  # quick: every 0.5 s of the race's first 20 s (the start, the stretch, the jump over its end crest at ~12 s); full: every 0.5 s of all 3 laps
if [ $QUICK = 1 ]; then FIELDS="$((GO + 30)):30:40"; else FIELDS="$GO:30:$(( (END - GO) / 30 ))"; fi
  KEY=$(printf '%s %s %s' "$URL" "$FIELDS" "$(shasum "$DRIVE.script" | cut -c1-12)" | shasum | cut -c1-12)
  REF="$PARITY_CACHE/ref_$KEY"
  if [ $FRESH = 1 ] || [ ! -f "$REF/stats_gl.json" ]; then
    echo "[parity] B: the reference (game renderer, original track) at $FIELDS"
    rm -rf "$REF"; mkdir -p "$REF"
    nice -n 19 node "$HERE/replay.mjs" --url "$URL" --mode gl --script "$DRIVE.script" --fields "$FIELDS" --out "$REF" > "$OUT/replay_gl.log" 2>&1 \
      || { echo "[parity] reference replay failed (replay_gl.log)"; exit 1; }
  fi
  if [ $SELF = 1 ]; then
    echo "[parity] B: self-check, a second reference run"
    TEST="$OUT/selfcheck"; mkdir -p "$TEST"
    nice -n 19 node "$HERE/replay.mjs" --url "$URL" --mode gl --script "$DRIVE.script" --fields "$FIELDS" --out "$TEST" > "$OUT/replay_gl2.log" 2>&1 || status=1
    INFO="$PARITY_CACHE/last_r2"; [ -d "$INFO" ] || INFO="$TEST"
    nice -n 19 "$PY" -I "$HERE/frames.py" --ref "$REF" --test "$TEST" --kind gl --info "$INFO" --trace "$DRIVE.json" --out "$OUT" > "$OUT/frames.log" 2>&1 || status=1
  else
    echo "[parity] B: render2"
    TEST="$OUT/r2"; mkdir -p "$TEST"
    nice -n 19 node "$HERE/replay.mjs" --url "$URL" --mode r2 --script "$DRIVE.script" --fields "$FIELDS" --out "$TEST" ${QUERY:+--query "$QUERY"} > "$OUT/replay_r2.log" 2>&1 || status=1
    # the coverage pass: the same frames with no sky and no fog, exposed bright: black is where render2 has no geometry (check 9)
    nice -n 19 node "$HERE/replay.mjs" --url "$URL" --mode r2 --prefix r2cov_ --r2set "sky:0,fog:0,fog_sky:0,moon:0,bloom:0,exposure_ev:6" \
      --script "$DRIVE.script" --fields "$FIELDS" --out "$TEST" ${QUERY:+--query "$QUERY"} > "$OUT/replay_r2cov.log" 2>&1 || status=1
    rm -rf "$PARITY_CACHE/last_r2"; cp -R "$TEST" "$PARITY_CACHE/last_r2"
    nice -n 19 "$PY" -I "$HERE/frames.py" --ref "$REF" --test "$TEST" --kind r2 --trace "$DRIVE.json" --export "${EXPORT:-$ROOT/Rush2049-Mac/Resources/render2/track4}" --out "$OUT" $([ $WHOLE = 1 ] && echo --whole-track) --crops > "$OUT/frames.log" 2>&1 || status=1
  fi
  tail -1 "$OUT/frames.log"
fi
"$PY" -I "$HERE/report.py" "$OUT" || status=1
echo "[parity] report: $OUT/report.md  ($([ $status = 0 ] && echo PASS || echo FAIL))"
exit $status
