#!/bin/bash
# tools/build/header_deps_test.sh -- a header edit rebuilds exactly the objects that include it, in both libraries the apps and the
# match module link (Rush2049-*/scripts/build_gamecore.sh: game/Makefile -> libgamecore.a, game/runtime/Makefile -> libgamecore_ported.a).
#   tools/build/header_deps_test.sh GC_BUILD_DIR
# GC_BUILD_DIR is a build directory those libraries were built in (web/build.sh, Rush2049-*/build.sh: <dir>/lib and <dir>/ported; a runner
# build dir has <dir>/ported only). Nothing is touched: make's --what-if (-W HEADER) pretends the header changed and --dry-run lists
# what would be compiled. Checked per library: a header's dependents are recompiled (their .d files name it), an object that does not
# include it is not, and an object that includes it only through another header is (the -MMD lists are transitive).
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd -P)"   # physical: the .d files name the headers by their real paths
B="${1:?usage: header_deps_test.sh GC_BUILD_DIR}"
GC="$ROOT/game"
fail=0
# check LABEL MAKE_ARGS... -- HEADER EXPECTED_SOURCE UNEXPECTED_SOURCE
check() {
  local label=$1 header=$2 want=$3 unwanted=$4; shift 4
  local out
  out=$(make -n "$@" -W "$header" 2>/dev/null | grep -- ' -c ')   # the compiles only (not the archive step)
  if ! grep -q -- "$want" <<<"$out"; then echo "FAIL $label: touching $(basename "$header") does not recompile $want"; fail=1; return; fi
  if grep -q -- "$unwanted" <<<"$out"; then echo "FAIL $label: touching $(basename "$header") recompiles $unwanted"; fail=1; return; fi
  echo "ok   $label: $(basename "$header") -> $(grep -c . <<<"$out") compiles, $want among them, $unwanted not"
}
if [ -d "$B/ported/obj" ]; then
  # stunt.h: the stunt detectors include it directly; fe10_ptrec.c does not
  check "ported" "$GC/native/stunt.h" "modes/stunt_detect_roll.c" "frontend/fe10_ptrec.c" -C "$GC/runtime" lib GC_BUILD_DIR="$B"
  # records_link.h: records_online.c includes it, the stunt detectors do not
  check "ported" "$GC/frontend/records_link.h" "frontend/records_online.c" "modes/stunt_detect_roll.c" -C "$GC/runtime" lib GC_BUILD_DIR="$B"
  # types.h reaches every converted function through its headers (transitive)
  check "ported" "$GC/native/types.h" "frontend/postrace_screen_draw.c" "nothing-matches-this" -C "$GC/runtime" lib GC_BUILD_DIR="$B"
else
  echo "skip ported: no $B/ported/obj"
fi
if [ -d "$B/lib/obj" ]; then
  check "lib" "$GC/render/rdl.h" "render/rdl_driver.c" "physics/" -C "$GC" lib BUILD="$B/lib"
else
  echo "skip lib: no $B/lib/obj"
fi
[ $fail = 0 ] && echo "PASS header dependencies" || { echo "FAIL header dependencies"; exit 1; }
