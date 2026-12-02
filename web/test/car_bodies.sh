#!/bin/bash
# web/test/car_bodies.sh -- every car 0-12 as the other human's car in an online race, its body drawn on the page that sees it.
#
#   web/serve.py --port P &   (cd online && ONLINE_ALLOWED_ORIGINS=http://localhost:P ONLINE_DEV_INVITE=<code> npm run dev) &
#   web/test/car_bodies.sh --url http://localhost:P/ --lobby http://localhost:8787 --invite <code> [--gl metal] [--out DIR] [--track T]
#
# Seven 2-page races (web/test/online_e2e.mjs --car A,B): pages 0 and 1 race cars (0,1), (2,3), .. (12,0), so every car is a remote
# human's car on one page and the local car on the other, among the room's AI cars. Each race must pass online_e2e, whose verdict includes
# the car bodies: every car body call with a GLB substitute and a draw in the scene drawn from it on every frame
# (Rush2049-Win/src/hle_render.c count_car_bodies, web_render_car_bodies), and every racing car's body walked by the game's views
# (game/render/ghost_car.c, web_car_bodies). Exit 0 when all seven pass.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
out=/tmp/online-e2e/car-bodies
args=()
while [ $# -gt 0 ]; do
  case "$1" in
    --out) out="$2"; shift 2 ;;
    *) args+=("$1"); shift ;;
  esac
done
mkdir -p "$out"
failed=0
for pair in 0,1 2,3 4,5 6,7 8,9 10,11 12,0; do
  dir="$out/cars_${pair/,/_}"
  if node "$here/online_e2e.mjs" "${args[@]}" --pages 2 --car "$pair" --out "$dir" > "$dir.log" 2>&1; then
    echo "cars $pair: PASS"
  else
    echo "cars $pair: FAIL ($(grep -E '^\[e2e .*\]   ' "$dir.log" | head -3 | sed 's/^\[e2e [^]]*\] *//' | tr '\n' ';'))"
    failed=1
  fi
done
exit $failed
