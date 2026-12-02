#!/bin/sh
# tools/native/core_tests.sh [BUILD_DIR] -- the standalone tests of the native state (game/native): no game runtime is linked, nothing
# is recorded. Each program is built with AddressSanitizer and UBSan.
#   ser_test    the serializer: random RDRAM images round-trip byte for byte, one native home per byte, pointer statistics
#   nested_test nested struct arrays of the model (spec member STRUCT[N:ES]) on internal_state: element leaves, export, pointers to elements
#   tree_test   a heap object graph made by n64_obj_at, walked by the converted tree_walk of tools/native/proof, exported again
#   records_test  the game's typed record codec over heap arena bytes and the page source (game/native/records.c, page.c), no serializer
#   heap_test   the native heap against the game's own heap functions (game/memory/heap_*.c): 5 operations, random sequences
#   sample_test SampleSource / SampleBank (game/native/loaders/nl_samplebank.h): the word codec round-trips 80 million words; the real sample bank
#               (resource 9) read through a BANK source equals the file (the bank part is skipped without the resources folder)
#   nl_map_index_test  the address map's host index (game/native/loaders/nl_map.c nl_map_find_host) against the scan it replaced
#   res_test    the 183 resources loaded by the native loaders into the native heap, address map checked against the loaders' own
#               (needs the resources folder, which is ROM-derived: skipped when RESOURCES_DIR does not exist)
#   platform_test  the platform layer (game/native/platform.c: threads, message queues, events, controllers, rumble, Controller Pak,
#               osAiSetFrequency) and the host callees (game/native/host.c: lists, pools, gu, decompressors, ...) against the game's
#               own code (game/core/os_shim.c, game/memory/pool_*.c, tools/native/harness/shims/gen/*, ...); see the header of platform_test.c
# BUILD_ONLY=1 sh tools/native/core_tests.sh  builds every program without running it. Compiler and linker output is shown when a build fails.
# The whole-game acceptance is G-ram with the adapter: tools/refactor/gram.py --native-head (plans/native-conversion.md).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
B=${1:-${TMPDIR:-/tmp}/native-core-tests}
B=$(echo "$B" | sed 's#//*#/#g; s#/$##')
mkdir -p "$B"
# BUILD_ONLY=1 compiles and links every program without running it (the code phases only check that the programs build)
# a compiler or linker failure shows its full output and stops the script (nothing is hidden)
cc_q() {
  if ! cc "$@" 2> "$B/cc.err"; then cat "$B/cc.err" >&2; echo "core_tests.sh: build failed: cc $*" | cut -c1-200 >&2; exit 1; fi
  [ ! -s "$B/cc.err" ] || cat "$B/cc.err" >&2
}
run() { if [ -n "$BUILD_ONLY" ]; then echo "   built (BUILD_ONLY): $1"; else "$@"; fi; }
G=$ROOT/game
CF="-std=gnu11 -O1 -g -fsanitize=address,undefined -fwrapv -I$G/runtime -I$G/core -I$G"
# the layout tables, the typed record codec (production) and the serializer (test and export code since the production split); the GPU boundary's origins
# of the tests that link no resource loader come from gfx_origins_stub.c
NAT="$G/native/native_layout.c $G/native/records.c $HERE/harness/n64_ser.c $HERE/gfx_origins_stub.c"
# the native heap (the record codec resolves heap places) for the tests that link none of the game's memory functions: heap_alloc_stub.c allocates natively
HEAP="$G/native/heap.c $HERE/heap_alloc_stub.c"
NOCORE="$HERE/mem_ops_stub.c $HERE/callbacks_stub.c"   # the serializer needs gc_mem_ops, which only core/core.c defines: the tests that do not link core.c take the stub
LIVE="$HERE/harness/n64_live_view.c $HERE/live_view_stub.c"   # the live memory view (cells, scratch import) is harness code since the production split
M=$G/memory
HEAPU="$G/native/heap.c $M/heap_init.c $M/heap_block_alloc.c $M/heap_alloc.c $M/heap_alloc_top.c"   # the native heap the record codec places records in (the tests that bring no heap of their own)
echo "== ser_test (random images)"
cc_q $CF $NAT $HEAP $NOCORE $LIVE -I$HERE/harness "$HERE/ser_test.c" -lm -o "$B/ser_test"
run "$B/ser_test" --random 4 1
echo "== nested_test (nested struct arrays: the deflate state internal_state)"
cc_q $CF $NAT $HEAP $NOCORE "$HERE/nested_test.c" -lm -o "$B/nested_test"
run "$B/nested_test"
echo "== tree_test"
cc_q $CF $NAT $HEAP $NOCORE "$HERE/proof/tree_walk.c" "$HERE/tree_test.c" -lm -o "$B/tree_test"
run "$B/tree_test"
echo "== records_test (the game's typed record codec and page source, no serializer linked)"
cc_q $CF "$G/native/native_layout.c" "$G/native/records.c" "$G/native/page.c" $HEAP "$HERE/gfx_origins_stub.c" "$HERE/callbacks_stub.c" "$HERE/records_test.c" -lm -o "$B/records_test"
run "$B/records_test"
echo "== heap_test (the game's heap functions as reference: the unconverted files of the merge base with main)"
REFD="$B/heapref"; rm -rf "$REFD"; mkdir -p "$REFD"
BASE=$(git -C "$ROOT" merge-base HEAD main)
for f in heap_init heap_alloc heap_alloc_top heap_alloc_at heap_free heap_block_size heap_find heap_block_find heap_poison pool_header_init pool_linked_list_init pool_node_remove; do
  git -C "$ROOT" show "$BASE:game/memory/$f.c" > "$REFD/$f.c"
done
git -C "$ROOT" show "$BASE:game/objects/obj_pool_alloc.c" > "$REFD/obj_pool_alloc.c"
# the reference files call the callees that the merge base declares as registry macros (runtime/rom_calls.h); the converted tree's
# rom_calls.h has dropped the macros of the callees that became direct calls, so every reference build gets the merge base's copy
mkdir -p "$REFD/refinc"
git -C "$ROOT" show "$BASE:game/runtime/rom_calls.h" > "$REFD/refinc/rom_calls.h"
# the same for the address-view headers: the reference files name state objects and record types as the merge base's state.h and
# records.h do (LD(arr_801391F8, ...), STR(unk_8038A3E0, ...)); the converted tree's copies carry the names of tools/refactor/names_s2.tsv
git -C "$ROOT" show "$BASE:game/runtime/state.h" > "$REFD/refinc/state.h"
git -C "$ROOT" show "$BASE:game/runtime/records.h" > "$REFD/refinc/records.h"
# the reference files read and write the state by N64 address (pp_ld_* / pp_st_*): the converted tree has those accessors in their own header,
# which no game unit includes (game/runtime/pp_mem.h); the reference builds get it in front of every file
REFMEM="-include $G/runtime/pp_mem.h"
# the game files platform_ref.c includes as its reference are the merge base's too (they become native on this branch)
for f in $(sed -n 's/^#include "\(.*\.c\)"/\1/p' "$HERE/platform_ref.c"); do
  mkdir -p "$REFD/src/$(dirname "$f")"
  git -C "$ROOT" show "$BASE:game/$f" > "$REFD/src/$f"
done
cc_q -I"$REFD/refinc" $REFMEM $CF $NAT $NOCORE "$G/native/heap.c" "$HERE/heap_test.c" "$REFD"/heap_init.c "$REFD"/heap_alloc.c "$REFD"/heap_alloc_top.c "$REFD"/heap_alloc_at.c "$REFD"/heap_free.c \
   "$REFD"/heap_block_size.c "$REFD"/heap_find.c "$REFD"/heap_block_find.c "$REFD"/heap_poison.c -lm -o "$B/heap_test"
run "$B/heap_test" 600 1 6
echo "== nl_map_index_test (the address map's host index against the scan)"
cc_q $CF "$G/native/loaders/nl_map.c" "$HERE/nl_map_index_test.c" -o "$B/nl_map_index_test"
run "$B/nl_map_index_test"
RES=${RESOURCES_DIR:-$ROOT/Rush2049-Mac/Resources}
if [ -d "$RES/data/res" ]; then
  echo "== res_test (183 resources on the native heap)"
  cc_q $CF $NAT $HEAPU $NOCORE "$G/native/res.c" "$G"/native/loaders/*.c "$HERE/res_test.c" -lz -lm -o "$B/res_test"
  run "$B/res_test" "$RES"
else
  echo "== res_test skipped: no $RES/data/res"
fi
echo "== platform_test (platform layer and host callees against the game's own code)"
# the message queue reference is game/core/os_shim.c under ref_ names (the program also links platform.c)
# the reference files call the callees that the merge base declares as registry macros (runtime/rom_calls.h); the converted tree's
# rom_calls.h has dropped the macros of the callees that became direct calls, so the reference gets the merge base's copy
cc_q $CF -DosCreateMesgQueue=ref_osCreateMesgQueue -DosSendMesg=ref_osSendMesg -DosJamMesg=ref_osJamMesg -DosRecvMesg=ref_osRecvMesg \
   -DosSetEventMesg=ref_osSetEventMesg -Dgc_post_event=ref_gc_post_event -DosViSetEvent=ref_osViSetEvent -Dgc_vi_retrace=ref_gc_vi_retrace \
   -Dgc_vi_count=ref_gc_vi_count -DosGetCount=ref_osGetCount -DosGetTime=ref_osGetTime -DosYieldThread=ref_osYieldThread -c "$G/core/os_shim.c" -o "$B/os_shim_ref.o"
cc_q -I"$REFD/src" -I"$REFD/refinc" $REFMEM $CF $NAT "$G/native/heap.c" "$G/native/platform.c" "$G/native/cont.c" "$G/native/audio_task.c" "$G/native/libc.c" "$G/native/libm.c" "$G/native/gu.c" "$G/native/vsprintf.c" "$G/native/host.c" "$G/native/res.c" "$G"/native/loaders/*.c \
   "$B/os_shim_ref.o" "$G/core/core.c" "$G/core/test/rdram_mirror.c" "$G/core/pi_map.c" "$G/libultra/osAiSetFrequency.c" "$ROOT/tools/native/trig_ref.c" \
   "$REFD"/pool_header_init.c "$REFD"/pool_linked_list_init.c "$REFD"/obj_pool_alloc.c "$REFD"/pool_node_remove.c \
   "$REFD"/heap_init.c "$REFD"/heap_alloc.c "$REFD"/heap_alloc_top.c "$REFD"/heap_alloc_at.c "$REFD"/heap_free.c "$REFD"/heap_block_size.c "$REFD"/heap_find.c \
   "$REFD"/heap_block_find.c "$REFD"/heap_poison.c "$HERE/callbacks_stub.c" "$HERE/platform_test.c" "$HERE/platform_ref.c" -lz -lm -lpthread -o "$B/platform_test"
if run "$B/platform_test" 1 > "$B/platform_test.log" 2>&1; then rc=0; else rc=1; fi
grep -v "^platform: \|^gamecore os_shim: " "$B/platform_test.log" || true
[ $rc = 0 ] || exit 1
ROM=${ROM_IMAGE:-"$ROOT/San Francisco Rush 2049 (USA).z64"}
echo "== codec_check (host_inflate_decompress / host_lzss_decompress on the game's compressed resources; the run needs the ROM image)"
cc_q $CF $NAT $HEAP "$G/native/platform.c" "$G/native/audio_task.c" "$G/native/host.c" "$G/native/libc.c" "$G/native/libm.c" "$G/native/gu.c" "$G/native/vsprintf.c" "$G/core/core.c" "$G/core/test/rdram_mirror.c" "$G/core/pi_map.c" "$HERE/callbacks_stub.c" "$HERE/codec_check.c" -lz -lm -lpthread -o "$B/codec_check"
if [ -f "$ROM" ] && [ -d "$RES/data/res" ]; then
  run "$B/codec_check" "$ROM" "$RES"
else
  echo "   not run: no ROM image or resources folder (development inputs, never committed)"
fi
echo "== sample_test (SampleSource codec, SampleBank reads)"
cc_q $CF $NAT $HEAP $NOCORE "$G"/native/loaders/*.c "$HERE/sample_test.c" -lz -lm -o "$B/sample_test"
run "$B/sample_test" "$RES"
