#!/bin/bash
# render2/web/stage.sh -- render2 into the game's web build for RUSH_RENDER=wgpu: web/build/render2/ gets the module
# (render2/web/build), the page bridge (r2_game.js), the packed scene (Rush2049-Mac/Resources/render2/track4, tools/render2/pack_scene.py)
# and the pack's repaintable car bodies with their paint maps (Rush2049-Mac/Resources/pack/models).
set -euo pipefail
cd "$(dirname "$0")"
ROOT="$(cd ../.. && pwd)"
OUT="$ROOT/web/build/render2"
mkdir -p "$OUT/scene" "$OUT/cars"
cp build/render2.js build/render2.wasm r2_game.js "$OUT/"
rsync -a --delete "$ROOT/Rush2049-Mac/Resources/render2/track4/" "$OUT/scene/track4/"
rsync -a --delete "$ROOT/render2/scenes/inplace/" "$OUT/scene/inplace/"   # RUSH_REBUILD=0: the game's track in place (no world model)
# its night sky, generated (tools/render2/night_sky.py; 16 MB, not in git)
[ -f "$ROOT/render2/web/build/inplace_sky.r2hdr" ] && [ "$ROOT/render2/web/build/inplace_sky.r2hdr" -nt "$ROOT/tools/render2/night_sky.py" ] || \
  { mkdir -p "$ROOT/render2/web/build"; "${PY:-/opt/homebrew/bin/python3.13}" -I "$ROOT/tools/render2/night_sky.py" "$ROOT/render2/web/build/inplace_sky.r2hdr" > /dev/null; }
cp "$ROOT/render2/web/build/inplace_sky.r2hdr" "$OUT/scene/inplace/sky.r2hdr"
rsync -a --delete --include='CAR*FRAME1@paint.glb' --include='CAR*HOOD@paint.glb' --include='textures/***' --exclude='*' \
  "$ROOT/Rush2049-Mac/Resources/pack/models/" "$OUT/cars/"
du -sh "$OUT" | awk '{print "[render2] staged " $1 " in web/build/render2"}'
