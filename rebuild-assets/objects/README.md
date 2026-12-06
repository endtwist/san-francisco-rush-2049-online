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

### B133 (c360, behind the chevron wall): v7 failed review; v8 to do (handoff)

v7 failed: `objects-review/B133-v7/REVIEW.md` (evidence in `bright/boxes_*.png`, `bright/cfg.json`, `insp*/`). The far view
(f1150, -49 % west / -20 % north) and the lit colour are with the owner: change nothing for them. v8 is one commit with:
1. Lit regions too bright against the reviewer's boxes (`bright/cfg.json`): main west face +20 %, west lit bay +9 %; f1381
   lit bay +35 %, north face -16 %. The boxes measure whole bay regions, so glass area counts as well as per-pane luminance.
   Levers: the west top-storey sheers (v7 drew them across every light, `side_sheer` in `build()`); `GAIN_OF['hi']`; the
   north side-light curtains. Adapt `remaster-objs/scratch/v7/rb.py` to cfg.json's boxes and iterate with
   `export.py --inplace` + `finish.py`.
2. Brick aliasing: the east, south and party walls break into blotchy noise at mid distance (the party wall shows in game).
   Every brick face uses `brick` / `brick_n` (GLB: `brick_glb`, 1024 px over a 4.5 m tile, with normal and roughness maps).
   Suspects: the half-size normal map and the speck noise (`mats.brick`, `noise(40)`). Try a softer normal map or none on
   the walls, and lower-frequency speck.
3. Highlight slivers: pier edges and the sides of the cornice blocks go near-white at grazing angles. Bevel them, or give
   them rougher or darker side faces (`trim_hi` sides; the piers' `brick_pier`).
4. Door:
   - The lite glass reads as black holes. It needs a reflection and a hint of a dim hall behind: `door_lite` (26, 30, 32)
     plus the `glass` pane in `entry_doors`.
   - The reviewer says the bottom panels use the glass material. Check the GLB's material per primitive for `doorpanels`
     (the lower panel and the lite share that part) and make the panels wood.
5. The NW corner trim ends: the north courses below 15.24 m end square at the corner with raw caps. Stop them on a
   quoin or pier at the corner (north face u 0-0.45), or return them.
6. Unlit rooms: their furniture glows faintly (18/255). `furn_wood` is `lit_piece(..., FURN_TINT, 0.35)`: set the GLB
   strength to 0.
7. Lamp poles, fittings and cords use `frame` (painted). Give them a metal material (`metal()`).
8. A blue hairline along the top of the bay hood: probably the hood crown's top face catching the sky at grazing angles.
   Give `hood_prof` edge 5 (the top) `trim_top`.
9. The first west bay sits about 0.6 m further from the NW corner than in the original. Check `W_BAYS` (texture U 1 and 3,
   `W_TILE`) against the original's UVs and move it.
Rerun check.py (it was 9/9), export, lum, litpanes and finish, and the reviewer's boxes, then shoot and commit.


v6 failed, `objects-review/B133-v6/REVIEW.md`. What v7 changed:
- Hoarding: the four lowest north courses stop flush on the chevron hoarding's board (`band_run`, `board_x`). Each end ring
  is moved onto the board's slanted plane, 1.5 mm short of it on each side; the board's two faces are 4.2 mm apart. The
  runoff stains run up to the same cut. check.py passes 9/9 with no exception added.
- Night: the night brick and the GLB brick are separate. `brick` (west, back and east walls) is (104, 84, 40) at specular
  0.12, and `brick_n` is (106, 98, 56) at 0.06. The GLB bakes both from `brick_glb` (94, 66, 40): export.py
  `diffuse_from` can now bake a material no mesh uses (it is kept with use_fake_user). The glass IOR is 1.02.
  The reviewer's boxes, rerun: `remaster-objs/scratch/v7/rb.py` (v6 boxes) and `scratch/v6/nf.py` (the north face).
- West top storey: every light has a lit sheer drawn across it, so the panes glow evenly. North bays: the side-light
  curtains are tied back.
- f1150 is not solved (−51 %). In that frame the original's top-storey row reads as one lit band, wall columns included:
  its 32 px texture minifies to a few pixels and the lit lights bleed over the dark wall. At f1381 the same wall measures
  dark (21). Our Cycles render does not blur like that. Matching it needs a renderer-side LOD, or light on the wall itself.
  This is an owner call.
- Interiors:
  - Curtains, side curtains and blinds bake their glow through their folds, weave and slats (`M.glow_tex`; `curtain` and
    `blind` now have LampTint and GlowStrength nodes).
  - The shades are linen with their own glow (`lit_piece(night=...)`), and the dark rooms' furniture is grained wood.
  - Furniture is built in parts: a sofa or armchair on legs with a base, cushions and rolled arms; a bookcase carcass with
    shelves and books; a dresser with drawers, knobs and legs; a side table with legs and an apron.
  - Each lit room has a picture rail, the room walls' lamp falloff is stronger, and the door lites have glass in front of
    the dark hall.
- Trim:
  - The 7.62 m seam has two dentil courses, the belt and the same course mirrored below it (parts `*_lo`).
  - Bay belts start their dentils a whole block clear of the wall.
  - Brick mortar is softer (moiré), and the entry reveal is darker, grimed stone.
- export.py packs the GLB's normals as int8 (KHR_mesh_quantization, which three.js r147 reads). This saves about 0.5 MB and
  pays for the furniture.


v5 failed, `objects-review/B133-v5/REVIEW.md`. What v6 changed:
- North face at night. The reviewer's polygons are in `brightness_f13*_northface.json`; I reran them on the current crops with
  `remaster-objs/scratch/v6/nf.py`. v5: mean 0.77 / 0.67, unlit 0.86 / 0.82, unlit sRGB (27, 21, 26) against the original's
  (28, 25, 25). On this oblique face the pixels are mostly the bays, not the brick: dark glass reflecting the purple sky,
  blue-grey paint, and side lights covered by drawn curtains (1.2 % lit pixels against the original's 3.4-7 %).
  v6 changes:
  - The north bays' side-light curtains are tied back. The west bays keep v5's drawn curtains; their storey passes.
  - Bay paint, frames and panels are warmer, more neutral and rougher.
  - Glass IOR 1.04 (was 1.08).
  - Unlit rooms are dim plaster rather than black.
  - The north wall and its piers have their own neutral, matte brick (`brick_n`, `brick_pier_n`).
  Result: mean 1.03 (f1387) / 0.88 (f1381), unlit 0.91 / 0.85, unlit sRGB (28, 23, 25). The west face is unchanged:
  `west_brick` (22, 16, 20), `west_storey6` wall 1.03 / 0.94, lit panes 1.01 / 0.99.
- Dentils run continuously round each canted angle of the bays (`bay_dentils`). Each angle has a corner block on its
  bisector, and each facet is filled evenly from one corner block to the next.
- String courses run edge to edge. The v5 break at the chevron hoarding (x 43.11) is gone. **check.py now fails
  `neighbours` on exactly this:** the four lowest north courses cross the hoarding's board, an original game piece in four
  coincident frames, where it meets the wall at a slant (22 crossings each). The runoff stains stop at the board. The two
  ways out are an explicit exception for these pairs, or a notch at the board. This needs the owner's decision.
- Door brass is metallic 1 (`metal()`). The entry recess is cast stone (`M.stone`), and its floor is the step's stone.
- Bands and bay sills have a weathered wash: the top slopes 3 cm on the bands and 1.2 cm on the sills to the front, and is
  grimed (`trim_top`). The trim's roughness is 0.68. In v5 the flat, trim-coloured top caught the inspector's key light as a
  bright line.
- `brick_n` and `brick_pier_n` are tuned for the night scene only. They stand in for the game's per-face light: the same
  texture reads (28, 25, 25) on the north face and (22, 17, 19) on the west. The GLB shows the one street brick
  (export.py `diffuse_from` / `pbr_from`).
- Lit-room colour is unchanged (the original's, pending the owner's call on 2700-3000 K).


v4 failed narrowly, `objects-review/B133-v4/REVIEW.md`. What v5 changed (`build_B133.py`):
- Cornice dentils rebuilt. The v4 blocks stood flush on the frieze and faced the street in the same light as it, so with no
  shadows in the inspector only their lit sides showed, as dashes and slivers. v5 has solid 10 x 15 x 12 cm blocks every 16 cm,
  each sunk 7 mm into the frieze and the bed mould (no coplanar faces), and a corner block. Their faces use `trim_hi`; the
  recess, the bed mould's soffit and the corona's soffit use `trim_shade` (`geo.sweep(edge_mats=...)`). Hood and belt dentils
  are built the same way: 7 cm blocks at a 13 cm pitch. There is a modillion over every fourth block.
- Belt "wrap onto the party wall": no band shell lies on the west face below 15.24 m (checked in the blend). The bands in
  shot 25 are on the north wall's end panel (u 0-1.72 m, between the corner and the first bay's pier), and they end square at
  the corner. Geometry unchanged.
- Brick: albedo (94, 66, 40) on mortar (72, 64, 50), wet 0.12, specular level 0.22 (`mats.brick(spec=)`). Most of the night
  blue came from the brick's specular reflection of the sky. Halving the blue albedo moved the pixel's blue by 2, and specular
  0.5 -> 0.12 moved it by 11. Plain west brick in game, `west_brick`: ours (21.8, 15.8, 20.1) in f1381 and (22.0, 15.7, 20.5)
  in f1387, against the reviewer's GL (22, 17, 19). Luminance is about 0.94 of the original's.
  `west_storey6` wall is 0.97 / 0.88, `west_cornice` 0.97 / 0.90, `north_face` wall 0.97 / 1.03, and the lit panes 1.00 / 0.98
  (litpanes).
  lum.py now prints the wall pixels' mean sRGB; record `lum_regions.west_brick` is the plain brick between the west bays at
  storey 6. Its GL side is not comparable (the camera mismatch below); use our colour against the reviewer's GL (22, 17, 19).
- Runoff: two textures (dense fine, and sparse heavy in patches), periodic along u, each streak with its own length.
  `runoff_runs` splits every ledge into stains with their own length, height, texture and density, and leaves about a
  quarter of the stretches clean.
- Lit-room furniture: `mats.lit_piece` (wood grain, fabric, leaf, a painting, a mirror) and `books(glb_tint=)`. These bake
  an emission map of the albedo under a warm lamp tint for the GLB. The shades glow a saturated amber
  (`emissive_glb_strength`, new in export.py).
- Entry: a pair of deep-green panelled doors (stiles, rails, sunk raised panels, glazed lites, brass kick plates, knob,
  escutcheon, thumb turn, mail slot), a stone step, and a cast-stone casing (jambs and head) on the wall. The sill band ends
  inside the casing.
- Roof: `mats.membrane`, a granulated cap sheet with 1 m laps and ponding stains, turned up the parapet's inner faces. The
  coping is sheet metal and overhangs 5 cm inward and 3 cm over the back walls.
- The back and east walls use the street brick (`brick_lot` was removed).

v4 notes follow.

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
