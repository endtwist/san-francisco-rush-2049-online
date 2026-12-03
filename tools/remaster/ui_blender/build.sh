#!/bin/bash
# tools/remaster/ui_blender/build.sh [--pack DIR] [--work DIR] [--samples N] [--no-render]
#
# The menus' UI pieces remade in Blender, into the pack's local/ folder (not committed: the outputs are made from the game's
# models and textures' layout):
#   1. ui_models.py   the N64 models of resource 54 (A / B ball, pills, cursor coin, arrows) -> WORK/n64/<NAME>.json
#   2. ui_meshes.py   smooth replacements, same size / pivot / texture map -> PACK/local/models/<NAME>.glb (+ WORK/smooth json)
#   3. ui_render.py   (Blender, Cycles) each texture's picture: the piece modelled and lit, seen straight on -> WORK/renders
#   4. ui_pieces.py   the renders in texel order at 16 px per texel -> WORK/pieces/<record>.png
#   5. menu_hd.py     the pieces cut into the game's texture keys at 8x -> PACK/local/textures/<KEY>.png
# --no-render skips 3 (re-installs WORK's renders). Blender: $BLENDER or /Applications/Blender.app/Contents/MacOS/Blender,
# run as --background --disable-autoexec; 2 threads, nice 19. Python with numpy and Pillow: $PY (as build_pack.sh).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
PACK=$ROOT/Rush2049-Mac/Resources/pack
WORK=${TMPDIR:-/tmp}/rush-ui-blender
SAMPLES=128
RENDER=1
while [ $# -gt 0 ]; do
  case "$1" in
    --pack) PACK=$2; shift 2;;
    --work) WORK=$2; shift 2;;
    --samples) SAMPLES=$2; shift 2;;
    --no-render) RENDER=0; shift;;
    *) echo "usage: $0 [--pack DIR] [--work DIR] [--samples N] [--no-render]" >&2; exit 2;;
  esac
done
BLENDER=${BLENDER:-/Applications/Blender.app/Contents/MacOS/Blender}
PY=${PY:-python3}
mkdir -p "$WORK"
python3 "$HERE/ui_models.py" --out "$WORK/n64"
python3 "$HERE/ui_meshes.py" --meshes "$WORK/n64" --out "$PACK/local/models" --json "$WORK/smooth"
if [ $RENDER = 1 ]; then
  nice -n 19 "$BLENDER" --background --disable-autoexec --python-exit-code 1 --python "$HERE/ui_render.py" -- \
    "$WORK/n64" "$WORK/renders" --samples "$SAMPLES" > "$WORK/blender.log" 2>&1 || { tail -20 "$WORK/blender.log"; exit 1; }
  grep '^\[ui_render\]' "$WORK/blender.log"
fi
"$PY" -I "$HERE/ui_pieces.py" "$WORK/renders" "$WORK/pieces"
"$PY" -I "$ROOT/tools/remaster/menu_hd.py" --out "$PACK" --pieces "$WORK/pieces" --no-flip-check
