#!/bin/sh
# tools/remaster/build_pack.sh — build the remaster pack from YOUR OWN disc images, on your machine.
#
#   tools/remaster/build_pack.sh [--arcade CHD] [--dc DIR] [--title FILE] [--out DIR] [--work DIR] [--jobs N] [--rematch]
#
#   --arcade CHD  an arcade hard-disk image (MAME CHD; the Tournament Edition sf2049te.chd matches best)
#   --dc DIR      a Dreamcast GD-ROM folder (.gdi + tracks), or a folder of such folders; per level the newest
#                 disc (IP.BIN date) that has it is used, so the Aug 2000 v1.000 comes before the prototypes
#   --title FILE  a high-resolution copy of the title screen's picture (optional; default remaster-art/title.jpg in the
#                 repository when it is there: committed, as is what is made from it)
#   --out DIR     where the pack goes (default: ~/Library/Application Support/Rush2049/Pack on macOS,
#                 ${XDG_DATA_HOME:-~/.local/share}/rush2049/pack elsewhere)
#   --work DIR    decoded sources, match results and review sheets (default: OUT/../PackWork)
#   --rematch     match again even where WORK/match/<venue>.json exists
# At least one of --arcade / --dc. Needs chdman (for --arcade) and python3 with numpy, Pillow, scipy and opencv-python.
#
# Steps:
#   textures  tools/remaster/texpack: decode the arcade / Dreamcast textures (sources.py), find each N64 texture key's
#             Dreamcast texture through the geometry both versions share (geometry.py, --dc), and the rest in the
#             arcade / Dreamcast images (texpack.py match), write OUT/textures/<KEY>.png at the source resolution plus
#             OUT/textures/aliases.json for the N64 mip tiles (texpack.py build), and the coverage table and review
#             sheets in WORK (texpack.py survey / review). The venues include "screens": the menus, title, attract, Controller
#             Pak, ONLINE and pause screens, the HUDs and the effects (tools/content/screens, captured by texpack/screens.py),
#             matched against the arcade and Dreamcast front-end and HUD sets only; a flipbook is replaced whole or not at all
#
#   fonts     tools/remaster/fonts.py (--dc only): the game's font pages (menu and HUD text) redrawn at 2x-8x from the
#             Dreamcast fonts, in the N64 page layout with each glyph's own cell below it: OUT/textures/<KEY>.png per page,
#             OUT/textures/glyph_boxes.json (the cells the renderers draw the glyphs from), OUT/fonts.json, review sheets in
#             WORK/review/font_<FONT>.png
#
#   font vectors  tools/remaster/font_vectors.py (after fonts; needs the potracer, fonttools and skia-pathops packages): those
#             fonts measured and constructed as vector outlines (type_design.py), OUT/local/fonts/<FONT>.otf, and drawn again as multi-channel signed distance
#             fields in the same page layout, OUT/local/textures/<KEY>.png + glyph_boxes.json (pages marked "msdf"): the
#             renderers draw text from them sharp at any resolution. In local/, committed with the pack
#
#   hud       tools/remaster/hud.py (--dc only): the race HUD redrawn as geometry at 8x the N64: the speedometer, timer and
#             lap digits (7-segment, in the Dreamcast digit fonts' proportions), every roll window of the odometer, the
#             speedometer and timer frames, the progress bars and their markers, the minimap dots and the minimap of every
#             track (forward, backward, mirrored; one to four players): OUT/textures/<KEY>.png, OUT/hud.json, review
#             sheets in WORK/review/hud_*.png
#
#   models    tools/remaster/car_models.py (--dc only): the Dreamcast car bodies with paint maps, repainted by the renderer in
#             any N64 paint: OUT/models/CAR<n>{FRAME1,HOOD,SHEEN}@paint.glb + OUT/models/textures/, OUT/models/car_paint.json
#
#   title     tools/remaster/title_hd.py (with a title picture): the title screen's strips cut from it at 8x, framed to the
#             N64's picture: OUT/local/textures/<KEY>.png. local/ is searched before the pack's own textures and is
#             committed with the pack; run the script alone for the repository's pack:
#             tools/remaster/title_hd.py --art remaster-art/title.jpg --out Rush2049-Mac/Resources/pack
#
#   menu      tools/remaster/menu_hd.py (with menu art in remaster-art/menu/: background.png, background2.png, pieces/,
#             wide/background.png): the menus' background strips and pieces (pills, A/B balls, cursor, arrow, the glow texture)
#             at 8x into OUT/local/textures and the background's wide picture into OUT/local/wide, likewise committed. The
#             glowing blue background, its glow and its wide picture are drawn by tools/remaster/menubg.py (render --pack OUT):
#             tools/remaster/menu_hd.py --out Rush2049-Mac/Resources/pack --background remaster-art/menu/background.png \
#               --pieces remaster-art/menu/pieces --own-palette-only --wide remaster-art/menu/wide/background.png
#             The track-select screen's map of San Francisco (background2.png, wide/background2.png) is drawn by
#             tools/remaster/trackmap.py (render --pack OUT): menu_hd.py --background2 ... --wide2 remaster-art/menu/wide/background2.png
#
#   trackpics tools/remaster/trackpics.py (with remaster-art/trackpics/final-8x): the select screens' round track and arena
#             previews (resource 60: TPIC1-6, OPIC1, SPIC1-4, DPIC1-8) at 8x, each cut into its 8 strips, into OUT/local/textures,
#             likewise committed: tools/remaster/trackpics.py --art remaster-art/trackpics/final-8x --out Rush2049-Mac/Resources/pack
#
# Use: RUSH_PACK=OUT (Mac app, Windows app), or the user default `defaults write Rush2049 Pack OUT` (Mac);
# the web page's "Choose folder…" (web/shell). Off unless set. View only: the game runs the same with or without it.
#
# Everything this writes is derived from the discs. In this online repository the built pack (OUT) is committed, by the
# owner's decision, OUT/local included (the title picture's strips, the menu art, the vector fonts), and so are its inputs in
# remaster-art/ (the title picture); the work folder (WORK: the decoded disc textures, match results, review sheets) is not, and
# neither are the disc images. Build OUT outside the repository and
# copy it in.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
# the first python3 with numpy, Pillow, scipy and opencv-python (or $PY3)
if [ -z "${PY3:-}" ]; then
  for p in python3.13 /opt/homebrew/bin/python3.13 python3 /opt/homebrew/bin/python3; do
    if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import numpy, PIL, scipy, cv2' 2>/dev/null; then PY3=$(command -v "$p"); break; fi
  done
fi
[ -n "${PY3:-}" ] || { echo "error: no python3 with numpy, Pillow, scipy and opencv-python (set PY3)"; exit 2; }
ARCADE= DC= TITLE= OUT= WORK= JOBS=0 REMATCH=
while [ $# -gt 0 ]; do
  case "$1" in
    --arcade) ARCADE=$2; shift 2;;
    --dc) DC=$2; shift 2;;
    --title) TITLE=$2; shift 2;;
    --out) OUT=$2; shift 2;;
    --work) WORK=$2; shift 2;;
    --jobs) JOBS=$2; shift 2;;
    --rematch) REMATCH=--force; shift;;
    -h|--help) sed -n '2,52p' "$0"; exit 0;;
    *) echo "unknown option $1 (--help)"; exit 2;;
  esac
done
[ -n "$ARCADE$DC" ] || { echo "error: give --arcade CHD and/or --dc DIR (your own disc images)"; exit 2; }
if [ -z "$TITLE" ] && [ -f "$HERE/../../remaster-art/title.jpg" ]; then TITLE="$HERE/../../remaster-art/title.jpg"; fi
[ -z "$TITLE" ] || [ -f "$TITLE" ] || { echo "error: --title $TITLE: no such file"; exit 2; }
if [ -z "$OUT" ]; then
  if [ "$(uname)" = Darwin ]; then OUT="$HOME/Library/Application Support/Rush2049/Pack"
  else OUT="${XDG_DATA_HOME:-$HOME/.local/share}/rush2049/pack"; fi
fi
WORK=${WORK:-$(dirname "$OUT")/PackWork}
mkdir -p "$OUT" "$WORK"
case "$(cd "$OUT" && pwd)/" in "$(cd "$HERE/../.." && pwd)"/*) echo "error: --out is inside the repository; the pack must not be committed"; exit 2;; esac

echo "[pack] textures: sources -> $WORK/sources"
[ -n "$ARCADE" ] && "$PY3" "$HERE/texpack/sources.py" arcade --chd "$ARCADE" --out "$WORK/sources"
[ -n "$DC" ] && "$PY3" "$HERE/texpack/sources.py" dc --discs "$DC" --out "$WORK/sources"
echo "[pack] textures: match (cached per venue in $WORK/match; --rematch to redo)"
"$PY3" "$HERE/texpack/texpack.py" match --work "$WORK" --jobs "$JOBS" $REMATCH ${DC:+--dc "$DC"}
"$PY3" "$HERE/texpack/texpack.py" build --work "$WORK" --out "$OUT"
"$PY3" "$HERE/texpack/texpack.py" survey --work "$WORK" >/dev/null
"$PY3" "$HERE/texpack/texpack.py" review --work "$WORK" >/dev/null
if [ -n "$DC" ]; then
  echo "[pack] fonts: Dreamcast fonts in the N64 font pages -> $OUT/textures"
  "$PY3" "$HERE/fonts.py" --dc "$DC" --out "$OUT" --review "$WORK/review"
  if "$PY3" -c 'import potrace, fontTools, pathops' 2>/dev/null; then
    echo "[pack] font vectors: the fonts as outlines (OTF) and distance-field pages -> $OUT/local"
    "$PY3" "$HERE/font_vectors.py" --pack "$OUT" --out "$OUT/local" --review "$WORK/review"
  else
    echo "[pack] font vectors: skipped (python3 needs the potracer, fonttools and skia-pathops packages); the fonts stay coverage pages"
  fi
  echo "[pack] hud: the race HUD as geometry at 8x (digits, odometer, frames, progress bars, minimaps) -> $OUT/textures"
  "$PY3" "$HERE/hud.py" --dc "$DC" --out "$OUT" --review "$WORK/review"
  echo "[pack] models: repaintable Dreamcast car bodies -> $OUT/models"
  "$PY3" "$HERE/car_models.py" --dc "$DC" --out "$OUT"
fi
if [ -n "$TITLE" ]; then
  echo "[pack] title: the title picture at 8x from $TITLE -> $OUT/local/textures"
  "$PY3" "$HERE/title_hd.py" --art "$TITLE" --out "$OUT"
fi
MENU="$HERE/../../remaster-art/menu"
if [ -d "$MENU" ]; then
  echo "[pack] menu: the menu art at 8x from $MENU -> $OUT/local/textures"
  MENU_ARGS=()
  [ -f "$MENU/background.png" ] && MENU_ARGS+=(--background "$MENU/background.png")
  [ -f "$MENU/background2.png" ] && MENU_ARGS+=(--background2 "$MENU/background2.png")
  [ -d "$MENU/pieces" ] && MENU_ARGS+=(--pieces "$MENU/pieces" --own-palette-only)
  [ -f "$MENU/wide/background.png" ] && MENU_ARGS+=(--wide "$MENU/wide/background.png")
  [ -f "$MENU/wide/background2.png" ] && MENU_ARGS+=(--wide2 "$MENU/wide/background2.png")
  [ ${#MENU_ARGS[@]} -eq 0 ] || "$PY3" "$HERE/menu_hd.py" --out "$OUT" "${MENU_ARGS[@]}"
fi
PICS="$HERE/../../remaster-art/trackpics/final-8x"
if [ -d "$PICS" ]; then
  echo "[pack] trackpics: the track and arena previews at 8x from $PICS -> $OUT/local/textures"
  "$PY3" "$HERE/trackpics.py" --art "$PICS" --out "$OUT"
fi
echo "[pack] done: $OUT (coverage: $WORK/survey.md, review sheets: $WORK/review)"
echo "[pack] use it: RUSH_PACK=\"$OUT\" (or: defaults write Rush2049 Pack \"$OUT\")"
