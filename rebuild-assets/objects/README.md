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
  and −Z is Blender +Y, not turned. Tiled materials are baked to JPEG base colour, roughness (quarter size) and normal
  (half size) maps (`--no-pbr-maps` leaves the last two out). No tangents (three.js derives them) and no lights in the GLB.
- The white model was the PBR bake: `export.py` set the colour space on the freshly baked roughness and normal images,
  and on a generated image that regenerates it and wipes the bake. The GLB then carried roughness 0 (a magenta
  packed image, G = 0) and an all-zero normal map. The bakes are created Non-Color and packed now. The room lamps also
  went into the GLB as punctual lights; they are left out.
- `shot.mjs <id> <outdir> [views]` sets the shared camera to named views (`default`, `nw`, `n`, `w`, `se`, `nw_zoom`,
  `w_zoom`, ...). The inspector's own default view looks from the south-east, at the original's untextured back.
- The views render the object alone in the camera. The rest of the scene stays in for shadows and bounce light.

## Status

### B133 (c360, behind the chevron wall): v3, waiting for the cold review

v1 failed (wrong texture). v2 failed `objects-review/B133-v2/REVIEW.md`. v3 is `tools/objects/build_B133.py`; its
docstring and `record.json` have the reading of the texture.
- C360B1A8164D6808 is sampled mirrored in U and V. A bay sits on every odd U and a wall panel on every even U, giving
  three bays on the north wall and two on the west wall.
- The windows are at the texture's own rows: 0.89, 3.93, 9.35, 12.44, 16.12 and 19.17 m, each 1.95 m tall. The storey
  lines follow the bands between them, not an equal 3.81 m grid.
- The bays are bowed, with a sill and a dentil hood at each storey, grey frames and rails, teal apron panels, and dark
  piers either side.
- Maroon brick between the bays, carrying the texture's bands, and a dentilled belt at 7.5 m (the texture's dentil band).
- 0.75 m cornice.
- Storeys 2, 3 and 6 are lit in every bay, warm yellow-green. Each lit room shows a pendant lamp with a glowing shade,
  furniture against the back wall, and curtains tied back at the edges. Dark rooms have at most a part-drawn curtain or a
  blind part-way down.
- The glass has damped reflections (IOR 1.08, specular level 0.03), so unlit panes read dark, not as sky.
- Weathering: mottled, streaked brick; dirty, chipped paint.
- The GLB carries a glow colour for lit materials (`gltf.emissive_glb`), so they glow in the inspector.
- The west wall is a party wall below B100's roof, with bays above it (owner decision; the reviewer has been told).

check.py passes. lum.py is within ±15% on every region.

Camera caveat for anyone using lum.py or the crops: in f1381 and f1387 the GL captures and the camera files disagree
around B133. GL's B133 roof line ends about 65 px short of where the projection puts the west wall's south end, and GL's
north wall reads wider. The lum regions keep to the north 10.7 m of the west wall, where both agree, and the oblique
north wall is one indicative region.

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
