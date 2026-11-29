#!/bin/bash
# tools/loaders/build_runner.sh -- build the headless runner with the native-loader acceptance hook.
#
#   GC_BUILD_DIR=/tmp/<dir> tools/loaders/build_runner.sh      prints the path of the runner
#
# It is tools/playable/run's runner (same sources, flags and port library) plus tools/loaders/capture.c,
# tools/loaders/nl_verify.c and game/native/loaders/*.c. The game's own code is not changed: the hook wraps
# res_load through a hand-table entry (see capture.c).
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
. "$ROOT/tools/refactor/tree.sh"
GCB="${GC_BUILD_DIR:?set GC_BUILD_DIR (a dir of your own under /tmp)}"
PLAY="$ROOT/tools/playable"
"$PLAY/run" --build-only >/dev/null
OUT="$GCB/loaders"; mkdir -p "$OUT"
NLSRC="$GC/native/loaders"
CF="-O2 -g -std=gnu11 -fwrapv -ffp-contract=off -fno-strict-aliasing -Wall -Wno-unused-function $GC_RT_IFLAGS -I$GC/core -I$GC/boot -I$GC -I$HERE"
SRCS="$GC/boot/boot_os.c $GC/boot/boot_pak.c $GC/boot/boot_pfs.c $GC/boot/boot_pfs_rom.c $GC/boot/boot_res.c $GC/boot/boot_spine.c $GC/boot/boot_inflate.c $GC/boot/boot_sched.c $GC/boot/boot_libultra.c $GC/boot/boot_vi.c $GC/boot/boot_gfx.c $GC/boot/boot_frontend.c $GC/boot/boot_menu.c $GC/boot/boot_players.c $GC/boot/boot_mode.c $GC/boot/boot_adapters.c $GC/boot/boot_online.c $GC/boot/online_link.c $GC/boot/online_demo.c $PLAY/run.c"
NLS="$(ls "$NLSRC"/*.c)"
cc $CF -o "$OUT/nl_run" $SRCS $HERE/capture.c $HERE/nl_verify.c $HERE/nl_exhaustive.c $NLS "$GCB/ported/libgamecore_ported.a" "$GC/core/core.c" "$GC/core/test/rdram_mirror.c" "$GC/native/platform.c" "$GC/native/hw.c" \
   "$GC/physics/pa_flag_reset.c" "$GC/physics/pa_input_smooth.c" "$GC/physics/pa_pre_sub.c" \
   -lz -lm -lpthread
echo "$OUT/nl_run"
