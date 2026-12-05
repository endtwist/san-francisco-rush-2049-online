#!/bin/bash
# online/scripts/stage_verifier.sh [DEST] -- stage the leaderboards' run verifier for a deployment: DEST/verifier/ (default online/verifier/)
# gets the Wasm match module (web/build.sh match: rush2049_match.{mjs,wasm} and rush2049_match.build-id.json) and the game's resources
# the module reads (Rush2049-Mac/Resources: data, textures, ui, models; not the remaster pack, which only the renderer draws).
# vercel.json ships verifier/** with api/leaderboards.ts (includeFiles), and lib/server/run-verifier.ts uses it when RUSH_MATCH_MODULE is
# unset. Without it a deployment takes no runs (503 verifier_not_configured). The staged files are build output, not committed: stage
# them into a deploy folder outside the repository (DEST), or remove online/verifier/ after the deploy.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ONLINE="$(cd "$HERE/.." && pwd)"
ROOT="$(cd "$ONLINE/.." && pwd)"
BUILD="$ROOT/web/build"
RES="$ROOT/Rush2049-Mac/Resources"
DEST="${1:-$ONLINE}/verifier"
for f in rush2049_match.mjs rush2049_match.wasm rush2049_match.build-id.json; do
  [ -f "$BUILD/$f" ] || { echo "error: $BUILD/$f is missing (web/build.sh match)"; exit 1; }
done
rm -rf "$DEST"
mkdir -p "$DEST/res"
cp "$BUILD"/rush2049_match.mjs "$BUILD"/rush2049_match.wasm "$BUILD"/rush2049_match.build-id.json "$DEST/"
for d in data textures ui models; do cp -R "$RES/$d" "$DEST/res/$d"; done
echo "[stage] $DEST ($(du -sh "$DEST" | cut -f1)): build $(cat "$DEST/rush2049_match.build-id.json")"
