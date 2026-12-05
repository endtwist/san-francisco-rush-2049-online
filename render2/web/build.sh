#!/bin/bash
# render2/web/build.sh -- render2 (the remastered world's WebGPU renderer) as its own WebAssembly module for the page:
#   render2/web/build/render2.{js,wasm}
# A separate module from the game's (web/build.sh): wasm32 (the game's is wasm64 lowered), no Asyncify, its own heap; the game page
# loads it only when the Remastered renderer is on. Nothing here is part of the game's build id (web/build.sh BUILD_ID_SOURCES).
# Toolchain: the same emsdk as web/build.sh (EMSDK, default /tmp/online-tools/emsdk); WebGPU through Dawn's emdawnwebgpu port.
set -euo pipefail
cd "$(dirname "$0")"
EMSDK="${EMSDK:-/tmp/online-tools/emsdk}"
# shellcheck disable=SC1091
. "$EMSDK/emsdk_env.sh" >/dev/null 2>&1
OUT=build
mkdir -p "$OUT/obj"
CF="-O2 -std=c23 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers --use-port=emdawnwebgpu"
SRCS="../src/r2_json.c ../src/r2_gltf.c ../src/r2_gpu.c ../src/r2_graph.c ../src/r2_scene.c ../src/r2_assets.c ../src/r2_passes.c
      ../src/r2_probes.c ../src/r2_light_shadows.c ../src/r2_settings.c ../src/r2_cars.c ../src/r2_contact.c ../src/r2_track.c ../src/r2_renderer.c ../src/r2_shaders.c ../src/r2_ktx2.c r2_platform_web.c r2_web.c"
OBJS=""
for f in $SRCS; do
  o="$OUT/obj/$(basename "${f%.c}").o"
  emcc $CF -c "$f" -o "$o"
  OBJS="$OBJS $o"
done
em++ $OBJS -o "$OUT/render2.js" --use-port=emdawnwebgpu --js-library r2_library.js -O2 \
  -sMODULARIZE=1 -sEXPORT_NAME=createRender2 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sMAXIMUM_MEMORY=1GB \
  -sEXPORTED_FUNCTIONS=_main,_malloc,_free -sEXPORTED_RUNTIME_METHODS=ccall,cwrap,UTF8ToString,stringToNewUTF8,HEAPF32,HEAPU8 -sENVIRONMENT=web
ls -l "$OUT/render2.wasm" | awk '{print "[render2] render2.wasm " $5 " bytes"}'
