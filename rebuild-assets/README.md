# rebuild-assets

The working root of `tools/rebuild` (`$REBUILD_ROOT` defaults here): everything the rebuilt stretch and the one-frame test read
or make, committed so none of it lives only on one machine.

| folder | what | source and licence |
|---|---|---|
| `assets/download/` | the CC0 texture and model sets and the OFL fonts, as `tools/rebuild/fetch_assets.py` downloads them | `tools/rebuild/manifest.json` (Poly Haven, CC0; Google Fonts, SIL OFL 1.1) |
| `art2/` | the prepared textures and generated art (`tools/rebuild/gen_art.py art2`): tiling sets, our own signs, facades, decals | made from `assets/download/` |
| `trees_src/` | the owner's tree packs, unzipped by data file only (no .blend opened or unpacked) | `tools/rebuild/manifest.json` `tree_packs`: licences not all confirmed (see there) |
| `oneframe/v2/`, `oneframe/v2b/` | the one-frame test (v2b: v2 with the facades lit at night, the chain-link rebuilt, the sidewalk under the lamps restored; night frame only)'s scene (`remaster.blend`), its renders (night, day, clay), close-ups and its own textures (`tex/`) | made here |
| `work/` | the local dump goes here (`work/layout.npz`, from `tools/rebuild/extract.py`) | committed (owner's decision, 2026-12-04) |

Committed by the owner's decision (2026-12-04): the dump (`work/layout.npz`), the captures of the game's frames (`cap/`), the base scenes (`oneframe/*/base.blend`) and the renders of the original's texels (`base_view.png`, the close-ups' `*_base.png`).
`assets/download/jacaranda_tree/jacaranda_tree.bin` (199 MB) is in Git LFS.
