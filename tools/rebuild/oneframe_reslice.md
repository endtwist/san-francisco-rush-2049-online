# One frame, rebuilt on the original track: tags and re-slicing

`tools/rebuild/oneframe.py` rebuilds the corner at race time 4.41 s (field 1429). It works on top of the original track model and renders from the game's own camera (render2's capture of the field, 69.02° vertical). This note covers how each new object is tied to the original piece it replaces, and how an export would cut the new scene back into the game's per-segment pieces for render2. The exporter itself is not built.

## The base and its ids

`base` imports every original triangle within 900 ft of the eye and in front of it from the local dump (`extract.py`). The dump stays in the lane's work directory ($REBUILD_ROOT/work, default rebuild-assets/work: the folder is in git, the dump is kept out of it: game texels). Effects (tyre smoke, dust puffs, skid marks) and decals are left out. That gives 329 pieces in the collection `n64_base`.

A piece is the original's triangles that share one texture and are joined by shared corners. The dump records the draw stream, not the game's object ids, so a piece is identified by three properties:

| property | meaning |
|---|---|
| `n64_tex` | the original's texture key (a 64-bit hash of its texels) |
| `n64_piece` | the piece's index among that key's pieces, in dump order |
| `n64_seg` | the index of the nearest segment in the collision resource `142_road_TRACK4.bin` (the track's own segment numbering) |

The object name is `n64_<tex>_<piece>`.

## The tags on the new objects

`remaster` builds every new object from, or at, one base piece, and copies its tags:

- `n64_tex`, `n64_piece`, `n64_seg`: copied from the base piece.
- `replaces`: the base piece's object name.
- `replaces_all` (only where one new object stands in for several original pieces): a comma-separated list of those pieces. The lamp sprites are crossed pairs, so each lamp replaces one pair. The chevron board's four animation-frame textures cover the same faces, and the new board replaces all four.

| original | new object | geometry |
|---|---|---|
| road (5 keys, and the concrete strip `d9cdd6c7…_002` in front of the board, which the original's frame shows as road) | `of_n64_<tex>_<i>` | the piece's own faces |
| cable car tracks | `of_tracks_n64_<tex>_<i>` | on the two road keys with rails: per track two steel rails (3 ft 6 in gauge) and their flangeways, the cable slot with its two lips, laid along the lines of the original's rail texels (u 104 and 152 of the mirrored strip) through the piece's own triangles, 4 mm proud |
| pavement, plaza | `of_n64_<tex>_<i>` | the piece's own faces |
| grass bank | `of_n64_<tex>_<i>` | the piece's own faces, with a Geometry Nodes modifier scattering modelled grass tufts on them (dense within 45 m of the eye, none past 160 m) |
| retaining wall | `of_n64_<tex>_<i>` | the piece's own faces |
| buildings | `of_n64_<tex>_<i>` | on the piece's own planes: the wall with its openings, and in front of it the bays, window units, cornices, bands and piers its structural spec places (`oneframe_facade.py`) |
| the sign and its band | `of_n64_ce0daf…_000`, `of_n64_12496c…_<i>` | the piece's own faces, given depth |
| fence | `of_n64_88860846c4b67f2d_000` | the panel strip's own faces |
| fence posts | `of_fenceposts_…` | steel posts at the strip's vertical edges |
| chevron board | `of_n64_41711a7a961379d0_<i>` | the board's own faces |
| chevron light | `of_chevron_light` (area light) | in front of the board |
| tree sprites | `of_tree_NNN_<model>` | a street tree from the owner's packs at each sprite's foot, at its height |
| forest walls | `of_tree_NNN_<model>` | along each face's foot, a row of the pack's conifers as tall as the wall stands there and two rows of its far trees behind |
| lamp sprites | `of_lamp_NN`, `of_lamp_lens_NN`, `of_lamp_sleeve_NN`, plus the lights `of_lamp_flood_NN` and `of_lamp_sleeve_NN` | one mast per crossed pair, at the pair's position and height |

`oneframe_tags.py` writes the full table (`tags.tsv`) and checks that every object of the `remaster` collection carries a tag naming a real base piece, and that every base piece is replaced. For this frame:

(v1, 383 objects; v2's count is in its tags.tsv.)

## How an export would re-slice it for render2

render2 draws the track as per-segment pieces: for each segment, its draw list of meshes and the texture each one binds. Re-slicing the new scene back into those pieces works like this:

1. **Group by segment.** Collect the `remaster` objects by `n64_seg`, and within a segment by `replaces` / `replaces_all`. Each group is the new content of one original piece, so render2's per-segment visibility (which segments draw from where) carries over unchanged.
2. **Same-face objects export as they are.** Road, pavement, grass, walls, fence, chevron board and facades are the original piece's own faces with new UVs and materials. Each one exports as one mesh per material in that segment's slot. Vertex positions already match the game's to the dump's precision, so the collision and the keep-out are untouched.
3. **Objects grown at a piece get cut at the segment boundary.** These are the trees, the lamps and the fence posts. An object whose bounds cross a boundary between two segments' road stations is split there: a triangle goes to the segment whose station plane its centroid falls behind. Each half keeps its tags.
4. **Lights become per-segment light lists.** The lamp floods, the amber sleeves and the chevron area light export as KHR lights under their segment, so render2 can enable the lights of the segments it draws.
5. **Materials and textures.** The new PBR sets (all CC0 or self-made, listed below) replace the original's texture binding per piece. The original's textures are not exported or referenced.
6. **Check.** The parity judge (`tools/parity/run.sh --geom-only`) runs on the export as for the track build. Same-face objects must match the original's surfaces exactly. Grown objects must stay inside their original's footprint plus the existing exemptions (N64-matched trees and lamps), and out of the keep-out.

## What the new materials are made of

| material | source |
|---|---|
| asphalt | Poly Haven `asphalt_02` (CC0): albedo, normal and roughness in world space, wet (roughness 0.14–0.42 from a noise: puddles) |
| road paint | self-made, per road texture of the original. The lines are laid out where the original's white and yellow texels are (layout only: its texel grid read as a mask, mirrored at u 128 as the game draws it) and redrawn at 8× resolution in our colours, with rounded ends and wear. The kerb edges of the two corner keys are grey concrete, not paint. Each cable car track sits in a 1.9 m concrete strip with dark joints. |
| rails | self-made: worn polished steel (metallic, roughness from a noise); flangeways and the slot near-black |
| pavement, plaza | Poly Haven `concrete_pavement` (CC0) |
| grass bank | Poly Haven `leafy_grass` (CC0) under the blades; the blades self-made (14-blade tufts, green to straw by tuft, darker at the root) |
| retaining wall | Poly Haven `concrete_wall_003` (CC0) |
| far ground | Poly Haven `brushed_concrete` (CC0) |
| chain link | self-made: diamond mesh with alpha, post, top and bottom rails, galvanised metal |
| chevron board | self-made: dark steel panels with seams, a bold LED "<" per panel (dot grid), emissive. One chevron per 40 of the original's 128 texels along the board, as the original's are spaced. |
| facades | Poly Haven `distressed_painted_planks` (siding), `painted_plaster_wall`, `metal_plate`, `concrete_wall_003`, `painted_metal_shutter` (garage doors), `black_painted_planks` (doors), all CC0, tinted to the colours sampled from the original's facade; glass and lit rooms self-made |
| sign, band | self-made: our own wording and layout in the original's colour family; the band a steel kick panel with an amber reflector strip |
| trees | the owner's tree packs (`tree_assets.py`; tools/rebuild/manifest.json `tree_packs`): the low-poly forest tree pack's conifers and far trees (needles tinted toward a dark Bay Area green), the mmc broadleaves |
| lamps | self-made geometry: tapered mast, arm, floodlight head with an emissive lens, lit amber sleeve |

No texel of the game's textures is copied into a new material. They were used only as colour and layout reference: where the markings and rails are, the chevron spacing, each facade's storeys, bays, openings and colours (`oneframe_facade.py` STRUCT: rectangles in texel rows, read off the texture; its colours sampled at run time).
