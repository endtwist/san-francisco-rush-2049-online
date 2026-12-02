#!/bin/sh
# Build the offscreen OpenGL render tool (tools/render/hle_gl_render) from the GL host's renderer sources (Rush2049-Win/src, the code the
# web build runs on WebGL 2). Needs a C compiler, SDL2 (sdl2-config) and zlib.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${GC_BUILD_DIR:-/tmp/render-build}
mkdir -p "$OUT"
S="$ROOT/Rush2049-Win/src"
# shellcheck disable=SC2046
${CC:-cc} -O2 -g -std=gnu11 -Wall -Wno-unused-function -Wno-deprecated-declarations -DGL_SILENCE_DEPRECATION -I"$S" -I"$ROOT/Rush2049-Mac/Sources/GameCoreBridge/include" $(sdl2-config --cflags) \
    -o "$OUT/hle_gl_render" "$HERE/hle_gl_render/main.c" "$S"/hle_*.c "$S/gl.c" "$S/util.c" $(sdl2-config --libs) $( [ "$(uname)" = Darwin ] && echo "-framework OpenGL" || echo "-lGL") -lz -lm
echo "built $OUT/hle_gl_render"
