#!/bin/bash
# tools/build/build_id_test.sh -- the web build id (web/build.sh source_build_id) describes what the binaries are built from:
# a scratch tree (git) with a game source, a header, an untracked source, the build scripts and resources; the id must
#   - stay the same when nothing changed (and across a commit of the same content),
#   - change when a source, a header, an untracked source, a build script or a resource changes, and come back when the change
#     is undone (content, not mtimes or commits).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
mkdir -p "$T/game/native" "$T/Rush2049-Mac/Sources/GameCoreBridge" "$T/web/src" "$T/Rush2049-Win/scripts" "$T/tools/refactor" \
         "$T/Rush2049-Mac/Resources/data" "$T/build"
echo 'int points = 5;' > "$T/game/native/stunt.c"
echo '#define POINTS 5' > "$T/game/native/stunt.h"
echo 'void gcb(void) {}' > "$T/Rush2049-Mac/Sources/GameCoreBridge/gcb.c"
echo 'void web(void) {}' > "$T/web/src/web_match.c"
echo 'FLAGS=-O2' > "$T/web/build.sh"
echo 'make lib' > "$T/Rush2049-Win/scripts/build_gamecore.sh"
echo 'tree' > "$T/tools/refactor/tree.sh"
echo 'track' > "$T/Rush2049-Mac/Resources/data/track1.bin"
(cd "$T" && git init -q && git add -A && git -c user.email=t@t -c user.name=t commit -qm base)
# the function and its list, as web/build.sh defines them
eval "$(sed -n '/^BUILD_ID_SOURCES=/,/^}/p' "$REPO/web/build.sh")"
ROOT="$T"; GC_BUILD_DIR="$T/build"
id() { source_build_id; }
fail=0
expect() { # expect same|differ LABEL A B
  if { [ "$1" = same ] && [ "$3" != "$4" ]; } || { [ "$1" = differ ] && [ "$3" = "$4" ]; }; then echo "FAIL $2: $3 $4"; fail=1; else echo "ok   $2"; fi
}
base=$(id)
expect same "nothing changed" "$base" "$(id)"
touch "$T/game/native/stunt.c"; expect same "a touch (mtime only)" "$base" "$(id)"
(cd "$T" && git -c user.email=t@t -c user.name=t commit -q --allow-empty -m empty); expect same "another commit, same content" "$base" "$(id)"
for f in game/native/stunt.c game/native/stunt.h Rush2049-Mac/Sources/GameCoreBridge/gcb.c web/src/web_match.c web/build.sh \
         Rush2049-Win/scripts/build_gamecore.sh tools/refactor/tree.sh Rush2049-Mac/Resources/data/track1.bin; do
  cp "$T/$f" "$T/$f.keep"; echo '/* changed */' >> "$T/$f"
  expect differ "$f changed" "$base" "$(id)"
  mv "$T/$f.keep" "$T/$f"
done
expect same "every change undone" "$base" "$(id)"
echo 'int extra;' > "$T/game/native/extra.c"; expect differ "an untracked source" "$base" "$(id)"; rm "$T/game/native/extra.c"
echo '*.tmp' > "$T/.gitignore"; (cd "$T" && git add .gitignore && git -c user.email=t@t -c user.name=t commit -qm ignore)
echo 'scratch' > "$T/game/native/scratch.tmp"; expect same "an ignored file" "$base" "$(id)"
[ $fail = 0 ] && echo "PASS build id" || { echo "FAIL build id"; exit 1; }
