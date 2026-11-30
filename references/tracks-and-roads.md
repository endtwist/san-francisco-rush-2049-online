# Tracks and roads

This file describes the game's 19 levels (six race tracks, eight battle arenas, four stunt arenas and
the obstacle course): the files each level is made of, the coordinate system, the visible geometry
and how the game culls and draws it, the road and collision file and the ground query the car
physics runs on it, moving collision, and the animated set pieces that follow paths.

How resources are loaded is in `rom-and-resources.md`. The display-list and texture formats are in
`display-lists-and-textures.md`. The AI route files are in `ai-drivers.md`, the minimap in
`hud-and-minimap.md`, and car body physics in `car-physics.md`.

## The 19 levels

Each level has four resources, in four families of 19 ids. The level index is also the game's track
index.

| index | name | on screen | geometry | placement | road | route | backward route |
|---|---|---|---|---|---|---|---|
| 0-5 | TRACK1-TRACK6 | TRACK 1-6 | 101-106 | 120-125 | 139-144 | 158-163 | 177-182 |
| 6-13 | DM1-DM8 | BATTLE 1-8 | 107-114 | 126-133 | 145-152 | 164-171 | - |
| 14-17 | STUNT1-STUNT4 | STUNT 1-4 | 115-118 | 134-137 | 153-156 | 172-175 | - |
| 18 | OBSTACLE1 | OBSTACLE | 119 | 138 | 157 | 176 | - |

The race tracks also have a shared prop catalog each (resources 82-87, `0x52 + track`). The name
strings (`TRACK1`, `DM1` and so on) are the level ids stored in each placement file.

Cartridge offsets of the geometry streams (raw DEFLATE; each inflates to 1.05-1.58 MB for the race
tracks):

| level | cartridge | level | cartridge | level | cartridge |
|---|---|---|---|---|---|
| TRACK1 | 0x43FE80 | DM1 | 0x791700 | STUNT1 | 0x812BE0 |
| TRACK2 | 0x4D2FA0 | DM2 | 0x79CEF0 | STUNT2 | 0x823B10 |
| TRACK3 | 0x555850 | DM3 | 0x7A5350 | STUNT3 | 0x833840 |
| TRACK4 | 0x5D6160 | DM4 | 0x7B6570 | STUNT4 | 0x84B5B0 |
| TRACK5 | 0x65D410 | DM5 | 0x7CB360 | OBSTACLE1 | 0x864F40 |
| TRACK6 | 0x6E3080 | DM6 | 0x7E05E0 | | |
| | | DM7 | 0x7F0980 | | |
| | | DM8 | 0x803510 | | |

TRACK1's geometry is 0x93114 bytes compressed and 0x123920 (1,194,272) bytes decoded.

### Track selection

The selected level index is kept in several places at once: the u32 words 0x803BA84C, 0x803BAC78
and 0x803BAC90 in the front-end overlay, and the bytes 0x8013A074 (last race track, written only in
game mode 0), 0x801427A0 and 0x8014978C. The race code reads the s8 at 0x8014978C. The track-select
screen shows TRACK 1 and TRACK 2 again for indices 19 and 20.

The battle arenas BATTLE 7 and 8 and the stunt arenas STUNT 2-4 only start from their own game
mode (BATTLE or STUNT). If one of them is forced into a single race, the game stops after car
select. BATTLE 1-6, STUNT 1 and the obstacle course also start from SINGLE RACE. The obstacle
course is a three-lap course with eight gold and eight silver coins.

## Coordinates and units

World units are feet. x points east, y up and z north. The system is left-handed: drawing raw
(x, y, z) through a right-handed camera mirrors the picture, so a right-handed viewer must negate
one axis.

Model vertices are s16 in 1/16 ft. An instance places a model with `world = M * (v / 16) + pos`.
The road file uses s16 feet plus 1/32-ft fractions. The RSP matrices the game builds hold positions
relative to the eye, multiplied by 16, in s15.16 fixed point.

## Level geometry

The geometry resource is an OBJS container (`rom-and-resources.md`) with the chunks IMAG, TXLD,
OBHD, PLHD, TXHD, OBJS, PATH and PTHD. The chunk table sits at the end of the file. Pointers inside
are container offsets until the loader relocates them.

- OBHD holds the level's models (88-byte records with up to several levels of detail; the record is
  described in `cars-and-models.md`). TRACK1 has 123 models and TRACK4 121.
- OBJS holds the F3DEX2 display lists of those models and their vertex pools.
- TXLD, TXHD, PLHD and IMAG hold the texture-load display lists, texture records, palette records
  and the texel data (`display-lists-and-textures.md`).
- PATH and PTHD hold the animation paths (below).

Size of the visible geometry per level (triangles drawn by the level's own models, and distinct
texture images):

| level | triangles | textures | level | triangles | textures |
|---|---|---|---|---|---|
| TRACK1 | 19,309 | 278 | DM1 | 885 | - |
| TRACK2 | 18,597 | 248 | DM2 | 576 | - |
| TRACK3 | 17,740 | 214 | DM3 | 1,168 | - |
| TRACK4 | 20,369 | 261 | DM4 | 1,012 | - |
| TRACK5 | 20,236 | 213 | DM5 | 994 | - |
| TRACK6 | 36,391 | 244 | DM6 | 976 | - |
| STUNT1 | 3,172 | 26 | DM7 | 1,049 | - |
| STUNT2 | 3,446 | 26 | DM8 | 1,022 | - |
| STUNT3 | 3,412 | 25 | OBSTACLE1 | 11,769 | 52 |
| STUNT4 | 4,035 | 39 | | | |

The eight battle arenas together use 282 texture images. Some triangles are drawn untextured, in
vertex colour only (for example 134 on the obstacle course, including part of the tunnel wall next
to the start). Some texture images in the battle arenas (DM8 among them) are rewritten in RAM while
the race runs.

### Placement files

The placement resource (ids 120-138) lists the model instances of the level. It starts with a
32-byte header:

| offset | meaning |
|---|---|
| +0x00 | u32 pointer |
| +0x04 | u32 4 |
| +0x08 | u32 1 |
| +0x0C | u32 pointer to header + 0x20 (the first record) |
| +0x10 | char[16] level id, for example `TRACK1` or `OBSTACLE1` |

The 0x68-byte instance records follow:

| offset | meaning |
|---|---|
| +0x00 | name, up to 16 characters |
| +0x10 | 3x3 float rotation matrix, by rows |
| +0x34 | float position (ft) |

TRACK1 has about 155-158 instance records and TRACK4 197. The records do not move during a race:
animated objects use a separate system (below).

Most names are the names of models in the level's own OBHD chunk. The rest are drawn from the
shared catalogs under other names:

| placement name | models drawn |
|---|---|
| GOLDCOIN | GOLDCOING_COIN + COIN_GLOWG1 |
| SILVERCOIN | SILVERCOINS_COI + COIN_GLOWG1 |
| CONE1_FW | CONE1G1 |
| FLAG2_*_OFF* | FLAG2O1..FLAG2O10 (animation frames) |
| METER | METERG2 |
| NOPARK, STOPHIT, SLOWHIT, THINKHIT, MPH45HIT, GETOFF, GASPUMP | the same name + `G1` |
| WEPICON_x | WEPICON_xL1_ |

Some records are not drawn at all: COLLISION, CURVEHIT and RAT on TRACK2 are trigger volumes. Every
race track and stunt arena has 8 GOLDCOIN and 8 SILVERCOIN records. The battle arenas place
weapon pickups (`WEPICON_CANN`, `GATT`, `GREN`, `MINE`, `MISS`, `RAM`, `ROCK`, `SONC`, one each, and
6-9 `WEPICON_POWUP`). STUNT3 has 8 CACTUS records. The obstacle course's rolling spiked mace is an
animated object and is not in its placement file.

### Scene nodes

Everything the game draws in 3D is a scene node: level pieces, sky, cars and their wheels, smoke,
coins, flags, 3D HUD icons and the 3D buttons of the menus. Scene nodes are 0x44-byte records at
0x8012E700 (TRACK1 has 403 during a race, TRACK4 426).

| offset | meaning |
|---|---|
| +0x00 | flag word: bit 31 = hidden by the scenery mask; `0x100 << view` = hidden in that view; bit 2 = forced level of detail (level = flags & 3); bit 3 = always measure the distance; 0x80 = no matrix; 0x400000 = far backdrop; 0x10000 and 0x8000 select the axes matrix builder; 0x1000 = vertex load |
| +0x08 | pointer to the object's placement data (the instance record + 0x10: rotation, then position at +0x24) |
| +0x0C | level-of-detail distance scale |
| +0x14 | model id: list `id >> 10` in the table at 0x801161F4 (8 bytes per list: pointer, count), record `id & 0x3FF` |
| +0x16 | s16 first child, -1 for none |
| +0x18 | s16 next sibling, -1 for none |
| +0x1A | mode field that selects the light commands |

Helpers in `game/render/` create, link, show, hide and pose nodes (`scene_node_create.c`,
`scene_node_link.c`, `scene_node_show.c`, `scene_node_hide.c`, `scene_node_pose_set.c` and others).

### Drawing a view

`render_view` (0x8009F058, `game/render/render_view.c`) draws one camera view. Camera k is a
0x98-byte record at 0x80150B70 + k * 0x98, with the eye position at +0x24. In order it:

1. runs the scenery cull for the view, `trk_scenery_cull` (0x8009EBC0, `game/track/track_render.c`);
2. sets the viewport and scissor from the camera record, the fog colour and the fog multiplier and
   offset from the camera's fog range;
3. loads the projection (guPerspective, or guOrtho for an orthographic camera) and the look-at
   matrix. The look-at matrix is flipped when the mirror flag 0x80140A04 is set;
4. walks the scene tree with `scene_walk` (0x8009DD88, the scene walker,
   `game/render/scene_walk.c`) from the scene root at 0x8015B254;
5. emits the 88-byte poly records at 0x8015B268 flagged for this view.

In split screen it runs once per view. The view count is the byte at 0x80146204.

The scene walker skips a node when bit 31 is set or when `track_collision_edge` (0x8009DD18,
`game/render/scene_node_visible.c`) reports it hidden in this view. For each node it writes a vertex
load (flag 0x1000), a matrix (built into the buffer at 0x8015B260 with one of three builders), light
commands, an optional sub-list, the node's model, the children, and a matrix pop. The model is drawn
by the node-model routine (0x8009C8F0, `scene_node_model_draw` in the function list, also in
`game/render/scene_walk.c`), which picks the level of detail, fades the primitive alpha and emits the
level's display list.

### Level of detail

A model record (88 bytes) has its level count n at +0x16, level k's switch distance at
+0x0C + 16k, its display list at +0x20 + 16k, and the cull distance at +0x0C + 16n (0 means never
culled by distance). With d the distance from the eye to the instance and s the node's distance
scale (+0x0C):

- the node is skipped when the cull distance is non-zero and `cull * s < d`;
- otherwise the level is the highest k with `d >= switch_k * s`;
- with flag bit 2 the level is forced to `flags & 3`.

For example the second level of `CAR3FRAME1` switches in at 600 ft.

### Matrix builders and draw distance

The three matrix builders write a 64-byte RSP s15.16 matrix whose translation is
`(instance - eye) * 16`:

| builder | address | used for |
|---|---|---|
| `scene_mtx_instance` | 0x8009D45C, `game/render/scene_mtx_instance.c` | rotation from the instance record |
| `scene_mtx_axes` | 0x8009D99C, `game/render/scene_mtx_axes.c` | rotation from a global 4x4 matrix (0x80124EF0, or 0x80124F30 with flag 0x8000), optionally scaled through a copy at 0x801403D8 |
| `scene_mtx_far` | 0x8009D708, `game/render/scene_mtx_far.c` | far backdrops (flag 0x400000): beyond 1600 ft the object is pulled in to 1600 ft and shrunk by the same factor; never culled |

The instance and axes builders return 0 when any component of `instance - eye` reaches 2048 ft,
the limit of s15.16 after the x16 scale. The node and its subtree are then skipped. This is the
game's effective draw distance in single-screen play. A separate far-distance test (a 2000 sentinel
at 0x80151AA0) only applies in split screen.

Objects whose eye-relative translation would come close to that limit (about 25,600 units, or
1,600 ft) are drawn with their whole model-view matrix multiplied by a factor k < 1 (for example
k = 0.852 for a piece of STUNT2 at 25,585 units). Clip x, y and w all scale by k, so the picture is
the same; only the depth changes.

### Scenery cull

`trk_scenery_cull` (0x8009EBC0) takes `(view, eye, force_all)`. It finds the road-stretch box
nearest to the eye: 0x68-byte boxes listed at the pointer 0x80149B80, each with x and z extents and
a y floor; the score is the horizontal distance plus the height above the floor. It then sets or
clears bit 31 on the level's scenery nodes from that stretch's 128-bit mask in a per-track table.
The per-track table bases come from the jump table at 0x80123B14 (TRACK1 0x8011B898). The scenery
node count per track is the byte at 0x8011E748 + track (TRACK1 117, TRACK4 121), and the first
scenery node index is the s16 at 0x80149D90. A non-zero s8 at 0x8014061A disables all scenery.
`render_view` calls it with `force_all = 0`.

### Sky

The sky model (`SKYSKY`, or `STUNTSKYSKY` in STUNT4) is called first in the frame. Its model-view
matrix is `(local / 16 + (camera.x, 0, camera.z)) * C`: it follows the camera horizontally and stays
at its authored height. Most skies switch depth test and write off (render mode 0x0F0A4000). STUNT1's
sky uses 0xC8112230 (depth test and write on).

The sky is a low-poly surface of revolution about the eye's vertical, drawn from flat panels. On TRACK1 (and TRACK5, the same
model): a 10-sided prism of radius 28,800 from 9,000 units below its top, a cone-frustum band above it (radius 28,800 to
19,074) and a cone lid to an apex, so 36 degrees per panel. Each wall and band panel has one 64 x 32 CI8 texture, clamped,
covering it edge to edge (s across the panel, t upwards); the ten panels use five textures, each twice, the second time
mirrored, so the picture is a 180-degree strip reflected at two opposite corners. The lid has a 4 x 4 wrapped texture. TRACK2,
TRACK3 and STUNT3 are built the same way; DM1, STUNT1 and STUNT2 use a 64 x 64 wrapped texture. TRACK4 and TRACK6 (24-degree
panels, four bands and a floor disk) have their rings' centre 700-900 units off the model's origin and their lid and floor
centres another 1,000 off that. Bilinear filtering stops at every panel edge (each panel's own clamped texture), and the
picture's lines bend at every corner (flat panels).

| levels | sky |
|---|---|
| TRACK1-6, DM1, STUNT1-3 | drawn |
| DM8 (`SKYSKY`), STUNT4 (`STUNTSKYSKY`) | in the catalog but never drawn |
| DM2-DM7, OBSTACLE1 | none |

### Optional geometry

Some model display lists contain blocks that are drawn only in certain configurations. In the ROM
each block starts with a 0xE0 command with sub-code 1 and an index. When the level loads,
`dl_relocate` (0x80096734, `game/render/dl_relocate.c`) rewrites every such command whose bit
`1 << index` is not in the load mask into a G_DL branch (0xDE01) to the end of the block, so the
block is skipped. The mask is built by `res_slot_fixup`: bit 1 (value 2) for one player, bit 2
(value 4) for two players, bit 4 (value 16) when BACKWARD (0x80152570) is on, otherwise bit 3
(value 8).

In a forward one-player race TRACK1 skips 29 such blocks (462 triangles: overhead trolley wires and
blocks using the AL_BARRIER textures) and TRACK6 skips 700 triangles of road-edge markers. A race
frame follows about 33 of these branches.

## The road and collision file

The road resource (ids 139-157) is what the car physics drives on. It is big-endian. When it loads,
`road_tables_init` (0x800AB638, `game/track/road_tables_init.c`) takes the header pointer at
0x801526DC, keeps it at 0x801526F0 and sets the table pointers:

| part | size | pointer | contents |
|---|---|---|---|
| header | 16 B | 0x801526F0 | u16 count[6], u32 poly-list bytes |
| road segments | count[0] * 0x84 | 0x80152034 | the road centre line and its shape |
| quadtree nodes | count[1] * 0x14 | 0x80124EEC | spatial index over the polys |
| polys | count[2] * 0x18 | 0x801497F8 | collision polygons |
| vertices | count[3] * 8 | 0x8015201C | |
| movers | count[4] * 0x20 | 0x801525EC (count also at 0x8015267C) | moving collision |
| vertex-index lists | count[5] bytes | 0x80152568 | |
| poly lists | poly-list bytes | 0x80152460 | per quadtree leaf |

The parts follow each other with no gaps, and their sizes add up to the file size exactly.

| level | segments | nodes | polys | vertices | movers | vertex-index bytes | poly-list bytes |
|---|---|---|---|---|---|---|---|
| TRACK1 (139) | 594 | 1,413 | 4,377 | 9,368 | 27 | 25,153 | 38,757 |
| TRACK2 (140) | 541 | 2,265 | 6,051 | 12,309 | 51 | 33,689 | 50,472 |
| TRACK3 (141) | 425 | 3,476 | 6,162 | 14,288 | 52 | 33,903 | 99,492 |
| TRACK4 (142) | 377 | 1,407 | 4,436 | 9,402 | 12 | 26,980 | 27,589 |
| TRACK5 (143) | 494 | 2,241 | 6,076 | 13,650 | 62 | 36,018 | 44,185 |
| TRACK6 (144) | 579 | 1,507 | 7,141 | 13,748 | 33 | 45,432 | 33,708 |
| OBSTACLE1 (157) | 194 | 1,080 | 2,298 | 3,519 | 111 | 15,031 | 11,374 |

The battle and stunt arenas (145-156) have no road segments and no movers.

`tools/xtrack/n64road.py` parses any road file.

### Road segments

A segment is 0x84 bytes, 33 floats. Road segment i is followed by segment i + 1, and the last one
by segment 0.

| offset | field | role |
|---|---|---|
| 0x00 | origin[3] | segment origin |
| 0x0C | frame[9] | 3x3 frame. Local coordinates `L = M * (p - origin)`: L0 lateral, L1 height, L2 along the road |
| 0x30 | ve[3] | lateral axis. Road position = `origin + ve * (u - 1/2) * width` |
| 0x3C | vl[3] | left edge normal |
| 0x48 | vr[3] | right edge normal |
| 0x54 | width | road width used with u |
| 0x58 | w | `len = L0 * (m1 - m0) + w` |
| 0x5C | m0 | `t = (L2 - L0 * m0) / len` |
| 0x60 | m1 | also the segment length used by the tube routine |
| 0x64, 0x68 | wl, ml | `u = 1/2 +- 1/2 * L0 / (wl or wr + L2 * (ml or mr))` |
| 0x6C, 0x70 | wr, mr | |
| 0x74, 0x78 | m0l, m0r | crown (cubic loft) coefficients, interpolated by u |
| 0x7C, 0x80 | m1l, m1r | not read by the game (0 on TRACK1) |

`fPathInterp` (0x800ACC18, `game/track/fPathInterp.c`) evaluates a point on the smooth road: it
interpolates the edge normals by u across the road and then by t along it, takes the cross product
with ve for the up vector, and adds the crown term. `trk_seg_local` (0x800ACB74) and `trk_lerp3`
(0x800ACBC4) are its helpers.

### Quadtree

A quadtree node is 0x14 bytes:

| offset | meaning |
|---|---|
| +0 | s16 parent, -1 at the root |
| +2 | u8 0 |
| +3 | u8: bits 0-3 say which children exist; bits 4-7 are bit 16 of the matching poly-list offset |
| +4, +6 | s16 x min, x max |
| +8, +A | s16 z min, z max |
| +C | u16 child[4], or, for a leaf quadrant, the low 16 bits of a poly-list offset |

A node splits at `mid = (a + b) >> 1` (+1 when negative). Quadrant q has bit 0 set for `x >= mid`
and bit 1 set for `z < mid`. A child's bounds are exactly its parent's quadrant. A child index of 0
under a set bit means "no node". Upper bounds are exclusive.

Poly-list offsets are 17 bits. Offset 0 means "no ground"; lists start at offset 1. A leaf list holds
the polys whose x/z footprint touches the quadrant. Splitting stops at 10 polys per leaf for
quadrants of 37 ft and larger, at 20 below that, and at about 4-5 ft regardless.

A poly list is a u8 count followed by big-endian u16 entries `(run << 13) | index`: a run of up to
eight consecutive poly indices per entry.

### Polys and vertices

A poly is 0x18 bytes:

| offset | meaning |
|---|---|
| +0x00 | u16 flags |
| +0x02 | u16 attributes: low nibble = vertex count (up to 15) |
| +0x04 | s16 frame[9], scale 2^-14 (1.0 = 0x4000) |
| +0x16 | u16 offset into the vertex-index lists |

Flag bits:

| bits | meaning |
|---|---|
| 0x000F | surface type: 0 paved, 1 dirt, 5 wall. Types 5, 6 and 15 are ignored by the wheel query; types 3, 4 and 7 are special surfaces |
| 0x00F0 | visual and sound class, copied to car+0x61C |
| 0x0F00 | bank or slope code, copied to car+0x624, negated when 0x8000 is set |
| 0x1000 | smooth road: the height comes from the road segment |
| 0x2000 | tube (half-pipe) surface |
| 0x4000 | visited mark, set and cleared while testing |
| 0x8000 | sign of the bank code |

Attribute bits above the vertex count: `attr & 0x30` disables skid marks and stores the poly at
car+0x648; `attr & 0x7FF` is copied to car+0x62C. On TRACK1, 78% of polys have 0 there.

A vertex is 8 bytes: s16 x, y, z and a u16 holding three 5-bit fractions in 1/32 ft. Vertex 0 of a
poly is a world position. The other vertices are offsets from vertex 0 in the poly's own frame
(their local y is 0).

A vertex-index list gives a big-endian u16 start index, then optional run bytes `0xE0 | r` that extend
the run, and finally a u16 road segment index. The segment index is read only for smooth (0x1000)
and tube (0x2000) polys. The last poly's trailing u16 can lie past `count[5]`, in the first bytes of
the poly lists.

### Movers

Each 0x20-byte mover record ties one poly and one vertex to a moving object:

| offset | meaning |
|---|---|
| +0x00 | u16 tag |
| +0x02 | u16 poly index |
| +0x04 | s16 rest rotation[9] |
| +0x16 | u16 vertex index |
| +0x18 | s16 rest position[3] |
| +0x1E | u16 fraction |

`movcoll_rotate` (0x800BF838, `game/physics/movcoll_rotate.c`) rotates them by an object's matrices
and writes the poly frame and the vertex. `movcoll_translate` (0x800C0294) moves them.
`movcoll_disable_tag` (0x800B2CB4) sets the flags of every poly with a given tag to 15, which makes
the wheel query ignore it. `movcoll_body_set` (0x800AB750) is the moving collision body of an
animated object. TRACK1 has 27 movers; tag 11 is near (2924, 633, 921).

## The wheel ground query

Every physics step, phase A of the car physics (`road`, 0x800CF06C, `game/physics/pa_phase_a.c`)
calls the ground query once per wheel with the wheel's contact point (car+0x244, one per wheel). The query is
`phys_wheel_force` (0x800C6AA0, `game/physics/pa_wheel_force.c`; the track part is in
`game/track/track_collision.c`). It returns the height of the point above the ground, which feeds the
suspension.

1. Truncate x and z to integers.
2. Find the quadtree leaf: start from the leaf cached for this wheel (car+0x3A0, one per wheel), climb parents
   until the point is inside, then descend (`handbrake_apply` 0x800ACA9C, which is the cell finder in
   `game/track/coll_quad_find.c`, and `trk_grid_descend` 0x800AC9BC).
3. Read the leaf quadrant's poly-list offset and decode the list (`trk_polylist_decode`, 0x800ADCE0).
   The poly this wheel hit last time (car+0x5A0, one per wheel) is moved to the front.
4. For each poly whose type is not 5, 6 or 15, run `trk_poly_test` (0x800C3AD0): decode its vertex
   list (`trk_vidx_decode`, 0x800AD5D0) and frame (`trk_poly_mat`, 0x800AD650), transform the point
   into the poly frame (`mat3_mul_vec3`, 0x800A61B0), reject it when the local height is -5 ft or
   less or not below the best so far, then test the edges in the poly plane. Edges count as touched
   within 0.1 ft (`trk_edge_near`, 0x800AD4C8).
5. Keep the lowest height in (-5, best).
6. For a tube poly (0x2000) recompute with `trk_road_tube` (0x800AD128, with `trk_rot12` and
   `trk_rot01`); for a smooth poly (0x1000) recompute with `fPathInterp` and the segment from the
   vertex list.
7. Write the surface type (`flags & 0xF`), car+0x61C, car+0x624 and car+0x62C for the wheel, car+0x648,
   and the 9-float ground frame at car+0x310, one per wheel.

The suspension input is `car+0x5CC = car+0x5DC(previous) - height`, and car+0x5EC is its negation.

Smooth polys are why the ground under a wheel is curved even though the collision polys are flat:
the frame is rebuilt from the segment spline and the crown term is added.

On a special surface (types 3, 4 and 7) with a height below 0.25 ft, the query also calls
`battle_hit_event` (0x803914B4, in overlay B), `car_respawn_start` (0x800C54F0) and `snd_play`
(0x80092360).

TRACK1 has 72 tube polys (flags 0x2F00) around x 2500-2700, z 1350-1750.

The separate car-against-track pre-pass `wheel_pre_pass` (0x800C6404,
`game/physics/pa_wheel_pre_pass.c`) uses the same quadtree, poly lists and `trk_poly_test` for body
and wall contacts. See `car-physics.md`.

## Animated set pieces

Moving scenery (trains, gondolas, elevators, trap doors, flags, the obstacle-course mace and so on)
is driven by paths stored in the level geometry, not by the placement table.

### PTHD and PATH

The PTHD chunk holds one 0x24-byte record per animated path:

| offset | meaning |
|---|---|
| +0x00 | char name[16] |
| +0x10 | u32 flags (below); some bits are also runtime state |
| +0x14 | s16 number of path keys |
| +0x16 | s16 sound id |
| +0x18 | IMAG pointer, or for a TRIGGER record the linked PTHD record |
| +0x1C | pointer to the first PATH key |
| +0x20 | runtime animation record pointer, or an object id, or -1 |

| flag | meaning |
|---|---|
| 0x00000001 | ping-pong: reverse at the last key |
| 0x00000002 | loop: wrap from the last key to key 0 |
| 0x00000020 | positional sound while moving |
| 0x00000040 | trigger state machine (trap doors, glass wall, toilet) |
| 0x00000080 | second ping-pong / stop-at-end variant |
| 0x00000100 | runtime: path finished |
| 0x00004000 | stop at start |
| 0x00008000 | no texture animation writes |

A PATH key is 0x44 bytes:

| offset | meaning |
|---|---|
| +0x00 | float position[3] (ft) |
| +0x0C | float unit vector to the next key[3] |
| +0x18 | float per-axis scale[3] |
| +0x24 | float orientation quaternion (x, y, z, w) |
| +0x34 | float segment length (ft) |
| +0x38 | float segment time (s); `time = len / speed`, or a dwell time when len is 0 |
| +0x3C | float speed at this key (ft/s) |
| +0x40 | u32 key flags |

| key flag | meaning |
|---|---|
| 0x00000002 | hold position at this key |
| 0x00000004 | with 0x10: skip orientation |
| 0x00000008 | constant speed (otherwise accelerate) |
| 0x00000010 | skip scale |
| 0x00000020 | use this key's quaternion, no interpolation |
| 0x00000040 | stop when this key is reached |
| 0x10000000 | constant speed (dwell keys) |

The loader sets bit 0x1000 in key 0's flags of each path. Example speeds: the TRACK1 train covers
1,288 ft at 117.33 ft/s (80 mph) in 10.98 s; the elevator moves at 29.33 ft/s (20 mph).

TRACK1 has 28 PTHD records: TRAPDOOR2, F1FLAG, F2FLAG, BKWBARIER, two TROLLEY, two GONDOLA2, three
TRAINORG, four ELEVATOR1, two GONDOLA1, GLASSWALL, TOILET, two TRAPDOORT1 and six TRIGGER. Its PATH
chunk has 80 keys. TRACK4 has TROLLEYNT, SPOTLIGHT1/2 and ELEVATOR1 among others. Other levels
include ROTOR, WINDROTOR, T3TEETER, SHARK, BARGE, MINITRAIN, WINDMILL3, BOULDER and PISTON.

### Runtime objects

At race start each path gets a drawn object and a runtime record:

| structure | size | contents |
|---|---|---|
| DynObj | 0x70 | the drawn object: 3x3 matrix at +0x14, position at +0x38, object id at +0x08, animation record at +0x6C. TRACK1 has 21, at 0x8014DFA0 |
| animation record | 0x48 | PTHD pointer, time t (+0x04), key index (+0x0C), direction flags (+0x0E), speed (+0x10), previous position (+0x18), matrix (+0x24). Allocated on the heap |
| object task | 0x18 stride | DynObj pointer at +0x0C, timer at +0x10; table at 0x80138880 |

`game/objects/objects.h` holds these layouts.

Each frame, `anim_object_update` (0x800C0AC0, `game/frontend/fe10_attract.c`) runs once per object
task:

- it returns early unless the game state words 0x801174B4 / 0x801170FC allow it;
- it runs the trigger state machine for flag 0x40 paths;
- it advances t by the frame time and steps through segments: forward, reverse, ping-pong, loop,
  stop keys;
- it moves the object with `att_pos` (0x800C04CC): distance along the segment is `len * tt / T` for
  constant-speed keys, otherwise `v0 * tt + tt^2 * (v1 - v0) / 2T`. The offset is truncated to 1/32 ft
  per axis. It writes the previous position, the new position and `speed = |delta| / dt`;
- it orients the object with `att_rot` (0x800C00E0): a slerp from this key's quaternion to the next
  (`quat_slerp` 0x800BFD8C, `quat_to_mat3` 0x800BFBE8). The slerp multiplies the dot product by
  0.999 before comparing it with its 0.98 cut-off;
- it interpolates the per-row scale;
- for objects whose model has a texture animation it steps the frames (the start flag F1FLAG uses
  model 0x16D: 20 frames, 0.0425 s each) and returns early until that timer fires;
- it updates the moving collision body and the positional sound (radii 150 ft and 450 ft).

`anim_path_reset` (0x800C085C, `game/objects/anim_path_reset.c`) teleports an object back to a key,
for example GONDOLA1 returning to its start at the end of its path.

## Texture animation

Water, flames, warning lights and barrier lights animate by rewriting texture display lists, driven
by two per-track tables. This is described in `display-lists-and-textures.md`.

## Relationship to the arcade tracks

The N64 TRACK1 is a reworked version of the arcade (Rush 2049 SE/TE) TRACK1, not a direct
conversion. The road segments are the arcade's PATH records with their trailing integer fields
removed; the 33 floats keep the arcade order and `fPathInterp` is the arcade's routine of the same
name, term for term. Polys are the arcade's surfaces and vertices; the quadtree is the arcade's
surface tree with feet instead of 1/40-ft units.

The frame change between the arcade road data and N64 world space has no translation:

```
N64 world = T * arcade,   T = [[0,1,0],[0,0,-1],[1,0,0]]
            (arcade: x north, y east, z down; N64: x east, y up, z north)
N64 segment frame = T * fuvs^T * T^T      N64 poly frame = T * uvs^T * T^T
```

The arcade stores both frames transposed relative to the N64. Arcade vertex k is
`v0 + uvs * v_k`.

Measured differences on TRACK1:

| | N64 | arcade |
|---|---|---|
| road segments | 594 | 841 PATH records |
| polys | 4,377 | 6,227 surfaces |

- Segments 0-49 (the tube section) exist only on the N64.
- The arcade PATH runs 470-528, 531-556, 561-568, 431-469 and 589-754 appear in reverse order (N64
  segments 325-456 and 519-593), with their fields recomputed for the new direction.
- 500 of the 594 N64 segment origins equal an arcade origin within 0.01 ft. 44% of N64 poly vertices
  lie within 1/32 ft of an arcade vertex, 73% within 0.1 ft.
- Where both have the same segment pair, the N64 width and the w/m terms are halved, and the normals
  and crown terms are taken at the arcade's 1/4 and 3/4 points across the road. With the halved
  width u runs from -1/2 to 3/2 instead of 0 to 1, so the road shape is the same.
- Wall flags 0x55 become 0x05 and water flags 0x2_ become 0x22. The arcade boost mask (flag bits
  8-11) is a bank code on the N64.
- The arcade keeps moving collision in separate road blocks (BARGE, PORTCULLIS and so on); the N64
  uses the mover table.

See `arcade-and-dreamcast-editions.md`.

## Not known

- Which index each optional geometry block on TRACK1 and TRACK6 uses, and so in which configuration
  the trolley wires and road-edge markers appear.
- What the special-surface types 3, 4 and 7 stand for on each track.
- The meaning of the poly attribute bits copied to car+0x62C beyond the skid-mark bits.
- The code that creates the DynObj, animation record and object task for each PTHD record at race
  start.
