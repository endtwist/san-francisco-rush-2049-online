#!/bin/bash
# Rush2049-Win/tests/run.sh -- native tests of the GL host's CPU code (no GL context): hle_models_test (the GLB reader, the car
# repaint, the rounded bodies), hle_widescreen_test (the front end's background draws) and hle_forest_test (the volumetric trees' generator and meshes, and the model trees' CPU side, against the Swift's numbers; RUSH_TREE_PACK=<models/trees folder> adds the model library and wall trees). Needs a C compiler, SDL2 (sdl2-config) and zlib. Builds into $TMPDIR.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT="${TMPDIR:-/tmp}/rush2049-win-tests"
mkdir -p "$OUT"
CC="${CC:-cc}"
# shellcheck disable=SC2046
"$CC" -O2 -std=gnu11 -Wall -Wno-unused-function -Wno-deprecated-declarations -IRush2049-Win/src $(sdl2-config --cflags) \
  Rush2049-Win/tests/hle_models_test.c Rush2049-Win/src/hle_glb.c Rush2049-Win/src/hle_smooth.c Rush2049-Win/src/util.c \
  $(sdl2-config --libs) -lz -lm -o "$OUT/hle_models_test"
"$OUT/hle_models_test" Rush2049-Mac/Resources "$OUT"
# shellcheck disable=SC2046
"$CC" -O2 -std=gnu11 -Wall -Wno-unused-function -IRush2049-Win/src $(sdl2-config --cflags) \
  Rush2049-Win/tests/hle_forest_test.c Rush2049-Win/src/hle_forest_models.c Rush2049-Win/src/hle_glb.c Rush2049-Win/src/util.c \
  $(sdl2-config --libs) -lz -lm -o "$OUT/hle_forest_test"
"$OUT/hle_forest_test" "${RUSH_TREE_PACK:-}"
# shellcheck disable=SC2046
"$CC" -O2 -std=gnu11 -Wall -Wno-unused-function -IRush2049-Win/src $(sdl2-config --cflags) \
  Rush2049-Win/tests/hle_widescreen_test.c Rush2049-Win/src/hle_widescreen.c -lm -o "$OUT/hle_widescreen_test"
"$OUT/hle_widescreen_test"
