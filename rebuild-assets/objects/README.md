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
| lit panes | `/opt/homebrew/bin/python3.13 tools/objects/litpanes.py <id>` (record `lit_panes`: matched pane boxes per image; colour, L*, luminance ratio) |
| finish | `/opt/homebrew/bin/python3.13 tools/objects/finish.py <id>` (the `_ours` crops on objects.json's `orig_crops` boxes, record, objects.json slots) |
| inspector shots | `cd ~/Source/rush-2049-online-lanes/hostfix/tools/pw && PLAYWRIGHT_DIR=$PWD PLAYWRIGHT_BROWSERS_PATH=$PWD/browsers node <wt>/tools/objects/shot.mjs <id> <outdir>` (needs the inspector on http://localhost:4173) |

Notes:
- `check.py` runs nine tests: closed, walls vertical, grounded, attached (nothing floating or buried in the mass), lights
  in open air, no self-intersection, no penetration of neighbouring original pieces, the envelope, and drivable: no vertex
  in the keep-out space `tools/rebuild/keepout.py` derives from the game's own road / collision resource (the course,
  1.2 m beside it, up to the chase camera's eye), with the clearance to it. A deliberately broken copy was used to confirm
  it catches floating and buried parts, a light inside the mass, and crossing faces.
- `geo.py` builds closed-shell primitives (box, prism, frustum, ring, horizontal ring, mitred sweep) and the exact
  boolean helper.
- `mats.py` holds the procedural PBR materials, each with the tile size the export bakes it at. World-tiled ones read
  world metres; `room_surface` (a lamp-lit room wall, ceiling or floor) and `decal` (alpha-blended soot and runoff) read
  the mesh's own UVs (`gltf.uv_local`), set by the build.
- Export options per material (`gltf`): `bake_res`, `no_pbr`; `emit_tex` bakes the emission map for the GLB with the
  material's `LampTint` / `GlowStrength` nodes set to `glb_tint` / `glb_strength` (the inspector's glow, not the night
  scene's), played back at strength 2 so it does not clip; `glb_base_scale` darkens a lit room's albedo in the GLB;
  `alpha_tex` bakes `DecalAlpha` into a PNG's alpha. A world-tiled material's noise is periodic on its tile (`NB.noise`: the
  wall coordinates wrapped onto a torus in 4D), so the baked tile repeats with no seam -- plain 2D noise showed a line at
  every tile edge on a blank wall, and blending the tile with itself rolled half a tile left a diamond lattice.
- `common.py` holds paths, cameras, projection and objects.json I/O.
- The GLB is written in the `_old.glb` frame: objects.json `origin_blender_m` is the origin, glTF +X is Blender +X,
  and −Z is Blender +Y, not turned. Tiled materials are baked to JPEG base colour, roughness (quarter size) and normal
  (half size) maps (`--no-pbr-maps` leaves the last two out). No tangents (three.js derives them) and no lights in the GLB.
- The white model was the PBR bake: `export.py` set the colour space on the freshly baked roughness and normal images,
  and on a generated image that regenerates it and wipes the bake. The GLB then carried roughness 0 (a magenta
  packed image, G = 0) and an all-zero normal map. The bakes are created Non-Color and packed now. The room lamps also
  went into the GLB as punctual lights; they are left out.
- `shot.mjs <id> <outdir> [views]` sets the shared camera to named views (`default`, `nw`, `n`, `w`, `se`, `nw_zoom`,
  `w_zoom`, ...) or exact ones (`name=px,py,pz@tx,ty,tz`, the inspector's frame). `SHOT_GPU=metal` renders on the GPU,
  as the reviewers do. The inspector's own default view looks from the south-east, at the original's untextured back.
- The views render the object alone in the camera. The rest of the scene stays in for shadows and bounce light.

## Status

### B133 (c360, behind the chevron wall): v4, waiting for the cold review

v1 failed (wrong texture). v2 failed `objects-review/B133-v2/REVIEW.md`, v3 failed `objects-review/B133-v3/REVIEW.md`
(lit windows neutral and identical, flat lit rooms, party-wall brick striping, trim returns on the party wall, thin wear).
v4 is `tools/objects/build_B133.py`; its docstring and `record.json` have the reading of the texture.
- C360B1A8164D6808 is sampled mirrored in U and V. A bay sits on every odd U and a wall panel on every even U, giving
  three bays on the north wall and two on the west wall.
- The windows are at the texture's own rows: 0.89, 3.93, 9.35, 12.44, 16.12 and 19.17 m, each 1.95 m tall. The storey
  lines follow the bands between them, not an equal 3.81 m grid.
- The bays are bowed, with a sill and a dentil hood at each storey, grey frames and rails, teal apron panels, and dark
  piers either side. Maroon brick between, carrying the texture's bands, a dentilled belt at 7.5 m, 0.75 m cornice.
- Storeys 2, 3 and 6 are lit in every bay; every lit room is different (`make_looks`): lamp 2500-3200 K, brightness
  x0.75-1.25, a pendant / floor lamp / table lamp, wallpaper (stripe, trellis, plain, wainscot), two furniture pieces in
  silhouette and a picture or mirror, front curtains tied back / half drawn / a sheer / a blind / none, and drawn curtains
  in the side lights. Walls, ceiling and floor are lamp-lit with falloff (`mats.room_surface`), the floor darkest.
- Glow colours: night scene amber, `NIGHT_RGB` (R 1, G 0.76-0.94, B 0.06-0.14, before the glass and the sky add blue);
  inspector `GLB_RGB` (R 1, G 0.97-0.995, B 0.28-0.40) through baked emission maps. Every emission texel has R >= G.
- Lit panes in game, `litpanes.py` (f1381, the west top storey): GL (70, 67, 28) / (71, 68, 29), ours (71, 60, 32) /
  (74, 63, 33), luminance ratio 1.00 / 0.97. Inspector: a sheer pane (154, 153, 114) against the original's (160, 173, 120).
- Weathering: runoff decals under every bay sill and sill band, soot under the cornice (wall, piers, bay tops); the
  brick's streaks come in patches; periodic noise, so the baked brick tile has no seams (the party wall reads as brick,
  no stripes or tile lines, at 20-30 m).
- The west wall is a party wall below B100's roof (owner decision): plain brick, and the bands stop square at the corner.
- Drivable: the north bays stand 0.75 m out, inside the original's ground strip (y -152.86..-149.81, behind the chevron
  hoarding); check.py `drivable` finds no vertex in the keep-out space, 3.9 m clearance to the course. They stay.
- The recessed entry (no door in the texture) stays: the spec's entry rule allows it.

check.py passes all nine tests. lum.py: walls within +-10% everywhere; `west_storey6` mean 1.19 (f1381) / 1.01 (f1387) and
`north_face` 0.80 / 0.90. The lit storey regions are not like for like: our bays' lights (front and side lights, 3 m of bay)
cover more of the region than the texture's narrower lights, so the matched-pane numbers above are the brightness test.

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
