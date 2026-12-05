#!/bin/bash
# tools/playable/seats16_test.sh — the 16-seat check (NEW, race_seats.h): each mode run with a host's match of 16 seats to its results.
#   GC_BUILD_DIR=/tmp/<key> tools/playable/seats16_test.sh [OUTDIR] [CASE ...]
# A case is NAME SCRIPT SEATS AUTOPILOT FIELDS RESULT_STATE: tools/playable/run with --seats SEATS (cars:humans:local views) and --autopilot
# AUTOPILOT (the last N humans' cars driven by the game's AI: the remote seats, and the local one too so the race ends; 0: none, the battle and
# stunt scripts drive the remote seats' pads, the arena modes have no AI driver) for FIELDS fields. A case
# passes when the run has no fault and the game state reaches RESULT_STATE (the results screen of the mode). The per-case log and the SEATS lines
# (every car's laps, place and position) are in OUTDIR; with SEATS16_FRAMES=1 a frame of the start and of the results is rendered there too
# (rdl_dump + rhle_render, development renders, never committed). Every case runs with --seat-setups: the remote seats hand over their own
# car, paint and name (race_seats.h SeatSetup) as the host's seat table does.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${1:-${GC_BUILD_DIR:?set GC_BUILD_DIR}/seats16}"
shift || true
RES="${RUSH_RESOURCES:-$ROOT/Rush2049-Mac/Resources}"
BIN="${GC_BUILD_DIR:?set GC_BUILD_DIR}/playable/run_bin"
RB="$GC_BUILD_DIR/render"
mkdir -p "$OUT"

# NAME SCRIPT SEATS AUTOPILOT FIELDS RESULT_STATE START_FRAME_FIELD
CASES=(
    "race_16_1     race.txt               16:1:1   1  17000 0x02000000 930"
    "race_16_4     race.txt               16:4:1   4  17000 0x02000000 930"
    "race_16_16    race.txt               16:16:1  16 20000 0x02000000 930"
    "circuit_16_1  seats16/circuit.txt    16:1:1   1  20000 0x02000000 1000"
    "circuit_16_16 seats16/circuit.txt    16:16:1  16 20000 0x02000000 1000"
    "battle_16_16  seats16/battle_hunt.txt 16:16:1 0  16000 0x00800000 3000"
    "stunt_16_16   seats16/stunt.txt      16:16:1  0  21000 0x00800000 1500"
    "battle_8_8    seats16/battle_hunt.txt 8:8:1   0  16000 0x00800000 3000"
    "stunt_8_8     seats16/stunt.txt      8:8:1    0  21000 0x00800000 1500"
)

[ -x "$BIN" ] || { echo "no runner at $BIN (tools/playable/run --build-only)"; exit 2; }
fail=0
for c in "${CASES[@]}"; do
    read -r name script seats auto fields result shot <<< "$c"
    if [ $# -gt 0 ]; then case " $* " in *" $name "*) ;; *) continue ;; esac; fi
    log="$OUT/$name.log"
    ap=(--seat-setups); [ "$auto" != 0 ] && ap+=(--autopilot "$auto")
    (cd "$ROOT" && timeout 900 "$BIN" --resources "$RES" --other tools/playable/other_lanes.txt --script "tools/playable/scripts/$script" \
        --fields "$fields" --name "$name" --seats "$seats" ${ap[@]+"${ap[@]}"} > "$log" 2>&1)
    rc=$?
    reached=$(grep -E "^STATE $name .*state=$result" "$log" | head -1 | grep -oE "field=[0-9]+")
    if [ $rc -ne 0 ] || grep -qE "^DIED|FATAL" "$log" || [ -z "$reached" ]; then
        echo "FAIL $name rc=$rc $(grep -E "^DIED|FATAL" "$log" | head -1) results=${reached:-never}"
        fail=1
    else
        echo "ok   $name results at $reached; $(grep -E '^SEATS' "$log" | tail -1 | grep -oE 'cars=[0-9]+ humans=[0-9]+ views=[0-9]+')"
    fi
    if [ "${SEATS16_FRAMES:-0}" = 1 ]; then
        [ -x "$RB/rhle_render" ] || { make -s -C "$ROOT/game/render" BUILD="$RB" >/dev/null; GC_BUILD_DIR="$RB" sh "$ROOT/tools/render/build_viewer.sh" >/dev/null; }
        rf=${reached#field=}
        for f in $shot ${rf:+$((rf + 300))}; do
            img="$OUT/${name}_$f.bin"
            (cd "$ROOT" && timeout 900 "$BIN" --resources "$RES" --other tools/playable/other_lanes.txt --script "tools/playable/scripts/$script" \
                --fields $((f + 2)) --name "$name" --seats "$seats" ${ap[@]+"${ap[@]}"} --frame-dump-at "$f" "$img" > /dev/null 2>&1)
            # the page source has no exception vector at 0, which rdl_dump reads the byte order from: the word is set
            printf '\x3c\x1a\x80\x00' | dd of="$img" bs=1 seek=0 conv=notrunc 2>/dev/null
            rm -rf "$OUT/${name}_${f}_dl"
            "$RB/rdl_dump" "$img" --task 0 --out "$OUT/${name}_${f}_dl" --pack -q > /dev/null 2>&1
            "$RB/rhle_render" "$OUT/${name}_${f}_dl" "$OUT/${name}_$f.png" --resources "$ROOT/Rush2049-Mac/Resources" > /dev/null 2>&1 \
                && echo "     frame $OUT/${name}_$f.png"
            rm -rf "$img" "$OUT/${name}_${f}_dl"
        done
    fi
done
exit $fail
