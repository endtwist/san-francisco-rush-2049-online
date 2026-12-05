# The track and arena preview pictures at 8x

The round preview pictures of the select screens: resource 60 (`Rush2049-Mac/Resources/data/res/060_fe_track_icons.bin`),
19 TXHD records, each 128 x 128 texels, CI8 with a 256-entry RGBA5551 palette and 1-bit alpha that makes it a disc:

| records | what |
|---|---|
| TPIC1-6 | the race tracks (SELECT TRACK) |
| OPIC1 | a preview |
| SPIC1-4 | the stunt arenas |
| DPIC1-8 | the battle arenas |

The game stores them bottom row first and draws them flipped vertically. It loads each in 8 strips of 128 x 16 texels
(`tools/content/screens/screens_textures.json` has TPIC1's, screen `select_track`); every record's strip keys are computed
from its texels with the same draw params (`tools/remaster/trackpics.py`, `texpack/n64res.py key_at`).

## The folders

- `upright/`: the 128 px originals decoded with `n64res.records((60,))` / `Record.rgba()`, flipped to how the player sees them.
- `fal-in/`: those, flattened to RGB and **edge-filled**: the transparent texels outside the disc filled with the disc's edge
  colours, so the upscaler sees no hard edge against a background colour and the colour under the transparent pixels is the
  edge's (no dark fringe where the renderer filters across the edge).
- `fal-out/`: the raw fal.ai outputs of `fal-in/`, RGB, 1024 x 1024: SeedVR2 upscale, x8, seed 2049, default noise.
- `final-8x/`: the pictures the pack is made from: `fal-out/` with the **circle alpha**, 1024 x 1024 RGBA, upright. The alpha is
  an antialiased circle, the same for every record, centre (512, 520), radius 496.4 pixels (in texels (64.0, 65.0), radius
  62.05: the N64 records' 1-bit disc, identical in all 19). The recipe: `fal-in/` (edge-filled 128 px) -> SeedVR2 x8 -> circle
  alpha.
- `rejected/`: attempts the owner did not pick:
  - `fal-in2/`, `fal-out2/`, `final-8x/`: the smoothed attempt: `fal-in/` resized bicubic to 512 x 512, Gaussian blur 2.2 px,
    then SeedVR2 factor 2, noise_scale 0.3, seed 2049 (raw RGB 1024 x 1024), then the circle alpha;
  - `topaz/`: Topaz trials on SPIC1 (S1) and TPIC5 (T5): `*_cgi`, `*_low` (512 x 512 RGB, 4x).

## Into the pack

    tools/remaster/trackpics.py --art remaster-art/trackpics/final-8x --out Rush2049-Mac/Resources/pack

checks each picture against its record's N64 texels (upright, as the player sees it), flips it back to the stored order and
writes its 8 strips as `local/textures/<KEY>.png` (RGBA, 1024 x 128). `build_pack.sh` runs it when this folder is there. Replacing
a picture in `final-8x/` and running the line again is all a new upscale needs.
