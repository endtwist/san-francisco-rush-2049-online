#!/bin/bash
# online/scripts/stage_public.sh -- stage the web app into online/public/ for a deployment from online/ (`vercel deploy`).
#
#   online/scripts/stage_public.sh [--no-build]
#
# Type-checks web/online and online (tsc --noEmit: a type error stops it), builds the browser app (web/build.sh app page; the build's
# own -O3 link, no debug info) unless --no-build, then writes:
#   public/index.html          the page. It has a <base href="/b/<build>/"> so every file it loads comes from that build's folder, and
#                              its default is this origin's lobby (RUSH_ONLINE_LOBBY: the ONLINE screens) unless the URL sets it.
#   public/favicon.svg, icon-180.png, og.jpg   the site's icon and link preview image, at fixed addresses.
#   public/b/<build>/          rush2049.{js,wasm,data}, rush2049_pack.data + pack.json (the remaster pack, Rush2049-Mac/Resources/pack),
#                              shell.js, audio-worklet.js, online-page.js, sim-worker.js, build-id.json, rush2049.host_statics.json. <build> is a
#                              hash of their content, so vercel.json serves
#                              them as immutable and a new build never mixes with a cached old one.
# Older build folders in public/b/ are removed. The staged files are build output: the repository's .gitignore keeps them out of git,
# and online/.vercelignore does not exclude them, so `vercel deploy` uploads them. The match module (rush2049_match.*) is not staged: it is the lobby's run checker
# (RUSH_MATCH_MODULE), not a page file.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ONLINE="$(cd "$HERE/.." && pwd)"
ROOT="$(cd "$ONLINE/.." && pwd)"
BUILD="$ROOT/web/build"
PUBLIC="$ONLINE/public"

# a type error blocks staging: esbuild bundles the page without checking types (a WorkerMatch without raceMenuState once shipped)
for pkg in "$ROOT/web/online" "$ONLINE"; do
  (cd "$pkg" && npx tsc --noEmit -p .) || { echo "error: tsc --noEmit failed in $pkg: not staged"; exit 1; }
done

if [ "${1:-}" != "--no-build" ]; then
  "$ROOT/web/build.sh" app
  "$ROOT/web/build.sh" page
fi

# the page's files; online-page.js reads build-id.json (the lobby's build check) and rush2049.host_statics.json (what a match
# snapshot leaves out)
FILES=(rush2049.js rush2049.wasm rush2049.data shell.js audio-worklet.js online-page.js sim-worker.js build-id.json rush2049.host_statics.json
       site.js site.css prompts.svg)
# at the site's root, at fixed addresses: the icon and the link preview image (index.html names them /favicon.svg, /og.jpg)
ROOT_FILES=(favicon.svg icon-180.png)
# the title art (web/tools/title_art.py, from the pack): the loading screen's in the build folder, the link preview at the root
[ -f "$BUILD/title.webp" ] && FILES+=(title.webp) && ROOT_FILES+=(og.jpg)
[ -f "$BUILD/rush2049_pack.data" ] && FILES+=(rush2049_pack.data pack.json)
for f in "${FILES[@]}" "${ROOT_FILES[@]}" index.html; do
  [ -f "$BUILD/$f" ] || { echo "error: $BUILD/$f is missing (build the web app first)"; exit 1; }
done

ID="$(cd "$BUILD" && cat "${FILES[@]}" | shasum -a 256 | cut -c1-16)"
rm -rf "$PUBLIC/b"
mkdir -p "$PUBLIC/b/$ID"
for f in "${FILES[@]}"; do cp "$BUILD/$f" "$PUBLIC/b/$ID/$f"; done
for f in "${ROOT_FILES[@]}"; do cp "$BUILD/$f" "$PUBLIC/$f"; done

# the page: the build's index.html with the build folder as its base, and this origin's lobby as the default
python3 - "$BUILD/index.html" "$PUBLIC/index.html" "$ID" <<'PY'
import sys
src, out, build = sys.argv[1], sys.argv[2], sys.argv[3]
html = open(src).read()
head = ('<base href="/b/%s/">\n'
        '<script>window.RUSH_SITE_DEFAULTS = { RUSH_ONLINE_LOBBY: location.origin };</script>\n'
        % build)
assert '<head>' in html, 'index.html has no <head>'
open(out, 'w').write(html.replace('<head>', '<head>\n' + head, 1))
PY

echo "[stage] public/index.html + public/b/$ID/ ($(du -sh "$PUBLIC/b/$ID" | cut -f1)): ${FILES[*]}"
ls -l "$PUBLIC/b/$ID" | awk 'NR > 1 {printf "  %10d  %s\n", $5, $9}'
