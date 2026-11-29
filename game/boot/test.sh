#!/bin/bash
# game/boot/test.sh — boot lane validation:
#  1. ROM-vs-C oracle of the boot hand ports (test/oracle_boot.c) on real
#     emulator states + designed perturbations (test/cases_boot.txt),
#     ROM branch coverage per function (uncovered outcomes -> $OUT/branches_unexecuted.txt);
#  2. BOOT_MUTATION=1: mutation check (test/mutate_boot.py) — every mutant of a
#     hand port must be killed by the cases;
#  3. the playable smoke: the game boots from its own spine for 600 fields
#     (tools/playable/run): frames advance, no thread dies, the stub list is printed.
GC_TREE=$(cd "$(dirname "$0")/.." && pwd); export GC_TREE   # this tree, for the repo tools it runs
set -e
case "${1:-}" in --build-only) BUILD_ONLY=1; shift;; esac; BUILD_ONLY=${BUILD_ONLY:-0}   # --build-only / BUILD_ONLY=1: compile and link every program, run none
D=$(cd "$(dirname "$0")" && pwd)
G=$(cd "$D/.." && pwd)
ROOT=$(cd "$G/.." && pwd)
GCB=${GC_BUILD_DIR:-/tmp/boot-build6-game}
OUT="$GCB/boot-test"; mkdir -p "$OUT"
export DUMPS=${DUMPS:-$ROOT/dumps}
CF="-O2 -std=gnu11 -ffp-contract=off -fwrapv -fno-strict-aliasing -Wall -Wno-unused-parameter -Wno-unused-function"
# a fresh build dir is recorded as this tree's (tools/refactor/tree.sh gc_tree_claim) before the library lands in it, so the smoke's runner (tools/playable/run)
# accepts the objects
[ -f "$GCB/.gc_tree" ] || [ -d "$GCB/ported" ] || echo "$G" > "$GCB/.gc_tree"
make -s -C "$G/runtime" lib GC_BUILD_DIR="$GCB" >/dev/null   # the production library: the native state the boot sources name
# the shadow stacks and the native state of the image (the serializer and its live view) under the oracle and the two checks
N64_LINK="$G/runtime/pp_shadow.c $ROOT/tools/native/harness/n64_live_view.c $ROOT/tools/native/harness/n64_ser.c"
# inflate_check runs the native decoder on the native state of the image (harness/state_native.c, the serializer) and links the boot sources the library names
INFL_LINK="$N64_LINK $ROOT/tools/native/harness/state_native.c $D/boot_spine.c $D/boot_sched.c $D/boot_libultra.c $D/boot_vi.c $D/boot_gfx.c $D/boot_frontend.c $D/boot_menu.c $D/boot_players.c $D/boot_mode.c $D/boot_adapters.c $D/boot_pfs.c $D/boot_pfs_rom.c $D/boot_online.c $D/online_link.c $D/online_demo.c"
# thread_bodies_check: the four thread bodies of boot_spine.c (idle, game, loader, sim) against the ROM's, their callees stubbed. The unit compiles
# boot_spine.c itself with the two same-file calls of the bodies renamed (bsp_game_loop / bsp_pad_read at their call sites), so this copy is made here
TBC_SRCS="$D/boot_inflate.c $D/boot_res.c $D/boot_sched.c $D/boot_libultra.c $D/boot_vi.c $D/boot_gfx.c $D/boot_frontend.c $D/boot_menu.c $D/boot_players.c $D/boot_mode.c $D/boot_adapters.c $D/boot_pfs.c $D/boot_pfs_rom.c $D/boot_online.c $D/online_link.c $D/online_demo.c"
build_tbc() {
  sed -e 's/^        bsp_game_loop();$/        bsp_game_loop_call();/' -e 's/^        if (bsp_pad_read() == 0)$/        if (bsp_pad_read_call() == 0)/' "$D/boot_spine.c" > "$OUT/thread_bodies_spine.c"
  [ "$(grep -c 'bsp_game_loop_call();\|bsp_pad_read_call() == 0' "$OUT/thread_bodies_spine.c")" = 2 ] || { echo "FAIL thread_bodies_check: the two body calls of boot_spine.c moved"; return 1; }
  cc $CF -w -I"$G" -I"$G/core" -I"$G/runtime" -I"$D" -I"$D/test" -I"$OUT" -I"$ROOT/tools/native/harness" -o "$OUT/thread_bodies_check" "$D/test/thread_bodies_check.c" \
     "$D/test/host_stubs.c" $TBC_SRCS $N64_LINK "$G/runtime/pp_registry.c" "$G/runtime/test/pp_fallback_rom.c" "$G/runtime/test/mipsi.c" "$G/core/core.c" \
     "$G/core/test/rdram_mirror.c" "$G/core/pi_map.c" "$GCB/ported/libgamecore_ported.a" "$G/physics/pa_flag_reset.c" "$G/physics/pa_input_smooth.c" \
     "$G/physics/pa_pre_sub.c" -lz -lm -lpthread
}
# libc_rom_check (the boot segment's bcopy / bcmp / bzero against libc / host) and task_ready_check (__scTaskReady against bs_task_ready), both on
# the ghost2 entry capture. hw_rom_probe (tools/native/hw_rom_probe.c) prints what the ROM's VI / DP / SP routines do; it has no verdict, so it is not run
build_rom_checks() {
  cc $CF -w -I"$G" -I"$G/runtime" -I"$G/core" -o "$OUT/libc_rom_check" "$ROOT/tools/native/libc_rom_check.c" "$G/native/libc.c" "$G/runtime/test/mipsi.c" -lz || return 1
  cc $CF -w -I"$G" -I"$G/core" -I"$G/runtime" -I"$D" -I"$ROOT/tools/native/harness" -o "$OUT/task_ready_check" "$D/test/task_ready_check.c" "$D/test/host_stubs.c" \
     "$D/boot_res.c" "$D/boot_inflate.c" $INFL_LINK "$G/runtime/pp_registry.c" "$G/runtime/test/pp_fallback_rom.c" "$G/runtime/test/mipsi.c" "$G/core/core.c" \
     "$G/core/test/rdram_mirror.c" "$G/core/pi_map.c" "$GCB/ported/libgamecore_ported.a" "$G/physics/pa_flag_reset.c" "$G/physics/pa_input_smooth.c" \
     "$G/physics/pa_pre_sub.c" -lz -lm -lpthread
}
BOOT_SRCS="$D/test/oracle_spine.c $D/boot_inflate.c $D/boot_sched.c $D/boot_libultra.c $D/boot_vi.c $D/boot_gfx.c $D/boot_frontend.c $D/boot_menu.c $D/boot_players.c $D/boot_mode.c $D/boot_adapters.c $D/boot_pfs.c $D/boot_pfs_rom.c $D/boot_online.c $D/online_link.c $D/online_demo.c"
# the C side of the cases' stubs (test/gen_oracle_stubs.py): the sources under test compiled from copies whose calls of a stubbed callee go to
# its C stub (orc_stubs_gen.c), which logs the call as the ROM's stub does, or runs the real callee when the case does not stub it
ORC_INC="-I$G -I$G/core -I$G/runtime -I$D -I$ROOT/tools/native/harness"
# library sources the targets reach whose own calls of a stubbed callee the ROM side stubs as well (mipsi hooks the address at any depth)
ORC_DEEP="$G/objects/view_frame_quads_create.c $G/native/host.c"
ORC_SRCS=$(python3 "$D/test/gen_oracle_stubs.py" "$OUT/orc" "$D/test/cases_boot.txt" "$D/test/oracle_boot.c" "$D/test/oracle_spine.c" -- $CF $ORC_INC -- \
   $BOOT_SRCS "$G/math/sign_extend_call.c" "$G/frontend/fe10_mainui.c" "$D/viewport_setup.c" "$G/native/service_queues.c" $ORC_DEEP "$D/test/audio_adapters.c") || { echo "FAIL boot: gen_oracle_stubs.py"; exit 1; }
cc $CF -DBOOT_ORACLE_NO_AUDIO $ORC_INC -o "$OUT/oracle_boot" \
   "$D/test/oracle_boot.c" "$D/test/oracle_stubs.c" "$D/test/host_stubs.c" $ORC_SRCS $N64_LINK "$ROOT/tools/native/harness/state_native.c" "$G/runtime/pp_registry.c" "$GCB/ported/libgamecore_ported.a" "$G/runtime/test/pp_fallback_rom.c" \
   "$G/runtime/test/mipsi.c" "$G/core/core.c" "$G/core/test/rdram_mirror.c" "$G/core/pi_map.c" \
   "$G/physics/pa_flag_reset.c" "$G/physics/pa_input_smooth.c" "$G/physics/pa_pre_sub.c" -lz -lm -lpthread
if [ "$BUILD_ONLY" = 1 ]; then
  # the two ROM-data check programs build too
  CHK_LINK="$G/core/pi_map.c $GCB/ported/libgamecore_ported.a $G/physics/pa_flag_reset.c $G/physics/pa_input_smooth.c $G/physics/pa_pre_sub.c"
  cc $CF -w -I"$G" -I"$G/core" -I"$G/runtime" -I"$D" -I"$ROOT/tools/native/harness" -o "$OUT/lzss_check" "$D/test/lzss_check.c" "$D/test/host_stubs.c" "$D/boot_res.c" "$D/boot_spine.c" $N64_LINK \
     $D/boot_inflate.c $D/boot_sched.c $D/boot_libultra.c $D/boot_vi.c $D/boot_gfx.c $D/boot_frontend.c $D/boot_menu.c $D/boot_players.c $D/boot_mode.c $D/boot_adapters.c $D/boot_pfs.c $D/boot_pfs_rom.c $D/boot_online.c $D/online_link.c $D/online_demo.c \
     "$G/runtime/pp_registry.c" "$G/runtime/test/pp_fallback_rom.c" "$G/runtime/test/mipsi.c" "$G/core/core.c" "$G/core/test/rdram_mirror.c" $CHK_LINK -lz -lm -lpthread
  cc $CF -w -I"$G" -I"$G/core" -I"$G/runtime" -I"$D" -I"$ROOT/tools/native/harness" -o "$OUT/inflate_check" "$D/test/inflate_check.c" "$D/test/host_stubs.c" "$D/boot_res.c" "$D/boot_inflate.c" \
     $INFL_LINK "$G/runtime/pp_registry.c" "$G/runtime/test/pp_fallback_rom.c" "$G/runtime/test/mipsi.c" "$G/core/core.c" "$G/core/test/rdram_mirror.c" $CHK_LINK -lz -lm -lpthread
  build_tbc || exit 1
  build_rom_checks || exit 1
  echo "PASS boot (build only)"; exit 0
fi
set +e
"$OUT/oracle_boot" "$D/test/cases_boot.txt" -c "$OUT/branches_unexecuted.txt" | grep -v '^INVALID'; rc=${PIPESTATUS[0]}
# the DEFLATE decoder (boot_inflate.c, references/audio-musyx.md): the designed streams generated at test time; inflate_check (below, with
# the ROM) runs their whole-decoder lines (inf_ram) C vs ROM on the native state (the decoder has no registry port the oracle could run)
rc5=0
python3 "$D/test/gen_cases_inflate.py" "$OUT/inflate" "$OUT/cases_inflate.txt" || rc5=1
rc2=0
if [ "${BOOT_MUTATION:-0}" = 1 ]; then
  python3 "$D/test/mutate_boot.py" "$OUT/oracle_boot" "$D/test/cases_boot.txt" || rc2=1
fi
# LZSS endpoint globals vs the ROM decoder (needs the ROM: $GC_ROM or the repo's .z64)
rc4=0
ROMF=${GC_ROM:-"$ROOT/San Francisco Rush 2049 (USA).z64"}
if [ -f "$ROMF" ]; then
  # the production library (native state, platform kernel, hardware) and the host core under the two checks
  CHK_LINK="$G/core/pi_map.c $GCB/ported/libgamecore_ported.a $G/physics/pa_flag_reset.c $G/physics/pa_input_smooth.c $G/physics/pa_pre_sub.c"
  cc $CF -w -I"$G" -I"$G/core" -I"$G/runtime" -I"$D" -I"$ROOT/tools/native/harness" -o "$OUT/lzss_check" "$D/test/lzss_check.c" "$D/test/host_stubs.c" "$D/boot_res.c" "$D/boot_spine.c" $N64_LINK \
     $D/boot_inflate.c $D/boot_sched.c $D/boot_libultra.c $D/boot_vi.c $D/boot_gfx.c $D/boot_frontend.c $D/boot_menu.c $D/boot_players.c $D/boot_mode.c $D/boot_adapters.c $D/boot_pfs.c $D/boot_pfs_rom.c $D/boot_online.c $D/online_link.c $D/online_demo.c \
     "$G/runtime/pp_registry.c" "$G/runtime/test/pp_fallback_rom.c" "$G/runtime/test/mipsi.c" "$G/core/core.c" "$G/core/test/rdram_mirror.c" $CHK_LINK -lz -lm -lpthread
  RES="${RUSH_RESOURCES:-$GCB/resources}"
  grep -q 'consumed$' "$RES/data/MANIFEST.txt" 2>/dev/null || python3 "$ROOT/tools/playable/make_resources.py" "$RES" >/dev/null
  "$OUT/lzss_check" "$ROMF" "$RES" "$DUMPS/m64ctl/c1.bin" | tail -1; [ ${PIPESTATUS[0]} -eq 0 ] || rc4=1
  # the ported DEFLATE decoder on real data: every DEFLATE resource (C = ROM decoder = resources folder) and the
  # real RAM-path call of the ghost2 session
  cc $CF -w -I"$G" -I"$G/core" -I"$G/runtime" -I"$D" -I"$ROOT/tools/native/harness" -o "$OUT/inflate_check" "$D/test/inflate_check.c" "$D/test/host_stubs.c" "$D/boot_res.c" "$D/boot_inflate.c" \
     $INFL_LINK "$G/runtime/pp_registry.c" "$G/runtime/test/pp_fallback_rom.c" "$G/runtime/test/mipsi.c" "$G/core/core.c" "$G/core/test/rdram_mirror.c" $CHK_LINK -lz -lm -lpthread
  # + the whole-decoder lines (inf_ram) of the designed streams above, C vs ROM
  ICAP="$DUMPS/fA/caps/fA_ghost2_f8000697C_0.bin.gz"; [ -f "$ICAP" ] && INFLATE_DESIGNED="$OUT/cases_inflate.txt:$OUT/inflate:$DUMPS" "$OUT/inflate_check" "$ROMF" "$RES" "$ICAP" "$ICAP" | grep -E '^(PASS|FAIL|SKIP)'; [ ${PIPESTATUS[0]} -eq 0 ] || rc4=1
else
  echo "SKIP lzss_check: no ROM ($ROMF)"
fi
# the four thread bodies against the ROM's (game/boot/test/thread_bodies_check.c)
rc6=0
build_tbc && "$OUT/thread_bodies_check" "$DUMPS/m64ctl/c1.bin" | grep -v '^ok'; [ ${PIPESTATUS[0]} -eq 0 ] || rc6=1
# the boot segment's byte routines and the scheduler's task-ready test against the ROM's (the ghost2 entry capture; SKIP without it)
rc7=0
GCAP="$DUMPS/fA/caps/fA_ghost2_f8000697C_0.bin.gz"
if [ -f "$GCAP" ]; then
  build_rom_checks || rc7=1
  "$OUT/libc_rom_check" "$GCAP" | tail -1; [ ${PIPESTATUS[0]} -eq 0 ] || rc7=1
  "$OUT/task_ready_check" "$GCAP" | tail -1; [ ${PIPESTATUS[0]} -eq 0 ] || rc7=1
else
  echo "SKIP libc_rom_check, task_ready_check: no $GCAP"
fi
rc3=0
if [ "${BOOT_SMOKE:-1}" = 1 ]; then
  L=$("$ROOT/tools/playable/run" --fields 600 2>/dev/null | grep -E '^(SUMMARY|DIED)')
  echo "$L"
  echo "$L" | grep -q '^SUMMARY' || rc3=1
  fr=$(echo "$L" | grep -oE ' frames=[0-9]+' | cut -d= -f2)
  [ "${fr:-0}" -gt 100 ] || { echo "FAIL playable smoke: frames=${fr:-?}"; rc3=1; }
fi
[ $rc -eq 0 ] && [ $rc2 -eq 0 ] && [ $rc3 -eq 0 ] && [ $rc4 -eq 0 ] && [ $rc5 -eq 0 ] && [ $rc6 -eq 0 ] && [ $rc7 -eq 0 ] && echo "PASS boot" || { echo "FAIL boot"; exit 1; }
