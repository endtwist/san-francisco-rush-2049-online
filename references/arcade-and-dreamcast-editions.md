# Arcade and Dreamcast editions

San Francisco Rush 2049 also came out in the arcade (the original release, the Special Edition and
the Tournament Edition) and on the Dreamcast. This file describes how their data relates to the N64
cartridge: the file formats, which tracks and arenas map to N64 levels, and the content that exists
only on those editions. Cut and hidden N64 content is in hidden-and-cut-content.md; the arcade
Tournament Edition's network play is in online-play.md.

## Dreamcast

### Builds

| build | disc | executable `1ST_READ.BIN` | IP.BIN date / version | build stamp in the executable |
|---|---|---|---|---|
| Feb | "RUSH_2049 - feb 2000" | 591,856 B | 20000218 V1.000 (region JUE) | 02-17-00 14:53:25 |
| Apr | Apr 10 2000 prototype | 858,148 B | 20000403 V0.800 | 04-10-00 08:49:47 |
| Retailer Demo | product 9707ND V1.000, "SAN FRANCISCO RUSH 2049 RETAILER DEMO VERSION" | `RUSH/1ST_READ.BIN` | 2000-06-30 | |
| Aug 1 | Aug 1 2000 prototype | 1,123,492 B | 20000630 V0.900 | 08-01-00 16:47:53 |
| Aug 7 | v1.000, 2000-08-07, PAL | 1,131,300 B | 20000807 V1.000 | 08-07-00 16:26:20 |

The executable loads at 0x8C010000. The Retailer Demo boots through Sega's GINSU kiosk loader into
`RUSH/` and carries a subset: TRACK1-6, DM1, STUNT3 and the 13 cars. Its level table already has the
final 19 levels.

### Level tables

The Feb and Apr executables have two 21-entry pointer tables, one of display names and one of resource
ids: TRACK1-6, DM1-DM10, STUNT1-4, OBSTACLE1. DM9 and DM10 are entries 14 and 15 with the placeholder
names "DM 9" and "DM 10".

| build | name table | resource-id table |
|---|---|---|
| Feb | 0x8C084B48 | 0x8C084B9C |
| Apr | 0x8C092B70 | 0x8C092BC4 |

From the Retailer Demo on there are 19 entries, the same levels as the N64 (TRACK1-6, DM1-DM8,
STUNT1-4, OBSTACLE1), and the battle arenas have their final names (STADIUM, MELEE, TUNDRA, ...,
GAUNTLET). DM9 and DM10 were therefore cut between 10 Apr and 30 Jun 2000.

### Arena files on the discs

| build | arenas | files per arena | compression |
|---|---|---|---|
| Feb | DM1-DM10 | 5 (`DMn`, `DMnPATH`, `DMnPATHBACK`, `DMnROAD`, `DMnWORLDS`) | raw `.ROM` |
| Apr | DM1-DM10 | 5 | raw `.ROM` |
| Aug 1 | DM1-DM8 | 4 (no PATHBACK) | `.LZS` |
| Aug 7 dump | DM1 only (the dump is trimmed to 125 files) | 4 | `.LZS` |

The Aug 7 dump's file system is trimmed, but its executable still names the full set (every track,
the paint jobs, the songs, the browser), so a file missing from that dump says nothing about the retail
game.

Observations across builds:

- DM9PATH, DM9PATHBACK and DM10PATHBACK are identical in Feb and Apr, and so is DM10WORLDS. DM10ROAD
  differs by 4 bytes.
- One 2,748-byte PATHBACK file is shared by DM1, 6, 7, 8, 9 and 10 in both builds. It is a
  placeholder; the N64 has no backward routes for arenas.
- Feb DM9 is not the later DM9. Feb `DM9.ROM` and `DM9WORLDS.ROM` are big-endian N64-format files
  (an IMAG / TXLD / OBHD / PLHD / TXHD / OBJS container with F3DEX2 lists) holding DM1L1 and SKYSKY,
  and the WORLDS level name is "DM1". Feb DM9ROAD is little-endian with DM1's bounds and 412 polygons.
  In February DM9 was an N64-tools build of DM1 used as a stand-in.

### File formats

The Dreamcast level files are close relatives of the N64 resources.

| Dreamcast file | N64 resource | relation |
|---|---|---|
| `DMn.ROM` / `.LZS` | geometry, id 0x65 + level | the same OBJS container family, little-endian, with PowerVR textures and strip streams instead of TXLD and F3DEX2 |
| `DMnWORLDS` | placement, 0x78 + level | the N64 placement format, little-endian; Feb and Apr use an older two-section variant |
| `DMnROAD` | road / collision, 0x8B + level | the N64 collision format, little-endian |
| `DMnPATH` | route, 0x9E + level | byte-identical to the N64 route resource, big-endian on the Dreamcast as well |
| `.LZS` | | the N64 ROM's own LZSS |

#### .LZS

The Aug builds compress files with the same LZSS as the N64 ROM's method 1 (the decoder at
0x80004AFC):

- a flag byte, read least significant bit first; a 1 bit is a literal byte;
- otherwise two bytes `b0 b1`: distance `((b0 & 0xF0) << 4) | b1`, counted back from the end of the
  output, and length `(b0 & 0x0F) + 2`;
- `00 00` ends the stream; there is no size header.

ROAD and PATH files decode to exactly the N64 sizes where the content is unchanged.

#### DMn.ROM: the OBJS container, Dreamcast variant

Header `u32 dir_offset, u32 n`; the directory is `n` entries of `{tag, u32 offset, u32 count}` with
the four-character tags stored byte-reversed. Sections: IMAG at +8 (the texel pool), OBHD (0x48-byte
object headers), PLHD (always empty), TXHD (0x30-byte texture headers), OBJS (strip streams). There is
no TXLD, and everything is little-endian.

OBHD, 0x48 bytes, the same LOD layout as the N64 object header:

| offset | field |
|---|---|
| +0x00 | name[16] |
| +0x10 | f32 radius |
| +0x14 | u32 0x00010000 |
| +0x18 | 0 |
| +0x1C | LOD records of 16 bytes: f32 switch distance, u32 stream offset, two u32 (two slots; arenas use only LOD 0) |

TXHD, 0x30 bytes:

| offset | field |
|---|---|
| +0x00 | name[16] |
| +0x10 | u16 width, u16 height |
| +0x14 | u16 format: the high byte is the pixel format, 0x0102 RGB565 (opaque), 0x0002 ARGB4444 (cut-outs), 0x0202 ARGB1555 (cut-outs) |
| +0x16 | s16 palette, always -1 |
| +0x18 | u32 byte offset into IMAG |
| +0x1C | u32 flags A: bit 0x04000000 = mip-mapped |
| +0x20 | u32 flags B: bit 0x2000 = VQ compressed, bit 0x4000 = twiddled (clear: scan order) |
| +0x24 | 12 zero bytes |

Texel data:

- VQ textures start with a 2,048-byte codebook of 256 twiddled 2 x 2 blocks of 16-bit pixels, followed by a
  twiddled index map; the index map is twiddled whether or not flags B has 0x4000. Other textures are 16-bit
  pixels, twiddled when flags B has 0x4000 and in scan order (row by row, the stride is the width) when it
  does not; VQ and mip-mapped textures are twiddled whatever that bit says. On the Aug 2000 discs the scan-order
  textures are front-end and HUD art (INTERFACE.LZS BK1, HISCORE.LZS, SELCOM.LZS, SELCIRC.LZS, HUDCOM.LZS
  MAP_LG); the Feb and Apr 2000 prototypes also store level textures that way (STUNT2.ROM, STUNT4.ROM,
  OBSTACLE1.ROM), and scan-order widths need not be powers of two (PATHEDIT.ROM HINTS, 104 x 61).
- ARGB1555 (0x0202) holds the cut-outs with hard edges: track foliage (T1_TREE1, TREE_WALL2B, TREE_WALL3B,
  BUSHTILE), lattices and fences (SCOTLATTICE, FENCEA, GGRAIL6), and the front-end arrows and bars. Read
  as ARGB4444 their colours are noise while the outline (the alpha) still looks right.
- Twiddling interleaves the coordinate bits (y0 x0 y1 x1 ...) over min(width, height) squares.
- Mip-mapped textures store the smallest level first; the top level is the last w*h/4 bytes (VQ) or
  the last 2*w*h bytes before the next texture. The sizes add up exactly: a 512 x 512 VQ texture with
  mips takes 2048 + 87,381 + 1 bytes.
- Other flag bits (A: 0x20000, 0x30000, 0x140000, 0x880000, 0x900000, 0x8001, 0x40; B: 0x8, 0x20000, 0x40000) do not
  change the texel layout and are not decoded: every texture of the v1.000 disc and of the prototype discs'
  level files decodes to its picture without them (tools/dc/test_pvrtex.py).

The OBJS strip stream (one per OBHD LOD) is a sequence of 32-bit little-endian words with flags in the
top byte:

- a header `u16 texture (0xFFFF = untextured), u8 0, u8 0xA0` followed by a mode word (always 0 in the
  arenas) starts a texture group;
- `flags == 0xE0` followed by one word ends the object;
- a vertex is `u8 colour_slot, u8 uv_slot, u8 pos_slot, u8 flags`, followed by the fields whose flag
  bit is clear, in this order:

| bit clear | field read | stored in |
|---|---|---|
| 0x10 | f32 x, y, z | `pos[pos_slot]` |
| 0x08 | f32 u, v | `uv[uv_slot]` |
| 0x04 | u32 colour (PowerVR ARGB, bytes B G R A) | `colour[colour_slot]` |

  A set bit takes the value from the slot instead, so vertices are shared through three 256-entry
  caches. Bit 0x20 ends a triangle strip; strips alternate winding. Some U values carry an exporter
  offset of about 5.24e6 that is removed per triangle.

In all 30 little-endian arena containers of the Feb, Apr and Aug builds the streams end exactly at the
end of the OBJS section (1,348 strip headers, all 0xA0 with mode 0).

#### WORLDS: placement

The same container as the N64 placement resource. The N64 file is big-endian with the sections WHDR,
WOBJ, GTLD and GDAT, 104-byte records and the header `(dir, 4, 1, 0x20)`. The Aug Dreamcast files are a
little-endian copy. Feb and Apr use an older variant: header `(dir, 2, 1, 0x20)`, only WHDR and WOBJ,
100-byte records.

| offset | field |
|---|---|
| +0 | name[16] |
| +16 | f32 rotation[9] |
| +52 | f32 position[3] |
| +64 | u32 0x40 |
| +68 | s16 next, s16 first_child (a scene tree: a world piece lists its pickups as children) |
| +72 | one more u32, Aug and N64 only |
| then | f32 bbox[6] for world pieces, or the pickup constants (-1, 0, -1, 1, 4, 1) |

GTLD and GDAT are a spatial index over the objects: GDAT cells hold float x / z bounds and child
indices, GTLD lists object indices.

#### ROAD: collision

The N64 road / collision resource stored little-endian:

| part | size | content |
|---|---|---|
| header | 16 B | `u16 0, n_nodes, n_polys, n_verts, n_segs (0 in every arena), vidx_bytes; u32 polylist_bytes` |
| grid nodes | 20 B each | s16, u8, u8, 4 x s16 bounds, 4 x u16 children |
| polygons | 24 B each | u16 flags, u16 attr (vertex count in the low nibble), s16 frame[9] scaled by 2^-14, u16 offset into the vertex-index lists |
| vertices | 8 B each | s16 x, y, z plus 5:5:5 fractions |
| vertex-index lists | byte stream | endian-neutral |
| polygon lists | byte stream | endian-neutral |

Swapping the u16 / u32 fields and leaving the byte streams alone turns the Aug DM1, DM3 and DM4 ROAD
files into byte-exact copies of the N64 resources 145, 147 and 148. The other arenas differ in content
but have the same layout. Vertex 0 of a polygon is in world space and the others are in the polygon's
plane frame (the decode the N64's own vertex-index code uses). The N64 format itself is in
tracks-and-roads.md.

#### PATH and PATHBACK: the drone route

Stored big-endian on the Dreamcast too. The Aug `DMnPATH.LZS` files decode byte-identical to the N64
route resources 156-163 for all eight arenas. The known part of the layout: `u16 k` at +0, `u16
n_nodes` at +8, then `n_nodes` records of 0x50 bytes (f32 position[3], f32 heading as (x, 0, z, 0),
u32 0x271, u16 links), then tables of about k u16 / s16 entries that are not decoded.

Every arena in every build has exactly four nodes, each on a drivable (type 0) collision polygon. They
are the four player start positions and headings; arenas have no separate spawn table.

### DM9 and DM10

Both arenas are complete enough to load and drive in the Feb and Apr builds, but neither is finished.

| | DM9 (Apr) | DM10 (Apr; Feb has the same geometry) |
|---|---|---|
| geometry | one object DM9L1, 433 triangles, at (-640, 256, -128): the same placement and bounding box as DM1L1 | one object DM10L2, 448 triangles, a 1000 x 1000 ft field, y 0-90, at (0, 48, 0) |
| relation to DM1 | 98.4 % of its triangles are in the Apr DM1 mesh; 103 of its 115 collision polygons equal Feb DM1's. It is the DM1 stadium bowl with the centre island removed | none |
| textures | 8 (the AL_ stadium set, ASPHALT, BR_CONC_3A), RGB565, mostly VQ | 2: LANDTEX_03 (stock track grass, 512 x 512 VQ with mips in Apr, 128 x 128 plain VQ in Feb) and RK_BLKS_01 |
| sky | none (DM1 has a SKYSKY object) | none |
| collision | 115 polygons: 65 drivable, 23 wall, 27 type 7 (bleachers) | 253 polygons: 113 drivable, 140 wall, covering the field |
| start positions | 4, the same as DM1's | 4, one per corner at (+-350, 30, +-345) |
| pickups | 18 in two rows on the floor: GATT, CANN, INVS, MINE, MORT, ROCK, MISS, DAMG, AUTO, GREN, HEAL, SHLD, SONC, SHOC, RAM, AMMO, JAM, SPED | none; the WORLDS file is 156 bytes (header, the ground object, a two-entry directory) |
| menu | "DM 9"; icon `TRK_D9G1` referenced but missing from `SELTRK.ROM` | "DM 10"; `TRK_D10G1` missing likewise |

DM9 looks like a weapons test map: one of every pickup type of the time. Ten of its types (INVS, MORT,
DAMG, AUTO, HEAL, SHLD, SHOC, AMMO, JAM, SPED) are not in the shipped game. The pickup name lists per
build:

| build | pickup types |
|---|---|
| Feb | 10 WEPICON types |
| Apr | 18: the Feb set plus AMMO, AUTO, SPED, DAMG, JAM, RAM, SHOC, SONC |
| Aug | the shipped set: CANN, GATT, GREN, MINE, MISS, RAM, ROCK, SONC, POWUP (plus the HEAL, INVS, SHLD and QUES icons) |

The Apr `SELTRK.ROM` has the select icons D1-D8 and S1-S5. `TRK_S5G1`, the outline of a fifth stunt
arena, is in `SELTRK.ROM` in every build from April on, with no STUNT5 data anywhere.

The Aug DC DM1 is the same arena as the N64 battle arena 1: same layout, texture orientation and
vertex colours, with 96.4 % of the Dreamcast triangle centroids within 1 ft of an N64 centroid (median
0.02 ft). The Dreamcast adds a roof dome object DM1L17. The Apr DM1 is visibly an earlier revision with
grey and white walls instead of brown.

### What else differs from the N64

Findings from the file lists and the printable strings of the four main builds. "Prototype" means
present only in Feb and / or Apr.

| finding | builds |
|---|---|
| San Francisco Rush 2 text table: "NO RUSH 2 NOTE", "PLEASE TURN OFF THE N64", Controller Pak and Rumble Pak messages, "Licensed by Nintendo" | prototype |
| Rush-2-style cheats: INSIDE-OUT CAR, KILLER RATS, LEVITATION, NEW YORK CABS, DO THE DEW, BURNING WRECK (with / without smoke), GAME TIMER, DAMAGE, STUNTS / STUNT TRACK | prototype |
| car tuning screen: MODEL, TORQUE, SUSPENSION, DURABILITY, WING SIZE, COLOR 1-3, engines 440 V8, TURBO V6 / V8, HP 4 CYC, V10, FORMULA; LOOSE / TIGHT, HALF / FULL DRIFT, SLICKS, OFFRD | prototype |
| car body classes: PICKUP, COMPACT, MUSCLE, MOBSTER, SEDAN, BANDIT, COUPE, EXOTIC, SPORTSTER | prototype |
| stunt names: ROLL LEFT / RIGHT, MULTI AXIS, DANCE, 2 WHEELS SIDE / BACK / FRONT, STUNT FLOW | prototype |
| battle set-up: NUMBER OF PLAYERS, POINTS TO WIN, MINUTES TO BATTLE, NOBODY WINS! | prototype |
| Mountain Dew sponsorship: DOTHEDEW world objects, a "MOUNTAIN DEW LOGO" and Pepsi-Cola trademark lines | prototype |
| ghost mode named TIME TRIAL (Feb); Apr adds PRACTICE; GHOST RACE from Aug | |
| placeholder and debug text, about 200 messages: "STATS GO HERE", "NOT YET FUNCTIONAL", "THERE IS NOTHING TO SEE HERE." / "MOVE ALONG...", allocator logs, "AHH...TARGETPATHS INDEX IS MESSED UP!!!", asserts; test objects TESTRAMP and TESTWALL; in-executable staff credits | prototype |
| `PATHEDIT.ROM`, an OBJS texture container with MARKERS, MARKERS2, MARKERBG, HINTS, TRACKMAP, TRACKMAPBG8, SPEED; no executable string names it | Feb (96 KB), Apr (185 KB), Retailer Demo |
| the menu entries DEBUG and PATH EDITOR (Feb), WEB SITE (from Apr), EXIT GAME (from Aug), in the same order as the N64 menu text | all |
| a Planetweb browser (`PWBROWSER/`) with modem dial-up (`modem`, `dialloop_l`, `sg_dpldr.bin`), a Rush 2049 home URL in `PW.INI`, and the GINSU app-switch loader (`GINXFER.BIN`) | from Apr; retail |
| browser development leftovers in `PWBROWSER/TEMPLATES/` (a per-track VIEWRACES page, Photoshop sources, a saved web page and an internal contact page) | Aug 1 |
| partial Japanese text `TEXTJ` (38-51 entries in a 0xFF-escaped glyph encoding, the rest English); the executables name only text d / e / f / g / i / s | all, never used |
| cheats DEMOLITION BATTLE and RANDOM WEAPONS (OFF / AT START / ALWAYS); the rest of the cheat list matches the N64 | retail |
| options PAINT JOB, F TIRE / R TIRE, REARVIEW, INITIAL SETTINGS, MPH / KPH; pre-race lines FASTEN YOUR SEATBELT, PREPARE FOR BATTLE, GOOD LUCK | retail |
| VMU saves "RUSH 2049 PLAYER DATA" and "GHOST SAVED AS %s ON VMU %s"; the PAL build says VM and VIBRATION PACK, the US build VMU and JUMP PACK; Feb and Apr still show the N64 Controller Pak text | from Aug |
| 156 paint-job files `CAR#PJ#` (13 cars x 12) | from Aug |
| sound banks `UNUSED1.KAT` (1.5 MB) and `UNUSED2.KAT` (486 KB), named next to the real banks | Apr, Aug |
| `MidiDa.drv` named by every executable, on no disc | all |
| a PAL-only DEMO MODE label | Aug 7 |

Text tables: `TEXT{D,E,F,G,I,J,S}` hold a u32 offset table followed by NUL-terminated strings (D Dutch,
E English, F French, G German, I Italian, S Spanish, J partial Japanese). The Aug copies are LZS
compressed.

Music: the retail executable lists 18 streams (Bassy, Flier, Garage, Hidden, High, Morning, Night,
Noon, Robo, Speed, Starsky, Stunted, Sunset, TheRock, Trancey, Vice, Warrior, Wingey). The N64 names 12
songs (Bassy, Garage, Night, Trancey, Seventies, Credits, Title, Retro, Stunted, Flier, Battle1,
Battle2). Feb and Apr used JungleBoogie, OhYeah, RatFinks and RollerCoaster, and Feb has five more
unreferenced `.STR` files (BadStone, CherryTwist, HighRoller, Intermission, ShesMyPusher).

Other file-list changes between builds: the HUD split by mode in Aug (`HUDBATTLE`, `HUDCOM`, `HUDLOGO`,
`HUDMULTI`, `HUDSTUNT`), `TARGETS` split into `TARGETSNOPAK` and `TARGETST1-6`, the Feb prototype fonts
(COMICSANSMS, MONACO18F, DUMMYFONT) replaced in Apr by MENU / HUD / DIGIT fonts, `DEBUGFONT` and
`TESTFONT` from Apr on, per-language `GAMTEXT` files (88 KB each) in Feb and Apr only, and the movies
renamed from `LOGO.SFD` / `INTRO.SFD` to `MIDWAYLOGO.SFD` / `RUSHLOGO.SFD`.

The per-level files map one to one to the N64 levels (TRACK1-6, DM1-8, STUNT1-4, OBSTACLE1). The
Dreamcast-only content is DM9 / DM10, the PATHBACK placeholders, the paint jobs, the browser, the
movies and `TEXTJ`.

## Arcade

### Editions and track slots

The arcade game runs on a MIPS-III board with 3dfx Voodoo graphics from a hard disk with a FSYS game
partition (MBR type 0x8F). Three editions are known: the original 2049, the Special Edition (SE) and
the Tournament Edition (TE). The TE executable is `/CODE/vmunix`, a MIPS ELF with base address
0x80000000.

In the TE executable the message lookup 0x8004ED6C reads the table at 0x801413BC (117 entries per
language); entry 17 is "Track" and entries 18-24 are the track names. 0x8009FEA0 maps a slot t = 0..6
to those names (valid for t < 7, so an eighth slot has no name). Slot t loads the directory
`/TRACKS/TRACK<t+1>`. The slot to minimap table at 0x80145B78 names a minimap texture per slot, and
each directory's `objects.rom` holds a texture of exactly that name:

| slot t | directory | minimap texture | name |
|---|---|---|---|
| 0 | TRACK1 | TRACK1 | Morning |
| 1 | TRACK2 | TRACK3 | Noon |
| 2 | TRACK3 | TRACK2 | Sunset |
| 3 | TRACK4 | ALCATRAZ | The ROCK |
| 4 | TRACK5 | TRACK4 | Night |
| 5 | TRACK6 | TRACK6 | Dawn |
| 6 | TRACK7 | TRACK7 | Dusk |
| 7 | TRACK8 | (named, but the texture is missing) | (no name) |

The N64 tracks are the arcade courses. Arcade TRACK1 is N64 track 1, and arcade TRACK2 and TRACK5 line
up with N64 track 2 and track 4: drone paths and collision vertices land on the N64 meshes with
overlap scores around 0.97 for true pairs, against 0.67-0.72 for wrong ones. Dawn and Dusk exist only in
the SE and TE. In the original 2049 the TRACK6 and TRACK7 slots were placeholders (19 and 17 textures,
`LANDTEX`) and TRACK8 was a 34-byte stub. SE and TE track files are byte-identical for slots 1-8, except
`TRACK7/worlds.rom`.

### Dawn and Dusk

Dawn and Dusk are not new courses. They are arcade builds of the N64 track 5 and track 6 layouts,
redone with arcade art and lighting. Their collision files name the source: Dawn's main road block is
`CONSUMERT6` and Dusk's is `CONSUMERT5` ("consumer" meaning the home versions; note the crossed numbers).

| | Dawn (TE TRACK6) | Dusk (TE TRACK7) | N64 track 5 | N64 track 6 |
|---|---|---|---|---|
| objects, LOD 0 | 678 objects, 18,325 triangles | 1,271 objects, 36,887 triangles | 20,236 triangles | 36,391 triangles (the largest N64 track) |
| textures | 312, 3.84 Mtexel, 5.9 MB | 352, 4.53 Mtexel, 7.2 MB | 213 | 244 |
| collision blocks | JACKRAMP, CONSUMERT6 (5,857 surfaces, 615 path nodes), BARGE, SOUNDPOLY, PORTCULLIS | CONSUMERT5 (16,487 surfaces, 5,386 path nodes), BGBLDBLOCKER, BLOCKER, FAN, FANBLOCKER, VATOR1 | | |
| extra files | progress.rom (82 records), vlut, dobs | progress.rom (111 records), vlut, dobs | | |
| drone path on the N64 mesh | 1.00 on track 5 (runner-up track 3, 0.82) | 0.91 on track 6 (runner-up 0.51) | | |

Dusk has an arcade-only loop and ramp section off the north-west leg and a southern straight that runs
past the end of the N64 track 6 mesh. The art draws on the shared arcade texture library: Dawn shares
240 of its 312 texture names with other slots (169 with TRACK3), Dusk 257 of 352, and the two share
126 with each other. Skies are `TS_BLUSKY*` / `KA_SKY*` (Dawn) and `AL_GRNSKY*` (Dusk). Each has its
own 256 x 256 minimap texture.

### Arcade file formats and their N64 counterparts

The arcade formats are the ones of Rush The Rock (1997), with small changes in 2049.

| arcade file | content | N64 counterpart |
|---|---|---|
| `objects.rom` | geometry: an object list header (104 B), objects (140 B, four LODs), textures (`RomTex`, 80 B), object and texture definitions | geometry resource 0x65 + level (OBJS container, F3DEX2, TXLD) |
| `textures.rom` | Glide texture data, mostly NCC (format 1 YIQ_422, format 9 AYIQ_8422) | TXLD + CI4 / CI8 textures with TLUTs, 4 KB TMEM |
| `roaddat.rom` | collision: one or more concatenated blocks (the track plus moving objects); STHEADER, STREE (36 B), SURF (28 B), SVERT (S32, 40 units per foot), PATH, surface and vertex lists | road resource 0x8B + level |
| `dpath.rom` | AI paths: an MPHEADER (24 B) and MPATH records (24 B: position, speed, hints, base and path links), up to 8 paths of 2,000 points | route resource 0x9E + level |
| `XPATH/xpathN.rwm` | recorded driving lines, 100-byte records with a variable header | route |
| `worlds.rom` | placement: WORLDHDR (offset, name[16]), WOBJ records | placement resource 0x78 + level |
| `progress.rom` | (Dawn, Dusk, DEV/TRACK8 only) a u32 count, records with u16 ids and plane-like float triples; probably forward-progress or wrong-way planes | the N64 derives progress from the road segments |
| `dobs.rom` | a text-like dynamic-object script ("ARROWANIM flipbook 3") | N64 texture-animation and flipbook tables |
| `vlut.rom`, `vl_zpath.rom` | visibility / zone tables (lists of object names) | N64 scenery cull masks |
| checkpoints, laps, times | compiled into the executable (Rush The Rock: `InitCheckPoint`, `Track_Data`); the TE also has a checkpoint editor | N64 per-level tables in game code |

2049 changes against the Rush The Rock layouts:

- `objects.rom` vertices are 28 bytes, not 24: f32 position[3], f32 S, f32 T, s16 PrevPos (0 or -1),
  u8 R, G, B, A (A always 255) and a u16 pad (0xDEAD). Triangles are 8 bytes: three u16 vertex indices
  and a u16 texture index. `ObjAnimIdx` is 0 and `ObjAnimCount` equals the object count, so there is no
  animation table. `LodRad` is a squared distance in square feet.
- S and T follow the Glide 2 convention: the longer texture side spans 0..256, so
  UV = (S / (256 w / max), T / (256 h / max)).
- `RomTex` is 80 bytes. `TexPal[12]` is the NCC table in packed register form. Each `TexBase` is
  followed by exactly its mip chain, largest first. `TexModeSST` bits 6 and 7 clamp S and T.
  `ChromaKey` and `Flags` are 0 throughout.
- NCC decode: Y[16] is four bytes per register in registers 0-3; I[4] and Q[4] are signed 9-bit
  R / G / B values packed at bits 18, 9 and 0 in registers 4-7 and 8-11. For a texel t each channel is
  clamp(Y[t >> 4] + I[(t >> 2) & 3] + Q[t & 3]). AYIQ_8422 adds alpha in the high byte. The TRACK1-7
  minimaps are ARGB_4444.
- `worlds.rom` records are 76 bytes. Name bytes after the NUL are uninitialised memory. All instance
  matrices are identity, the list is flat (`next` = i + 1, `child` = -1) and every object is placed
  exactly once.
- `roaddat.rom` PATH records are 164 bytes (not 188), and the start-position field holds a block-name
  string. In each surface's vertex list only the first vertex is a world position; the others are
  offsets in the surface frame: vertex k = v0 + uvs * v_k, with the surface matrix `uvs` in S16
  (1.0 = 0x4000), whose row 2 is the surface normal.

### Coordinate frames

| frame | axes | handedness |
|---|---|---|
| `roaddat.rom` (physics) | x north, y east, z down; S32 / 40 = feet | right |
| `objects.rom`, `worlds.rom` (graphics) | x east, y up, z north; feet | left, the same as the N64 world |
| relation | road (x, y, z) = world (z, x, -y) | |

XPATH positions are in the graphics frame; `dpath.rom` positions are in the road frame.

### The N64 road resource is a re-encoding of the arcade roaddat

Comparing arcade TRACK1 with N64 track 1 shows that the N64 road resource was produced from the
arcade collision data:

- the N64 road segments are the arcade PATH floats;
- the N64 polygons are the arcade SURF records;
- both use the same quadtree descent rule;
- the N64 smooth-road routine `fPathInterp` 0x800ACC18 is the arcade's `fPathInterp`;
- the frame change is an exact signed permutation with no offset: N64 = T * road with
  T = [[0, 1, 0], [0, 0, -1], [1, 0, 0]], and polygon frames transform as T * U^T * T^T.

A converted arcade TRACK1 gives the same ground height as N64 track 1 within 1/32 ft at 97.5 % of road
points (normals within 1 degree at 97.7 %, the same surface type at 99.1 %). Over all drivable N64
polygons the match is 76.9 % within 1/32 ft. The rest is consumer rework. The largest piece is the
tube section of N64 track 1 (around x 2,500-2,700, z 1,350-1,750; N64 road segments 0-49 have no
arcade PATH counterpart), which the arcade course does not have. The road format is in
tracks-and-roads.md.

### TRACK8 and DEV/TRACK8

The SE and TE hard disks hold two courses no player normally sees.

| | `/TRACKS/TRACK8` | `/TRACKS/DEV/TRACK8` |
|---|---|---|
| course | a San Francisco circuit from an older Rush game | a village and island circuit |
| collision block | `STUNT_TRACK2`: 2,583 surfaces, 9,898 vertices, 220 PATH nodes | `ISLE_MAN`: 4,935 surfaces, 485 PATH nodes |
| objects (one world `TEMP`) | 653 | 820 |
| LOD 0 triangles | 28,351 | 9,583 |
| lower LODs | LOD 1: 345 objects, 5,164 triangles | LOD 1 and 2: 53 objects, 4,161 and 2,532 triangles |
| textures | 200 (150 YIQ_422, 50 AYIQ_8422) | 100 (57 YIQ_422, 41 AYIQ_8422, 2 RGB_565) |
| lap | PATH nodes 14..219, closed: 21,247 ft (4.02 miles) | `XPATH/xpath8.rwm` points 0..796, closing within 15 ft: 25,069 ft (4.75 miles) |
| checkpoints | `CHK_01`..`CHK_06` placed objects | only banner objects: 3 `CKPT`, 1 `START`, 1 `FINISH` |
| drone path | none of its own (`dpath.rom` is the original 2049's TRACK6 placeholder) | `dpath.rom` is a copy of TRACK1's |
| other files | no `progress.rom`, a 2-byte `dobs.rom`, all-zero `vlut.rom` (6 MB) and `vl_zpath.rom` (8 MB), no minimap texture | `progress.rom` 3,216 bytes |

TRACK8 is a looped race circuit on a peninsula, with water to the west, south and east and textured
hills along the northern shore, and a sky box 56,600 ft wide with its lid at 19,520 ft. Nodes 0..13
form a spur that leaves the loop's west side and runs to a large paved pad with a walled rectangle;
the spur's purpose is unknown. Scenery is only along the road. Its six checkpoints lie within a median
of 14 ft of the Rush The Rock source's "track 2" checkpoint list (`InitTrack1CPs`), and the art is San
Francisco themed: Golden Gate (`GG*`), Bay Bridge, Coit Tower, Embarcadero, Presidio, Palace of Fine
Arts, Marina, tunnels, plus in-joke textures (`ASTEVEFACE`, `AXEBLOOD`, `EVILBUNG`, `DEATHSIGN`,
`SWEATSHP`). 186 of its 200 texture names appear in no other slot. Its layout matches no N64 level
(best score 0.65 on track 2, where true pairs score 0.97); `STUNT_TRACK2` does not mean the N64 stunt
arena 2.

DEV/TRACK8 is an island about 3.9 x 1.7 miles, long axis north-north-east, rising to about 1,160 ft.
The lap starts on a seafront promenade of terraced hotels on the south-east coast, climbs over the
hills and comes back. The block name, the outline and the east-coast promenade fit the Isle of Man and
Douglas, but no file names a place. Its textures include `START`, `FINISH`, `CKPT` and `M_` village
art (`M_PUB*`, `M_CHCH*`, `M_CAST01`, `M_STNW*`). Its roaddat PATH is not one ordered polyline, so the
lap comes from `xpath8.rwm`, which lies on the collision road (median height difference 0.2 ft).
`dev_xpath8.rwm` is a shorter recording made on another terrain version, a median 94 ft below the
collision. The two courses share no texture names.

#### Reachability in the TE

- The track loader 0x8002A82C formats `"TRACKS%sTRACK%ld"` with `trackno + 1` (`trackno` is the s16 at
  0x810B1588). `%s` is `"/DEV/"` when the dev-track flag function 0x80028714 is true.
- 0x80028714 returns false in attract mode (`gstate` 0x810B16A4 == 0). Otherwise it returns the
  override byte 0x801697FC if that is >= 0 (it is -1 in `.data` and nothing stores to it directly),
  else bit 11 of `dlevels` (0x810B1610), the debug switch that selects `TRACKS/DEV/` in Rush The Rock
  too.
- The available-track count 0x8009FD5C returns 7 while the "tournament game selected" byte
  0x81151856 is set, 5 when `dlevels & 8`, 8 when the dev flag is on, 3..7 from the player record
  (the "Track 4/5 now available" unlocks), and 3 otherwise.
- The attract cycle (counter 0x801F28D8, wrapping at 7) and the "set track" cases of the command
  dispatcher 0x800156A4 only cover tracks 0..6. Two other writers take a track byte from data whose
  origin is not established (a 0x250-byte record list at 0x801FCCB8, the same size as the TE's
  tournament definitions, and a byte at 0x80F77743).
- The TE operator menu adds "Track 8 (A-H)" (difficulty) and "Track 8 (1-8)" (laps) entries; the
  default lap count for Track 8 is 8, for every other track 3. SE and the original stop at Track 7 and
  Track 6.

So track index 7 is selectable only with debug switch 11 on, and that also switches the loader to
`/TRACKS/DEV/TRACK8`. `/TRACKS/TRACK8` would load only with `trackno` = 7 and the dev flag off.

#### Presence across editions

| file | original 2049 | SE | TE |
|---|---|---|---|
| `TRACKS/TRACK8/roaddat.rom`, `dpath.rom` | 34-byte text stubs (a build stamp) | 338,944 / 384,000 (the dpath equals the original's TRACK6) | same as SE |
| `TRACKS/TRACK8/objects.rom`, `textures.rom`, `worlds.rom` | absent | 1,905,832 / 4,970,952 / 49,652 | same as SE |
| `TRACKS/DEV/TRACK8/*` | roaddat and dpath stubs only | objects 972,384; textures 3,866,456; roaddat 605,264; worlds 62,344; progress 3,216; dpath 384,000 | same as SE |
| `XPATH/xpath8.rwm`, `dev_xpath8.rwm` | absent | 102,400 each | same as SE |

Both courses entered in the SE as unfinished content and were carried unchanged into the TE. The TE's
only additions for them are the operator options and the count-8 branch.

### The Tournament Edition disk

The TE disk adds to the SE: a Linux 2.2.12 kernel (`/CODE/vmlinux`, built Jul 2000, with a RocketModem
driver), a larger game executable (1.65 MB against the SE's 1.33 MB; v0.31, built Apr 2 2001, with an
older Jan 30 2001 build kept beside it), the `/rw/mpn/` working area of the tournament network
(configuration, dial schedule, audits, tournament definitions, scores, LED-sign messages, daily
snapshots), new attract movies, and new art in `/SELECT/textures.rom` (`MTNLOGO`, `MTN128`,
`MTN128GLO`, `TROPHY`, `TROPHY256`, the MTN-badged track-select panels `TRKTE_SEL_01`..`12`) and an
`MTN` logo in `/HISCORE/textures.rom`. The Linux partitions (shared with the SE disk image) hold the
tournament client in `/mpn/bin`. All of this is described in online-play.md.

## Extracted material in this repository

- `assets/dc_cut/`: the DM9 and DM10 arenas (and DM1 from Apr and Aug for comparison) converted to
  meshes, glTF, PNG textures, placements, collision and routes, with previews. Raw files and hashes of
  every build's arena files are in `assets/dc_cut/raw/`.
- `assets/arcade_cut/track8_sf/` and `assets/arcade_cut/dev_track8_isleman/`: both unseen arcade
  courses as glTF 2.0 (feet, axes east / up / south), PNG textures and JSON paths, each with a README.
  The glTF frame relates to the others as (X, Y, Z) = world (x, y, -z) = road (y, -z, -x).
- `tools/dc/`: the GD-ROM file system reader, the LZS, OBJS, PowerVR texture, WORLDS, ROAD and PATH
  decoders and the arena exporter. `tools/arcade/`: the FSYS reader (`fsys.py`), the NCC texture decoder
  (`ncc.py`), the objects / worlds / roaddat parsers and glTF writer (`export_gltf.py`) and the course
  ripper (`rip_track8.py`).

All of this is extra, non-original content and is not part of the N64 game's resources.

## Addition of this project: the xtrack prototype

`tools/xtrack/` converts an arcade roaddat into an N64 road resource (`road_convert.py`) and a course
into a GLB (`proto_glb.py`). The Mac app has a development-only switch, `RUSH_XTRACK=sf`: when TRACK 1
is loaded, its road resource is replaced by the converted TRACK8 road, the AI is off, and the renderer
draws the TRACK8 glTF instead of track 1's world. It is not part of the original game and is off unless
the variable is set.

## Not known

- The TXHD flag bits beyond VQ, mip-mapping and pixel format (probably filter, clamp or flip).
- The PATH tables after the four start nodes, and the GTLD / GDAT fields beyond the cell bounds.
- Whether the Feb / Apr menus let a player select DM9 and DM10, or the WEB SITE, DEBUG and PATH EDITOR
  entries (needs SH-4 disassembly).
- `UNUSED1.KAT`, `UNUSED2.KAT`, `2_DP.BIN`, `MAIGO.BIN` and `0GDTEX.PVR` beyond whether a string names
  them.
- The arcade `progress.rom`, `dobs.rom`, `vlut.rom` and `vl_zpath.rom` formats in detail, the
  non-position XPATH fields, and where the 2049 executable keeps its checkpoint and lap tables.
- Whether the two unidentified TE data sources can ever hold track 7.
- Whether the "Advanced" difficulty label of Dawn and Dusk comes from a per-slot table.
