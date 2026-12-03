# Rush2049-Mac/Resources — the single resources folder

 ("one resources folder, no ROM step, no override layer"),
 The app reads every asset from this folder and nothing else:
no first-launch ROM unpacking, no SwiftPM resource bundle for game data, no
separate override folder. To swap an asset, replace its file here.

Location at run time (first that exists): `$RUSH_RESOURCES`,
`<executable dir>/Resources`, `<app bundle>/Contents/Resources/Resources`,
this folder in the dev tree (`Sources/Core/ResourceFolder.swift`).

| path | what | read by | status |
|---|---|---|---|
| `textures/<KEY>.png` | every extracted venue/car texture, named by its references/display-lists-and-textures.md key (16 hex digits); any resolution (UVs stay in the original texel space) | RenderHLE (`resources/textures/<KEY>.png` replaces the decoded texture with that key) | 1,323 files |
| `models/<OBJ>[_LOD<n>].glb` | per-object meshes keyed by OBJS name + LOD | RenderHLE model library | `WHEELWHEEL1_LOD_LOD0.glb`: the round wheel, high quality only, drawn with the game's wheel textures (`tools/remaster/smooth_wheel.py`) |
| `models/body_smoothing.json` | per-corner normals and curving edges of the 13 N64 car bodies, and the cars drawn rounded with high quality | RenderHLE `RHLEBodySmoothing` | written by `tools/remaster/smooth_bodies.py` |
| `pack/` | the remaster pack (`tools/remaster/build_pack.sh`): `textures/<KEY>.png` + `aliases.json` + `glyph_boxes.json`, `fonts.json`, `hud.json`, `models/` (the Dreamcast car bodies); `local/textures/<KEY>.png`, searched before the pack's own textures and not committed (.gitignore): the title screen's strips at 8x from a high-resolution title picture (`tools/remaster/title_hd.py --art remaster-art/title.jpg --out Rush2049-Mac/Resources/pack`) and the menus' backgrounds and pieces at 8x (`tools/remaster/menu_hd.py`, from `remaster-art/menu/`), when there are any; the title picture for wide windows in `local/wide/<KEY>.png` + `.cover` (`tools/remaster/title_wide.py`: the title screen covers the window with it, hle_backdrop.c / RHLEBackdrop.swift); the font pages as distance fields with `local/textures/glyph_boxes.json` (pages marked `msdf`) and the fonts as outlines in `local/fonts/<FONT>.otf` (`tools/remaster/font_vectors.py`: traced from the pack's font pages; without them the renderers draw the pack's 8x coverage pages) | the Mac app and the GL / web hosts use it by default (view only; `RUSH_PACK=0` or a chosen pack overrides it); the web build bundles it as `rush2049_pack.data` | 1,177 textures, 620 model files, 20 MB |
| *(no `meshes/`)* | moved to `tools/content/meshes/` (batch 12,  "App cleanup"): the extracted whole-venue / whole-car meshes, their texture tables (`png` = `textures/<KEY>.png` in this folder) and the animated-texture aliases (`textures/aliases.json` here is their merge, references/display-lists-and-textures.md) are content-tool data, not read by the app since the extracted-mesh view was removed | `tools/content`, `test_content.py` | |
| *(no `start/`, no `frontend/`)* | removed: no RAM snapshot is read at run time. Every venue / car starts from the game's own code (power-on boot from this folder, the game's menus, the game's race load: `gcb_standalone_start`); the menus' music state is the game's own main menu; the front-end RAM slices come from the game's own SELECT MODE state (`gcb_standalone_read`); car names from the game's data section (`gcb_resource_ram_read`). The old images are development test fixtures under `dumps/standalone/fixtures/` | | |
| `ui/` | ROM font sheets + metrics | ROMFont, MenuOverlay | |
| `dev/decomp_trajectory.json` | the old RushPhysics trajectory (self-test comparison column) | SelfTest | dev only |
| `data/` | cartridge-derived game data written once by `tools/playable/make_resources.py Rush2049-Mac/Resources`: `boot.bin` (IPL3 copy), `code_XXXXXX.bin` (code images), `NNN.bin` (resource id NNN as the loader leaves it), `MANIFEST.txt`. Committed since batch 9 (the extracted game data: data sections and resources, no code images). | gcb_resources_init (PI reads: boot.bin + raw resources, e.g. the MusyX sample bank 009.bin), gcb_boot_start (RUSH_BOOT=1: everything) | 187 files |

Moved here from `Sources/Resources` by `scripts/migrate_resources.py`
(`.rgba` + manifest -> keyed PNG). The files only the removed legacy renderer
used (`../Legacy/`) were deleted in batch 12 ( "App cleanup").
