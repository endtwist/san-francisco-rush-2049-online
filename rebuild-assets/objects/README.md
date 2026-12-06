# Hand-remastered objects (Track 4, first scene)

Each object is built by hand to `~/Downloads/rush-rebuild-review/phase1h/scene-spec.md`, one at a time. It lives in
`rebuild-assets/objects/<id>/`: `<id>.blend`, `record.json`, `check.json`, `lum.json`, `export.json`, `exports/`,
`renders/` and `inspector/`. The tooling is in `tools/objects/`.

## Framework

Blender is `/Applications/Blender.app/Contents/MacOS/Blender`. Run it with `nice` and one heavy job at a time.

| step | command |
|---|---|
| build | `Blender --background --factory-startup --python tools/objects/build_<id>.py` |
| geometry check | `Blender --background rebuild-assets/objects/<id>/<id>.blend --python tools/objects/check.py -- <id>` (exits 1 on failure) |
| export | `Blender --background --factory-startup --python tools/objects/export.py -- <id> [--glb] [--views] [--inplace] [--fields 1381,1387] [--fast]` |
| brightness | `/opt/homebrew/bin/python3.13 tools/objects/lum.py <id>` (record `lum_regions`; GL vs ours inside the object's mask) |
| finish | `/opt/homebrew/bin/python3.13 tools/objects/finish.py <id>` (the `_ours` crops on objects.json's `orig_crops` boxes, record, objects.json slots) |
| inspector shots | `cd ~/Source/rush-2049-online-lanes/hostfix/tools/pw && PLAYWRIGHT_DIR=$PWD PLAYWRIGHT_BROWSERS_PATH=$PWD/browsers node <wt>/tools/objects/shot.mjs <id> <outdir>` (needs the inspector on http://localhost:4173) |

Notes:
- `check.py` runs eight tests: closed, walls vertical, grounded, attached (nothing floating or buried in the mass), lights
  in open air, no self-intersection, no penetration of neighbouring original pieces, and the envelope. A deliberately
  broken copy was used to confirm it catches floating and buried parts, a light inside the mass, and crossing faces.
- `geo.py` builds closed-shell primitives (box, prism, frustum, ring, horizontal ring, mitred sweep) and the exact
  boolean helper.
- `mats.py` holds the procedural PBR materials, each with the tile size the export bakes it at.
- `common.py` holds paths, cameras, projection and objects.json I/O.
- The GLB is written in the `_old.glb` frame: objects.json `origin_blender_m` is the origin, glTF +X is Blender +X,
  and −Z is Blender +Y, not turned. Tiled materials are baked to JPEG base colour. `--pbr-maps` adds baked roughness and
  normal maps, but with it on the inspector drew the whole model white. That is still to debug, so it is off.
- The views render the object alone in the camera. The rest of the scene stays in for shadows and bounce light.

## Status

### B133 (c360, behind the chevron wall): FAILED cold review. Rebuild it.

The review is at `~/Downloads/rush-rebuild-review/objects-review/B133/REVIEW.md`. The pilot I built
(`tools/objects/build_B133.py`) followed the wrong texture.
- `oneframe_facade2.DRAWN_AS` maps c360 to 24BF (a canted bay and a fire escape), but the original model is drawn with
  **C360B1A8164D6808** (32×128).
- That texture gives **6 equal storeys of 3.81 m**, one bowed bay with a dentil hood per tile, on **both** faces.
- Dark piers, dark maroon walls.
- **3 of the 6 storeys are lit in every bay**, pale yellow-green: three full-width bands.
- No fire escapes, no shopfront, no string course. The bay pattern runs down to the ground.

The rebuild must follow the review's list:
- 6 × 3.81 m storeys, with bays on both faces.
- The three lit storeys.
- Cornice ≤ 0.8 m out, and the belt trimmed at the corner.
- Remove the features the texture doesn't show.
- Warm night colour, with dark unlit glass (the front was +36–45% too bright and blue).
- Window rooms 0.5–1 m deep. The bay rooms are 1.5–4 m today.
- Every face carrying its real material.

Already fixed in this tree:
- The pale "pier strips" and cream patches were facade faces the material pass took for window reveals: a pocket's
  outer bound included the wall plane.
- The reveals are masonry now.
- The service door has a surround.
- The GLB is in the `_old.glb` frame. The old export turned the model 180°, which is why the reviewer saw the facades on
  the opposite corner.

**Owner decision needed:** the west face is the one with B100 (8b83) standing against it, up to 15.24 m. Bays down to
the ground there would overlap B100. Either the west face carries bays only above B100's roof (the original's texture
is hidden behind B100 there), or B100 changes.

### Next in line (hold until B133 passes)

**B100** (8b83, `n64_8b8345bfae5d6daa_005`: x 13.26–25.45, y −165.05..−152.86, z −37.41..−22.17). Pack texture
8B8345BFAE5D6DAA is 64×128, one tile up the height and three tiles along each face. It shows the canted bay with a
fire escape in a blue colourway: dark blue wall (33, 42, 60), the middle bay row lit pale (168, 198, 171), tint
(255, 224, 178).

Neighbours (base.blend):
- `3f2bed` stands in front of the front face at ground level (z ≤ −35.9).
- `a304` is a plane at x 13.3 in front of the corner.
- `751e_005` is a wall touching the west face at y −159, up to z −32.8.
- The chevron hoarding `41711_001` ends at the front-left corner.
- The east side abuts B133.

Before building B100, confirm with the original pieces' object-id renders which pieces form B100 and which form B133.
