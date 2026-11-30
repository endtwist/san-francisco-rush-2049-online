# tools/native/heap_types.spec -- structures that no access table has, written by hand from the game code that builds them.
# Read by gen_native.py: each `struct NAME SIZE` becomes a native struct (and an enum constant SID_NAME for n64_obj_at);
# each member line is `name N64_OFFSET KIND [TARGET]`, KIND one of s8 u8 s16 u16 s32 u32 s64 u64 f32 f64 ptr; for ptr, TARGET
# is a struct name (omitted: untyped). Sources are named per struct; the offsets are the ones the ported code uses.
# A member kind may be an array: KIND[N] (N elements one width apart) or KIND[N:ES] (N elements ES bytes apart, as in a table of records).
# KIND may also be the name of another spec struct: STRUCT[N:ES] is a nested array of records (ES defaults to the struct's size); the C struct has the
# array, the serializer tables list the leaf members of every element. `struct NAME SIZE heap` makes NAME the record type of a heap block of SIZE bytes.
# `root NAME ADDR STRUCT COUNT [STRIDE] [fixed]`: a global array of a spec struct; `fixed` keeps COUNT (the generator otherwise grows an array over
# free bytes the sessions touched). `extend BLOCK` + indented member lines: members added to a generated block (a root of the state map, by its
# name) before overlaps are settled; an extension member replaces the generated members that share a byte with it.
# A member kind may also be `bytes[N]` (N bytes of no layout), `fn FNTYPE` (a function pointer of a `fntype` line) or `native:KIND [TARGET]` (a member only
# the native struct has: no N64 bytes, no table row; OFF places it among the members; `native:line ;;TEXT` is a comment line of the C body).
# Pointer TARGETs: a struct or record type, a scalar (`u8`), `ext:NAME` (a loader type), `const:X` (declared const), `c:TYPE` (the C pointee only, no
# serializer target).
#
# Line attributes (gen-reconcile): a line may end with ` | key=value` parts and with `;;TEXT`, a C comment written verbatim (leading blanks kept) after
# the declaration the line makes. Members: src= w= (the source / weight columns of the rows), at=N (native offset), flag=NAME (the flags of the
# layout_members row: MEMBER_INDEX, MEMBER_VALUE; `assert` on a native-only member asserts its offset), ctype=TYPE (the declared C type, e.g.
# IndexUnion), alt=TYPE NAME (a C-only union alternative), padname=NAME. Structs: native=N (native size), late (struct id after every generated
# one), alias=TYPE (types.h makes the name a typedef of TYPE), extern (a loader's C struct: types.h has no definition), span=N (the N64 span of its
# layout_structs row). Indented `@c TEXT` lines are a C body written by hand (members then give the rows, at= their native offsets), `@assert TEXT` /
# `@assert+ TEXT` its layout asserts (instead of / after the generated ones).
# Edits of the final model (after names and the prune pass; the lanes' changes to the generated files are recorded this way):
#   structattr NAME | ...   attributes and @-lines of a generated struct        memberattr STRUCT MEMBER | ...   fn= ptr= kind= name= count= and the above
#   addmember STRUCT NAME OFF KIND [TARGET] | ...    delmember STRUCT NAME       keepstruct BLOCK [N64SIZE]   a one-member placeholder block stays a struct
#   addroot NAME ADDR KIND|STRUCT COUNT [STRIDE] | ...    rootattr NAME | drop (drop=type: its record type too) | count= base= struct= stride= kind= ptr= fn= src= w= tsv_target= late=N macro=PTR_ROOT|TEXT_ROOT
#   rawdrop LO HI / rawadd LO HI   bytes that leave / join the untyped runs     rawgap ADDR N   N unused bytes_store bytes before the run at ADDR
# Presentation (types.h, native_layout.c, layout_callbacks.c, native_model.md): hinclude, cinclude, htypedef, cdoc / cdoc+ / cdoc=, place, rgroup, text,
# bssclear, ctail, mdtext, cbgroup / cbtext / cbhtext, `| adapter=hand` on a callback line: see load_presentation and parse_fn_decls in gen_native.py.

# The game heap (game/memory/heap_*.c: heap_init, heap_block_alloc, heap_free, heap_alloc_at, heap_alloc_top, heap_compact)
# Heap header: heap_init stores magic +0, next heap +4, first block +8, last block +12, end address +16 (set by the caller),
# handle limit +20 (u16), handle table {count +24, slot array +28, next table +32}. Size: the first block starts at (heap + 67) & ~31.
struct Heap 36
  magic        0  u32
  next         4  ptr Heap
  first        8  ptr Block
  last        12  ptr Block
  end         16  u32
  max_handles 20  u16
  tbl_count   24  s32
  tbl_slots   28  ptr c:HandleSlotArray
  tbl_next    32  ptr HeapHandleTable
  arena_note  36  native:line ;;    /* native only (no N64 member): the arena (heap.h) */
  origin      36  native:u32 ;;          /* the original's address of the header: a value, the base of heap_payload_origin */
  arena       37  native:ptr u8 ;;           /* the heap's bytes [origin, end) */

# Block header, 32 bytes before the payload: magic 0xFEDCBA98, neighbours, payload size (a multiple of 32), owner = the address of
# the handle slot that holds the payload address (0: none), used flag, tag, lock count.
struct Block 32
  magic        0  u32
  next         4  ptr Block
  prev         8  ptr Block
  size        12  u32
  owner       16  ptr
  used        20  s8
  tag         21  s8
  lock        22  u8
  arena_note  32  native:line ;;    /* native only (no N64 member): the block's place in its heap's arena (heap.h) */
  pos         32  native:u32 ;;             /* header offset from the heap's origin */
  heap        33  native:ptr Heap

# Global scalars of the state that state_map.tsv has no field for (they are reached through a computed base). Proposals for the
# naming lane (tools/refactor/names): the name and the type are the ones the ported code uses.
#   race_clock: the race clock in seconds, written by race_clock_preset (game/race/race_clock_preset.c) as time_offset * tick_len
global race_clock 0x801543CC f32

# Pointer fields the access tables do not show as pointers (a record type, the byte offset, the record type pointed to).
#   the next-sibling link of a tree node (game/memory/tree_walk.c, tree_insert.c)
ptrfield heap_800992AC_960 4 heap_800992AC_960

# ---- lane c2-battle-objects: the effect-node pool (game/objects/effect_node_*.c, the node callbacks in game/objects/).
# The state map has the pool as a 35-element array that only shows the touched bytes, a counter pair no table lists, and the free-list
# head as a u32; the pool is 100 nodes of 24 bytes (effect_node_pool_init). Field names are the Node.* names of the ported code.
#   handle: scene-node handle (-1: none); state: the car (or -1) the effect belongs to; value: countdown; link: the model or object it drives
struct EffectNode 24
  next      0  ptr EffectNode
  count     4  s16
  handle    6  s16
  state     8  s16
  link     12  ptr
  value    16  f32
  unk_14   20  fn EffectNodeFn
root effect_node_pool 0x80138880 EffectNode 100
global effect_node_count 0x8012E66C s16
global effect_node_peak 0x8012E678 s16
global effect_free_list 0x801392C8 ptr
# Lane S2-frontend-1: a byte of the attract demo that the access trace shows (game/frontend/attract_demo_race.c: set once the demo race
# has been set up, cleared when it ends) and no state-map block holds. The name is the unnamed-state convention (address), no meaning is claimed.
global unk_80114154 0x80114154 s8
# lane S2-frontend-3 proposals (names for the naming lane; unk_ names are the generator's own for an address with no name)
global unk_801543D4 0x801543D4 u8
count arr_8011650C 32
count results_boxes 4
count results_title_boxes 2
count results_menu_boxes 3
count players 4
global unk_80140800 0x80140800 s32
global unk_8015698C 0x8015698C s32
# the sound command pool (game/audio/snd_cmd_alloc.c): 128 blocks of 24 bytes; +0 marker, +2 command kind (written by the front end), +3 busy
#   (r2-U3) the payload: +4 a word (a node address, a start value, a signed byte, or the float x of a parameter command: callers pun it with bits.h),
#   +8 / +12 / +16 floats, +20 the node the command is about (snd_play / snd_start_cmd / snd_params_set / snd_free, read by sound_cmd_thread)
struct SndCmdSlot 24
  id    0 s16
  kind  2 u8
  used  3 s8
  value 4 ptr heap_800992AC_5440 | ctype=u32 | alt=SndNode * sound | flag=MEMBER_VALUE ;;   /* the payload word: a value, or the sound node of opcodes 3, 5, 6 (MEMBER_VALUE) */
  f8    8 f32
  f12  12 f32
  f16  16 f32
  node 20 ptr heap_800992AC_5440
  arg04 4 u32
  arg_word 8 u32
  arg_first 12 s8
  arg_second 13 s8
global arr_80142DD8 0x80142DD8 SndCmdSlot 128
global unk_80156998 0x80156998 u32 4
global unk_80146119 0x80146119 u8
# ---- Function pointers (rest6 L01). A member of kind `fn FNTYPE` holds a native function; its N64 word is the ROM code address of that function.
#   fntype NAME RETURN (PARAMETERS)            the function-pointer type (typedef in types.h)
#   callback FNTYPE ADDRESS NAME [RET (PARAMS)]  the native function a ROM code address stands for: the table of game/native/layout_callbacks.c, which only
#                                              n64_import / n64_export (the N64 word of the member) and the thunks that decode a record from the image read.
#                                              With a trailing prototype the function has that signature (a file whose conversion is another lane's still
#                                              takes the N64 address of the blit, or no argument): the generated adapter passes n64_map / drops the argument.
#   fnalt RECORD OFFSET NAME FNTYPE            a pointer member of RECORD that holds a function in some states: a union member NAME of that type
# A blit callback (Blit.anim_func, BlitDescriptor.animfunc, the procedural draw function of Blit.info) is called with the blit; it returns 0 when the blit is
# to be removed. A car slot callback (CarSlot.cb) is called with the slot and the operation (0: hide what the slot shows, 1: update).
fntype BlitFn s32 (Blit *blit)
fntype CarSlotFn void (CarSlot *slot, s16 op)
fntype EffectNodeFn void (EffectNode *node, s16 update) ;;             /* EffectNode.callback, ObjectModel.animation */
fntype ObjectHitFn void (void *object) ;;                              /* ObjectModel.callback: the hit handler of a venue object */
fntype SndPriorityCmpFn s32 (SndPriorityNode *a, SndPriorityNode *b) ;; /* SndPriorityTree.cmp (snd_priority_cmp) */
fntype PakNoteFn void (PakNoteHandle *note) ;;                          /* PakNote.func (ghost_entries_drop) */
fntype PakNoteReplaceFn void (PakNoteHandle *from, PakNoteHandle *to) ;; /* PakNote.func_arg (ghost_ref_replace) */
fntype PakPollFn s32 (void) ;;                                          /* the poll argument of the pak error callback (pak_is_disabled) */
fntype PakErrorFn void (s32 port, s32 mode, s8 *retry, s8 *abort, PakPollFn poll) ;;   /* pak_error_hook.error_callback (pak_error_box_show) */
fntype FrameFn void (void) ;;                                           /* the frame callback table (frame_callbacks_1_9.slots, track_state_block.frame_callback_0) */
fntype AudioFrameFn void (void) ;;                                      /* cb_frame: the audio frame callback (snd_audio_frame) */
callback BlitFn 0x80094FE8 blit_controllers_present_update
callback BlitFn 0x807E0F00 online_draw
callback BlitFn 0x800EF62C pp_AnimateTach
callback BlitFn 0x800EFEA8 pp_hud_speed_bg_anim
callback BlitFn 0x800FF298 pp_audio_options_draw
callback BlitFn 0x800FF724 pp_results_menu_row_blit_update
callback BlitFn 0x80100564 pp_results_player_panel_anim
callback BlitFn 0x80100D30 pp_callback_init
callback BlitFn 0x80105DA8 pp_hud_crossbones_anim
callback BlitFn 0x80106874 pp_hud_rumble_insert_prompt
callback BlitFn 0x80106B3C pp_hud_player_name_anim
callback BlitFn 0x80106D94 pp_hud_odometer_anim
callback BlitFn 0x801073D8 pp_hud_elapsed_bg_anim
callback BlitFn 0x80108154 pp_hud_laptime_box_anim
callback BlitFn 0x801084D4 pp_hud_laptime_popup_anim
callback BlitFn 0x80108DA8 pp_AnimateRadar
callback BlitFn 0x80108F40 pp_AnimateTraffic
callback BlitFn 0x80109468 pp_AnimateTrackMap
callback BlitFn 0x80109A60 pp_AnimateDot
callback BlitFn 0x80109F54 pp_AnimateFlag
callback BlitFn 0x8010A53C pp_attract_text_draw
callback BlitFn 0x8010B528 pp_struct_callback_init
callback BlitFn 0x8010B560 pp_blit_hide_callback
callback BlitFn 0x8010B5D0 pp_battle_round_text_draw
callback BlitFn 0x8010B7FC pp_pause_menu_draw
callback BlitFn 0x8010B9C8 pp_pause_confirm_draw
callback BlitFn 0x8010BC84 pause_rumble_status_draw
callback BlitFn 0x8010F218 fe_video_draw
callback BlitFn 0x80392FE4 battle_healthbar
callback BlitFn 0x803A5358 fe_md_cheats_draw
callback BlitFn 0x803A6B50 fe_md_mode_draw
callback BlitFn 0x803A9EEC fe_md_players_draw
callback BlitFn 0x803A7918 fe_pak_draw
callback BlitFn 0x803A6A28 fe_startup_text
callback BlitFn 0x803AE1C0 fe_menu_draw
callback BlitFn 0x803AE51C fe_after_title_text
callback BlitFn 0x803AF744 fe_pak_check_text
callback BlitFn 0x803A3A6C fe_cd_colour
callback BlitFn 0x803A3DA4 fe_cd_bars
callback BlitFn 0x803A4134 fe_cd_cells
callback BlitFn 0x803A4340 fe_cd_labels
callback BlitFn 0x803A44FC fe_cd_names
callback BlitFn 0x803AE63C fe_td_venue_box u32 (Blit *e)
callback BlitFn 0x803AE940 fe_td_arrow u32 (Blit *e)
callback BlitFn 0x803AECE4 fe_td_text u32 (Blit *e)
callback BlitFn 0x803AD57C pp_fe_records_page s32 (const Blit *task)
callback BlitFn 0x80102F30 pp_results_laptimes_draw s32 (const Blit *task)
callback BlitFn 0x800EEDB0 pp_hud_time_remaining_clock
callback BlitFn 0x800EF288 pp_AnimateShifter
callback BlitFn 0x800EF8F4 pp_AnimateSpeed
callback BlitFn 0x800FECA4 pp_audio_options_boxes_create_once
callback BlitFn 0x80100B8C pp_title_text_draw
callback BlitFn 0x80100D24 pp_callback_return_true
callback BlitFn 0x80105480 pp_postrace_screen_draw
callback BlitFn 0x80105B74 pp_results_order_build
callback BlitFn 0x80105EA8 pp_hud_finish_panel_anim
callback BlitFn 0x80107EDC pp_hud_lap_counter_anim
callback BlitFn 0x80108AB0 pp_AnimateWrongWay
callback BlitFn 0x8010E8B4 pp_notice_box_create_once
callback BlitFn 0x8010AEAC pp_options_screen_draw
callback BlitFn 0x8010761C rdl_hud_race_clock
callback BlitFn 0x803A5948 fe_cir_draw
callback BlitFn 0x80107AF4 hud_place_counter_draw s32 (void)
callback BlitFn 0x80392894 battle_stunt_hud s32 (void)
callback BlitFn 0x80393518 battle_ammo_hud s32 (void)
callback BlitFn 0x803936A8 battle_scoreboard_hud s32 (void)
callback CarSlotFn 0x8008B964 pp_car_spark_bottom_update
callback CarSlotFn 0x8008BA84 pp_car_spark_update_tire2
callback CarSlotFn 0x8008BB8C pp_car_spark_update_tire0
callback CarSlotFn 0x8008BC94 pp_car_spark_update_tire3
callback CarSlotFn 0x8008BD9C pp_car_spark_update_tire1
callback CarSlotFn 0x8008BEA4 car_light_tex_select void (const CarSlot *slot, s16 flag)
callback CarSlotFn 0x8008C884 rf_car_quad void (CarSlot *task, s32 a1)
callback CarSlotFn 0x8008D120 car_shadow_quad_update
callback CarSlotFn 0x8008D93C pp_anim_state_update
callback CarSlotFn 0x80091874 car_anim_slot_update
callback CarSlotFn 0x800924F4 pp_car_visuals_update
callback CarSlotFn 0x80093B20 pp_car_draw_cb
callback CarSlotFn 0x8038AA8C battle_player_hud void (CarSlot *rec, s32 alive)
cbgroup
callback EffectNodeFn 0x80090B68 explosion_ring_update
callback EffectNodeFn 0x800908A0 pp_explosion_flipbook_update
callback EffectNodeFn 0x80090FEC car_explosion_particles_update void (EffectNode *obj, s16 mode)
callback EffectNodeFn 0x80094888 effect_node_texture_anim_step void (EffectNode *obj, s16 mode)
callback EffectNodeFn 0x800C0AC0 anim_object_update void (EffectNode *task, s32 flag) | adapter=hand
callback EffectNodeFn 0x8010D680 pp_track_prop_car_match_update void (EffectNode *node, s16 on)
callback EffectNodeFn 0x8010D85C pp_track_prop_sound_init void (EffectNode *obj, s16 mode)
callback EffectNodeFn 0x8010E0FC pp_coin_object_update
callback EffectNodeFn 0x8010E4E4 pp_debris_object_update void (EffectNode *obj, s16 mode)
callback EffectNodeFn 0x8010E694 pp_object_rotate_by_velocity_update void (EffectNode *node, s16 mode)
callback EffectNodeFn 0x8010E828 pp_object_rotate_countdown_update void (EffectNode *node, s16 mode)
callback SndPriorityCmpFn 0x8009539C snd_priority_cmp s32 (SndPriorityNode *arg0, SndPriorityNode *arg1)
callback AudioFrameFn 0x80013DEC snd_audio_frame
callback FrameFn 0x800947F0 pp_text_pulse_update                            ;; /* text_color_set registers it (frame_callback_add): the one entry of the frame callback table */
callback PakNoteFn 0x80094C28 pp_ghost_entries_drop
callback PakNoteReplaceFn 0x800949D4 pp_ghost_ref_replace
callback EffectNodeFn 0x8010C974 battle_bomb void (EffectNode *entity, s32 event) | adapter=hand
cbtext ;;/* EffectNodeFn adapter: battle_bomb takes the event as s32 (object_models' battle bomb animation) */
cbtext ;;void battle_bomb_cb(EffectNode *entity, s16 event)
cbtext ;;{
cbtext ;;    battle_bomb(entity, event);
cbtext ;;}
cbtext ;;/* EffectNodeFn adapter: anim_object_update takes the update flag as s32 */
cbtext ;;void anim_object_update_cb(EffectNode *task, s16 update)
cbtext ;;{
cbtext ;;    anim_object_update(task, update);
cbtext ;;}
cbhtext ;;void anim_object_update_cb(EffectNode *task, s16 update);
cbhtext ;;void battle_bomb_cb(EffectNode *entity, s16 event);
cbgroup ;;/* the hit handlers of ObjectModel.callback (race/object_hit.h) */
callback ObjectHitFn 0x800C1604 object_hit_anim_object_start
callback ObjectHitFn 0x8010DF90 object_hit_target_pickup_collect
callback ObjectHitFn 0x8010E72C object_hit_target_visual_start
callback ObjectHitFn 0x8010D9CC object_hit_target_knockdown_start
callback ObjectHitFn 0x8010DCFC object_hit_mines_object_hit
callback ObjectHitFn 0x8010DAF8 object_hit_target_hit_stationary_start
callback ObjectHitFn 0x8010DBB8 object_hit_target_hit_turn_start
callback ObjectHitFn 0x8010D3C0 object_hit_battle_pickup_handler
callback ObjectHitFn 0x8010C7F4 object_hit_battle_mine_trigger
callback PakErrorFn 0x800DE20C pak_error_box_show

# ---- lane c2-hud: blocks the state map fragments (only the bytes some port touched have members, so a block indexed at run time
# or passed around by address has no struct). Roots below take their bytes before every other block (gen_native.py: root, array).
#   Blit: one HUD element object of the pool at 0x80146210, 64 bytes each, 200 of them (hud_obj_pool_init; blit_pool at 0x80149450
#   lists them). Field names: names/rec_fields.tsv (rec13) and the Blit.* names of the ported code; unk_NN where there is none.
struct Blit 64
  name         0  ptr u8
  image        4  ptr
  info         8  ptr heap_80097798_16416
  tex_index   12  u16
  x           14  s16
  y           16  s16
  state       18  u16
  width       20  s16
  height      22  s16
  alpha       24  u8
  flip        25  u8
  hide        26  s8
  active      27  u8
  top         28  s16
  bot         30  s16
  left        32  s16
  right       34  s16
  color       36  s16
  anim_func   40  fn BlitFn
  anim_id     44  u32
  unk_30      48  s32
  render_slot 52  u16
  unk_38      56  s32
  child       60  ptr Blit
root blits 0x80146210 Blit 200
#   the procedural blit (name -1) holds its draw function in the word of `info`
fnalt Blit 8 draw BlitFn
#   Blit.name: the texture name (a string; 0: an empty blit; PTR_NONE (-1): a procedural blit that draws itself). Blit.image: the record the blit is drawn
#   from, by kind: the colour (4 bytes RGBA) of an empty or filled blit, the blit itself or the record of a procedural blit
#   the colours of the boot data that the blit callbacks callback_init, struct_callback_init and blit_hide_callback give a blit as its image
extend unk_801146EC
  blit_color 16 u8[4]
#   the descriptor of the results menu's blit (finish_state_alt.c): the model held its 36 bytes as members of unk_801146EC
global results_menu_blit 0x80114700 BlitDescriptor
array blit_color_struct 0x80116DE0 u8 4 fixed
array blit_color_shown 0x80117358 u8 4 fixed
#   the draw slot of a blit (input_buffer, UpdateBlit): the word of `pal` is a palette or colour record, for a draw-function slot the blit; the word of `tex` is
#   a texture record or, for a slot with ui_sprites flag 0x80, the draw function of the blit
ptrfield input_buffer_t 0 void
ptrfield input_buffer_t 4 ext:NlTexture
fnalt input_buffer_t 4 draw BlitFn
ptrfield blit_pool_t 0 Blit

#   Unlock tables of the profile, one row of flags per player (unlocks.h: u8[player][n]; the code indexes both at run time).
struct UnlockCarRow 13
  car 0 s8[13]
struct UnlockCircuitRow 4
  circuit 0 s8[4]
struct UnlockTransRow 8
  trans 0 s8[8]
struct UnlockEngineRow 9
  engine 0 s8[9]
struct UnlockTireRow 5
  tire 0 s8[5]
struct UnlockFrameRow 6
  frame 0 s8[6]
root unlock_cars 0x80150E30 UnlockCarRow 4
root unlock_circuits 0x80150E88 UnlockCircuitRow 4
root unlock_trans 0x80150EB8 UnlockTransRow 4
root unlock_engines 0x80150ED8 UnlockEngineRow 4
root unlock_tires 0x80150F00 UnlockTireRow 4
root unlock_frames 0x80150F40 UnlockFrameRow 4

#   The snapshot of the unlock tables taken by results_flow_update before unl_recompute (the same seven row shapes, one row per player, at
#   the old_* bases of unlocks.h: UNL_OLD_TRACKS .. UNL_OLD_FRAMES); results_flow_update compares each row with the unlock table row
struct UnlockTrackRow 19
  track 0 u8[19]
root old_unlock_tracks 0x801426A0 UnlockTrackRow 4 19 fixed
root old_unlock_cars 0x801426F0 UnlockCarRow 4 13 fixed
root old_unlock_circuits 0x80142750 UnlockCircuitRow 4 4 fixed
root old_unlock_trans 0x80142780 UnlockTransRow 4 8 fixed
root old_unlock_engines 0x80142AD8 UnlockEngineRow 4 9 fixed
root old_unlock_tires 0x80142D78 UnlockTireRow 4 5 fixed
root old_unlock_frames 0x80142DC0 UnlockFrameRow 4 6 fixed
#   the two flag bytes that followed the snapshot rows as element 4 of old_tracks / old_trans (fe10 and options code read them as flags;
#   old_tracks[4] lay over the first byte of old_unlock_cars[0]'s neighbour, so they are scalars, not rows)
global old_track_flag 0x801426EC s8
global old_trans_flag 0x801427A0 s8

#   Digit rows of time_to_digits' caller (results_order_build): six rows of eight digits, terminated by 0.
struct TimeDigitRow 8
  digit 0 u8[8]
root time_digits 0x801439D8 TimeDigitRow 4
# merge of the c2 lanes: the catch-up mode byte (game/ai/set_catchup.c reads 0x80150F14); the table unlock_tires ends at 0x80150F13
global unk_80150F14 0x80150F14 s8

# ---- round 1, batch B2 (game/audio/musyx): counts the code indexes up to
#   synth_tick_rate: nine tempo slots (index 8 is the global one, synthSetBpm maps 255 to it)
count synth_tick_rate 9
#   the sine table of sndSin: 1024 s16 from 0x8002CC54 (the state map has it as two blocks, arr_8002CC54 and unk_8002CE54)
array snd_sin_table 0x8002CC54 s16 1024
#   the pitch ratio table of sndGetPitch: 128 f32 ratios for a note above the reference (0x8002C640) followed by 257 for a note below it
#   (0x8002C840); the offset is note - reference, up to 255, so the first table is read into the second: one array of 385
array snd_pitch_ratio 0x8002C640 f32 385
#   the first two of the eight words snd_set_hooks (0x80038000) copies to the sound engine's host interface; the other six are hw.frame_callback_install_fn ..
#   hw.free_fn from 0x80038008 (code addresses, kept as values: a proposal for function pointers when the callers are converted)
global snd_hook_0 0x80038000 u32
global snd_hook_1 0x80038004 u32


# ---- lane r1-B1 (round 1, batch B1: game/audio/musyx). Tables the code indexes at run time that the state map holds as one element
# (only the bytes some session touched have members). Struct and member names are the decomp record names of
# game/audio/musyx/native_record_fields.tsv (ResourceRange, ResourceEntry) where there is one; the rest are proposals for the naming lane.
#   curve table: 2048 entries {payload, id, references} sorted by id (0x80038610 .. 0x8003C610), count at 0x80038608
struct CurveEntry 8
  payload     0  ptr
  id          4  u16
  references  6  u16
root curve_table 0x80038610 CurveEntry 2048
#   macro range index: 512 {count, first} pairs selected by id >> 6 (0x8003DA28 .. 0x8003E228)
struct ResourceRange 4
  count 0 u16
  first 2 u16
root macro_ranges 0x8003DA28 ResourceRange 512
#   MIDI controller state: 134 bytes per channel, 16 channels per set and 8 sets (0x80050D00 .. 0x80055000), then the default set (set 255)
#   with 32 channels (0x80055000 .. 0x800560C0): one table of 160 channels, set s channel c at s * 16 + c, the default set at 128 + c.
#   Last note per channel: 16 bytes per set (0x80050C60 .. 0x80050CE0), the default set 32 bytes (0x80050CE0 .. 0x80050D00): one table of 160 bytes
struct MidiChannelControls 134
  ctrl 0 u8[134]
root midi_ctrl_channels 0x80050D00 MidiChannelControls 160
array midi_last_note 0x80050C60 u8 160
#   volume gain curve of hw_volume_calc: 129 floats (0x8002CA40 .. 0x8002CC44) read from the game's data
#   audio voices: the voice block of hw_voices_alloc (32 voices of 104 bytes, 3328 bytes, at 0x801A8540 with the Expansion Pak): a heap block of 3328
#   bytes is an AudioVoiceBlock (layout_heap_types), the record hw_voices_alloc makes there.
#   Members are those of the heap record heap_8010FC80_3328 (same names) plus the bytes hwBreak, hwSetVolume, hw_voice_reset and
#   hw_voices_alloc touch (decomp record AudioState: last_gain, gain_right .. gain_aux, bit_index, changed).
struct AudioState 104
  active         0  u8
  held           1  u8
  flags          2  u16
  rate           4  u16
  position       8  f64
  current       16  u32
  previous_position    20  u32
  last_gain      24  u16[4]
  initial_count 32  u16
  decay_count   34  u16
  sustain       36  f32
  release_count 40  u16
  unk_2c        44  u32
  length        48  u32
  loop_start    52  u32
  loop_length   56  u32
  stop_loop     60  u32
  gain_right       64  u16
  gain_left       66  u16
  gain_span       68  u16
  gain_aux       70  u16
  count         72  u16
  value         76  f32
  step          80  u32
  scale         84  f32
  saved_value   88  f32
  env_state     92  u8
  format        93  u8
  bit_index     96  u8
  changed       97  u8
#   the voice records: AudioVoiceBlock (AudioState voice[32], types.h), made by hw_voices_alloc at the block it allocates for hw.voice_count voices
#   (n64_obj_new_bytes), wherever the heap puts it: no root (0x801A8540 with 32 voices, 0x801A7F20 with 8)
#   node pools of hw_codebook_cache_init (count nodes of 20 bytes: 96 at 0x801ADB00 with 32 voices) and hw_sample_cache_init (count nodes of 24 bytes:
#   256 at 0x802142E0): the records of the nodes (heap_8010FC80_1920, heap_8010FC80_6144), made one per node at the block wherever it lands (the voice
#   count moves the blocks), no roots; the previous link of a codebook node is a pointer
ptrfield heap_8010FC80_1920 4 heap_8010FC80_1920
#   sample directory: the 28-byte records of the loaded sdir (0x801A5380, 195 records and the terminator whose identifier is 0xFFFF), decomp
#   records SampleRecord and SamplePayload (the payload starts at +12)
struct SampleRecord 28
  identifier       0  u16
  references       2  u16
  offset           4  u32
  data             8  u32
  frequency       12  u32
  payload_offset  16  u32
  payload_data    20  u32
  looplength      24  u32
root sample_records 0x801A5380 SampleRecord 196
#   SFX group descriptors of the three groups the sessions register (12 bytes each: 74, 13 and 10 entries)
struct FxDescriptor 12
  key        0  u16
  unk_2                    2     u16
  unk_4                    4     u32
  flags      8  u8
  parameter  9  u8
  unk_A                    10    u16
root fx_descriptors_801A1B38 0x801A1B38 FxDescriptor 74
root fx_descriptors_801A1F18 0x801A1F18 FxDescriptor 13
root fx_descriptors_801A2014 0x801A2014 FxDescriptor 17
#   sequence engine: the note pool (256 nodes of 24 bytes, decomp record SequenceNode) and the 8 sequence contexts (4088 bytes each,
#   decomp record SequenceContext: the members the sequence functions of batch B1 use, named as in the state map where there is one)
struct SequenceNode 24
  next      0  ptr SequenceNode
  previous  4  ptr SequenceNode
  identifier 8 u32
  deadline  12 s32
  fraction  16 u32
  whole     20 s32
root seq_nodes 0x800426B0 SequenceNode 256
ptrfield seq_80043EB0_t 0 SequenceNode
# A crossfade request (40 bytes): the sequence to fade out and by how long, the next sequence (or the song group, program and stream to start),
# its volume, the mute masks, the speed and the flags (1 fade mode, 2 continue the next sequence, 4 run at the next sync marker, 8 / 16 / 32 options
# of the song started, 64 fade mode, 128 mute at once). The pad members are bytes that the request carries and seqCrossFade copies.
struct SequenceRequest 40
  identifier       0  u32
  duration         4  u16
  _pad_0x6            6  u16
  next_identifier  8  u32
  next_duration    12 u16
  _pad_0xE            14 u16
  stream           16 ptr
  group            20 u16
  program          22 u16
  channel          24 u8
  _pad_0x19            25 u8[3]
  first            28 u32
  second           32 u32
  value            36 u16
  flags            38 u8
  _pad_0x27            39 u8
struct SequenceContext 4088
  identifier     0      u32
#   (r2-U3) the program banks and the program maps of the context (seq_program_map_build, seq_program_change): bank_a / bank_b point at 8-byte
#   program entries in song data (resource memory: a window under diffcheck, the loader's pointer at the switch), map_a / map_b map a program number to
#   an entry index (255 = none), programs holds the entry word selected per channel
  bank_a                   4     ptr
  map_a                    8     u8[128]
  bank_b                   136   ptr
  map_b                    140   u8[128]
  sequence_data            268   ptr
  enabled                  272   u32
  enabled_hi                276   u32
  tick_fraction  280      u32
  tick_whole     284      s32
  tick_half      288      u32
  bpm      292      u32
#   (r2-U3) the 64 pattern-list streams of the context (16 bytes each from +296: seq_pattern_list_handle, seqStartPlay): the start and the cursor
#   point at 12-byte events of the song data (resource memory), fraction / time are the stream's position
  list_start               296   ptr[64:16]
  list_cursor              300   ptr[64:16]
  list_fraction            304   u32[64:16]
  list_time                308   u32[64:16]
  track_volume_group              1320  u8[64]
  track_fraction           1384  u32[64:40]
  track_whole              1388  s32[64:40]
#   (r2-U3) the 64 playback records of the context (40 bytes each from +1384): fraction / whole = the track's time, event_time = the time of the
#   last note event, events / pitch_stream / mod_stream point into the song data (resource memory; 0: the stream has ended), pitch_value /
#   mod_value the 14-bit wheel values, pitch_time / mod_time the stream deadlines, then the channel, the velocity offset, the transpose, the track number
  track_event_time         1392  u32[64:40]
  track_events             1396  ptr[64:40]
  track_pitch_stream       1400  ptr[64:40]
  track_mod_stream         1404  ptr[64:40]
  track_pitch_value        1408  u16[64:40]
  track_mod_value          1410  u16[64:40]
  track_pitch_time         1412  u32[64:40]
  track_mod_time          1416  u32[64:40]
  track_channel            1420  u8[64:40]
  track_velocity_offset    1421  s8[64:40]
  track_transpose          1422  s8[64:40]
  track_number             1423  u8[64:40]
  tempo_track 3944   ptr
  tempo_track_cursor   3948     ptr
  master_time_fraction       3952     u32
  master_time      3956     u32
  note_head    3960     ptr SequenceNode
  note_tail    3964     ptr SequenceNode
  programs                 3968  u32[16]
  playing    4032     u8
  stopped  4033     u8
  speed        4034     u16
  volume_group   4036     u8
  state                    4037  u8
  loop_count               4038  u16
#   the stored crossfade request (seqCrossFade copies a request here; seq_track_events_handle runs it at the next sync marker and the result word it
#   was given is `request_result`)
  request                  4040  SequenceRequest
  request_result           4080  ptr
  request_pending          4084  u8
root seq_contexts 0x80043EB8 SequenceContext 8
ptrfield seq_t 8 SequenceContext
#   (B1's `global unk_8004F808` is not taken: the word is synth.frame_samples in the state map and game/audio/musyx/synth_update.c on native/loop uses that name)
# One source of a control input: a controller number, how it merges with the running value (0 replaces, 1 adds, 2 multiplies), and its scale (256 = 1.0).
struct ControlSource 4
  controller 0 u8
  combine    1 u8
  scale      2 s16
# A control input of a voice: up to four sources and the number in use (synth_input_select appends sources, synth_input_eval evaluates them).
struct ControlInput 18
  source 0 ControlSource[4:4]
  count  16 u8
#   synth voices: 32 voices of 416 bytes (0x8004BEB8 .. 0x8004F2B8), decomp record VoiceState. Members: the ones the voice input functions
#   of batch B1 use (inpInit sets the first 9 of the control inputs: ControlInput = 4 sources of {controller, combine, scale} and a count at
#   +16, 18 bytes each from +196; only source 0 is written), named as in the state map where there is one
#   (rest6 L14: command00 / current04 / saved08 / saved0C / trap1C / trap20 are pointers into the macro's command array: bytes of the loaded sound group, an
#   array of 8-byte commands; see the ptrfield lines of VoiceState below. Zero is no macro)
struct VoiceState 416
  macro_start                0     ptr
  macro_cursor                4     ptr
  saved_macro_start                  8     ptr
  saved_macro_cursor                  12    ptr
  original_volume         52    u32
  pan_delta               60    u32
  next_identifier          16    u32
  parent_identifier        20    u32
  id_node                  24    ptr VidNode
  trap_macro                   28    ptr
  trap_cursor                   32    ptr
  flags          36  u32
  age                    40    u32
  age_speed               44    u16
  priority_level                46    u8
  volume_curve             47    u8
  volume                 48    u32
  panning                56    u32
  sweep_value                  64    u32[2]
  sample_pitch                  92    u32
  sample_data              88    u32
  sweep_reload            72    u8[2]
  channel        74  u8
  set            75  u8
  external               76    u8
  base_key                 78    u16
  key                      80    u16
  start_volume                 82    u8
  start_panning                83    u8
  start_channel                84    u8
  midi_set                85    u8
  start_section                86    u8
  identifier     96  u32
  macro64                  100   u16
  loop_count                   104   u16
  bend_range_down          106   u8
  bend_range_up            107   u8
  vibrato_phase            108   u32
  vibrato_period           112   u32
  vibrato_value            116   u32
  vibrato_depth_keys       120   u8
  vibrato_depth_cents      121   u8
  sweep_step          124   u32[2]
  volume_delta             132   s32
  volume_target            136   u32
  glide                    140   u32
  portamento_time                 144   u32
  pitch                    148   u32
  portamento_mode                  152   u8
  reverb_scale                  153   u8
  reverb_offset                   154   u8
  wait_deadline               156   u32
  wait_base                160   u32
  wait_clock               164   u32
  pan_ramp_time            168   u32
  pan_target               172   u32
  sweep_countdown             176   u8[2]
  volume_ramp_time         180   u32
  pitch_bend               184   u16
  allocationBA             186   u16
  activeBD                 189   u8
  groupBE                  190   u8
  groupBF                  191   u8
  cents                    192   s8
  original_key             193   u8
  output_level             194   u8
  output_level_lo          195   u8
  # the nine control inputs of a voice (volume, pan, surround pan, pitch wheel, doppler, modulation, pedal, portamento, reverb): ControlInput records, 18 bytes each
  input 196 ControlInput[9:18]
  lfo_vj_phase             360   u32
  lfo_vj_period_16C        364   u32
  lfo_0_value        368  s16
  lfo_1_phase              372   u32
  lfo_1_period             376   u32
  lfo_1_value        380  s16
  variables     384  s16[16]
root synth_voice_table 0x8004BEB8 VoiceState 32

# ---- round 1, batch B2 additions (game/audio/musyx): the rest of the sequence, voice and synth tables the B2 functions index
#   SequenceContext: track_* are the 64 tracks of a context (40 bytes each: time as fraction and whole, three stream words); `speed` is the
#   playback speed (0x100 = normal) that seq_tick_rate_update scales the tick step by; the two timing-track words are pointers into the
#   loaded song data (the tempo track: {time, value} pairs, big-endian)
#   ChannelState: the 32 volume channels of the synth (0x8004F300, 40 bytes each, decomp record ChannelState); `type` 4 = unused,
#   0/1 = music, 2/3 = sound effects; `time` counts the fade ticks left (0: none), `delta` is the per-tick volume step (< 0 fading out)
struct ChannelState 40
  volume       0   u32
  target       4   u32
  delta        8   s32
  time         12  u32
  seqId        16  u32
  type         20  u8
  seqMode      21  u8
  pauseVolume  24  u32
  pauseTarget  28  u32
  pauseDelta   32  u32
  pauseTime    36  u32
root synth_channels 0x8004F300 ChannelState 32
#   the node pool of the voice-id list (vidInit: 32 nodes of 16 bytes at 0x80050A50, linked through next / previous, `key` the public id,
#   `value` the voice slot) and the head / free-list words of vid_list as pointers
# ---- lane r1-B3 (round 1, batch B3): MusyX voice manager state that the state map holds in fragments. A spec root takes its
# declared bytes before every other block; only the members declared here are taken, the rest of each voice stays where it was.
#   VidNode: the 32 public voice-id nodes (16 bytes) of the sorted used list and the free list; vid_list.head and .free_nodes point at them
struct VidNode 16
  next      0  ptr VidNode
  previous  4  ptr VidNode
  key       8  u32
  value    12  s32
root vid_nodes 0x80050A50 VidNode 32
ptrfield vid_list_t 516 VidNode
ptrfield vid_list_t 520 VidNode
#   the group stack of sndPushGroup / sndPopGroup: up to 130 pointers to the resource groups registered (0x80038398), `snd_group_stack.count` of them in use
struct SndGroupSlot 4
  group 0 ptr
root snd_group_slots 0x80038398 SndGroupSlot 130
#   ChannelLink: 4-byte links of the voice free list (0x80050440, one per voice; head/tail in voice_pool); the priority lists at 0x800504C8
#   have the same shape (arr_800504C8)
struct ChannelLink 4
  previous  0  u8
  next      1  u8
  active    2  u16
root voice_free_links 0x80050440 ChannelLink 32
#   portamento-active bytes (set * 16 + channel) and last-started voice bytes (set * 16 + channel) of the 8 MIDI sets
array porta_active 0x800560C0 u8 128
array last_started_sets 0x80056160 u8 128
#   ranked lists of owner ids (records_remove_owner): 12 groups, each three lists of five s32 ids (60 bytes), and the f32 values
#   that go with them (96-byte groups, three lists of five from +4)
#   (rest6 L12: an id is the record that owns the entry - a player profile handle or a ghost node - as a pointer; an entry of a name-table row (index < 21) and an
#   empty entry (-1) are the pointer-only values the address map makes tokens of: game/native/rank_id.h builds and reads them)
struct RankIds 60
  id 0 ptr[15]
root rank_ids 0x80151690 RankIds 12
#   (round 3, U4: the race statistics of a track, race_stats_commit_mode2 / race_distance_stats_commit: the group is the track's 96-byte statistics
#   record, in the session from 0x80150F88 and with the same layout in the profile (ProfileBlock.prog_a): checksum word, the three lists of five times
#   (weight[10 .. 14], +44 .. +63, are the five best times of the track), the lap-time sum +64, the counters flagged +68, count +70, samples +78,
#   updates +84 and the distance word +88; round 4, B7, race_stats_commit: the first, second and third place counts +72 / +74 / +76, the flag count +80
#   and the all-laps flag count +82 as well)
struct RankWeights 96
  checksum 0  u32
  weight 4 f32[15]
  sum      64 f32
  flagged  68 u16
  count    70 u16
  first_count  72 u16
  second_count 74 u16
  third_count  76 u16
  samples  78 u16
  flag_count 80 u16
  flag_all_samples_count 82 u16
  updates  84 u16
  align_after_updates 86 bytes[2] ;;   /* the halfword the alignment of distance leaves: records_tables_clear zeroes it with the record */
  distance 88 u32
  align_after_flags 94 bytes[2] ;;   /* the halfword after flags (+92) that ends the 96-byte record: cleared with it */
root rank_weights 0x80150F88 RankWeights 12
#   the part of a checkpoint section (80 bytes, checkpoints[]) that gate_table_load clears and the state map holds as separate
#   half-words of one flat block: s16 cells at +56 .. +73 (the cells before it, +34 .. +55, are members of Checkpoint)
struct CheckpointCellsTail 80
  cell 56 s16[9]
root checkpoint_cells_tail 0x80151CF4 CheckpointCellsTail 10
#   skid marks (game/audio/skid_marks_fade.c, pool at 0x80155220): the pool header (head of the active list +16, free list +20) and the
#   100 nodes of 36 bytes from 0x80155B30. Only the node members the fade reads or writes are declared.
struct SkidPool 24
  doubly  0  u8
  count   4  s32
  size    8  s32
  mem    12  ptr EffectObj
  active 16  ptr EffectObj
  free   20  ptr EffectObj
global skid_pool 0x80155220 SkidPool
#   car model parts (game/audio/car_part_texture_set.c, car_model_tables_init.c): 4 cars x 13 parts of 64 bytes from 0x80139320; the
#   scene node handle of the part is at +20 (the state map holds only the first two entries, by what the sessions touched)
struct CarPartSlot 64
  id_0 0 s32[4]
  body_10 16 s32
  node 20 s32
  unk_18 24 u32
  details 28 s32[9]
root car_part_slots 0x80139320 CarPartSlot 52
# ---- lane r1-B3, second part
#   the priority of a sound node (heap_800992AC_5440, +28): the comparator of the priority tree reads it, the record table names no field there
field heap_800992AC_5440 0x1C s32 priority
#   (r2-U3) the voice slot record (heap_800A4CB8_384, 24 bytes a voice, snd_voices.table): the bytes in front of the handle that voice_request_post
#   reads and clears (names are proposals: in_use = +0, hold = +1: a request for a held voice is dropped instead of queued)
field heap_800A4CB8_384 0x0 u8 in_use
field heap_800A4CB8_384 0x1 s8 hold
#   moving collision (movcoll_restore_tag): the item table is 32-byte records behind the pointer word at 0x801525EC (count: the s16 at
#   0x8015267C); each item holds the id, the index of its poly (24-byte records of g_polys) and of its vertex (8-byte records of g_verts)
#   and the poly and vertex data it restores: the polygon's nine s16 rest-pose matrix entries (CollPoly.body) and the vertex's three s16
#   coordinates and its u16 of packed 5-bit fractions (CollVert.pos, .frac); s16 / u16 members so the record view decodes them (the readers
#   read halfwords: movcoll_restore_tag lhu, movcoll_rotate lh)
global movcoll_items 0x801525EC ptr
struct MovcollItem 32
  id     0 u16
  poly   2 u16
  poly_body 4 s16[9]
  vertex 22 u16
  vertex_pos 24 s16[3]
  vertex_frac 30 u16
#   car model tables (car_model_tables_init): the 13 s16 model slots at 0x80142B08, the four bytes written at 0x80138664, the 24 texture
#   definition pointers at 0x80143F68, 157 texture ids at 0x801427C0 (156 and the one after), 10 ids at 0x80161368
array rgb_four 0x80138664 u8 4
struct TexDefRef 4
  def 0 ptr
root texdef_ref 0x80143F68 TexDefRef 24
count texframes 386
count arr_80161368 10
#   the AI road graph (gate_node_cross_find): road_graph.branches (0x801407FC) points at 16-byte branch records (type +0, point count +10,
#   points +12), each with 6-byte points (x +0, z +4)
struct RoadPoint 6
  x 0 s16
  y 2 s16
  z 4 s16
struct RoadBranch 16
  type 0 u8
  next 1 s8
  next_pos 2 u16
  prev 4 s8
  prev_pos 6 u16
  section 8 s8
  num  10 u16
  pts  12 ptr RoadPoint
#   the model record an effect node drives (EffectNode.link; effect_node_texture_anim_step): the record table has no struct for it, only the
#   members that function uses are declared (the scene node, the object kind row, the frame shown, the first frame and the frame count);
#   round 2 (B6): the flag byte +4 (bit 1: set up; bit 2 of the prop callbacks: shown), the scene node handle word (+12: this high half and `id` as its low half), the
#   UV matrix at +20, and the data word +108 (an N64 address: the angle / velocity vector of the spinning objects, the name string of a track prop)
struct TexAnimModel 112
  flags  4 u8
  handle_hi 12 s16
  id    14 s16
  type  16 s16
  mat   20 f32[9]
  pos   56 f32[3]
  cur   80 s16
  base  88 s16
  count 90 s16
  data  108 ptr
# ---- lane r1-B4 (game/render scene nodes): the scene-node pool. The state map cut `models` at 61 records because the bytes after them are
#      claimed by unrelated placeholder blocks, but the sessions keep up to 373 nodes live (scene_node_find_parent over every recorded call: the
#      count at 0x80156990 reaches 373). 373 is the evidence-based length (highest node in use in the 22 sessions); the real capacity is not known.
#      two words of overlay data that scene_node_world_pos reads as the f32 z of a node object: the trace holds only the upper halfword of each (a u16 member of
#      another block), so the f32 had no home (diffcheck of pt_circuit cases 217 and 219)
global unk_8034696C 0x8034696C f32
global unk_803479AC 0x803479AC f32
# ---- lane r1-B4 (game/render poly_record_*.c, prim_alloc.c): the polygon-record pool, 200 records of 88 bytes at 0x8015B268 (no table has the array:
#      the state map holds a few touched fields of record 0 under unrelated names). A record is a small header (+0 vertex count, 0 = free; +2 flags;
#      +4 the texture parameter, (table << 10) | record; +6 z) and four 20-byte vertices from +8. The vertices sit inline in the record, so they are
#      four arrays with the record stride (poly_vertices_k[r] is vertex k of record r); the spec structs are flat. Names are the ones of the ported code
#      (Record88.flags, Vertex20.x ...); the count of a record is the `active` flag of prim_alloc.
struct PolyRecord 88
  count      0  s16
  flags      2  u16
  parameter  4  u16
  z          6  s16
struct PolyVertex 20
  x       0  f32
  y       4  f32
  z       8  f32
  s      12  s16
  t      14  s16
  color  16  u32
root poly_records 0x8015B268 PolyRecord 200
root poly_vertices_0 0x8015B270 PolyVertex 200 88
root poly_vertices_1 0x8015B284 PolyVertex 200 88
root poly_vertices_2 0x8015B298 PolyVertex 200 88
root poly_vertices_3 0x8015B2AC PolyVertex 200 88
# ---- lane r1-B4 (game/render car slots): the 21 slots of a car's scene-node slot table, 24 bytes each from car + 272 (CarData is 952 bytes, six cars).
#      The state map has these bytes only as scattered members of CarData under other names (slot_12C, state_15C, ...), none of them an array. Fields used
#      by car_slots_clear, car_part_slots_init, car_visuals_hide and the slot callbacks: +4 state (-1: none), +6 handle (scene node, -1: none), +8 index (the
#      car), +12 idx (the trail slot's own number, car_trail_slot_init; r2-B2), +20 cb (code address of the slot's callback, 0: none). One root per car (the spec structs are flat and the car stride is not the slot stride).
struct CarSlot 24
  state   4  s16
  handle  6  s16
  index   8  s16
  idx    12  s32
  angle  12  f32
  time   16  f32
#   car_anim_slot_update (objects/car_anim_slot_update.c): the part slots 18 and 19 keep the side the part belongs to as bit 0 of the word at +12;
#   the side records at slots 16 and 17 keep their flags (bit 4: shown) there
  flags  12  u32
  cb     20  fn CarSlotFn
root car_slots_0 0x80152928 CarSlot 21
root car_slots_1 0x80152CE0 CarSlot 21
root car_slots_2 0x80153098 CarSlot 21
root car_slots_3 0x80153450 CarSlot 21
root car_slots_4 0x80153808 CarSlot 21
root car_slots_5 0x80153BC0 CarSlot 21
# (the 64-byte records at 0x80139320: B4's per-car view (id_0, body_10, details) and B3's per-part view (node) are one CarPartSlot, root car_part_slots)
# ---- lane r1-B4 (game/render car_light_tex_select.c): the three eight-entry u16 tables of light texture indices at 0x8011B57C / B58C / B59C (the state map
#      has each entry as a scalar of its own; the function copies a whole table)
array unk_8011B57C 0x8011B57C u16 8
array unk_8011B58C 0x8011B58C u16 8
array unk_8011B59C 0x8011B59C u16 8
# ---- lane r1-B4 (game/render prompt_box_open.c): the prompt boxes, 44 bytes each, two per player from 0x80153FD8 (so player * 2 + j). The state map holds only
#      the first box of each player under the members of the 88-byte pair, without the box index.
struct PromptBox 44
  busy       0  s8
  enabled    1  s8
  unk_2      2  s8
  player     3  s8
  primary    4  u8[4]
  secondary  8  u8[4]
  previous  12  u8[4]
  present   16  s8
  mode      20  s32
  arg       24  s16[4]
  unk_20    32  s32
  held      36  s32
  deadline  40  u32
root prompt_boxes 0x80153FD8 PromptBox 8
# ---- lane r1-B4 (game/audio voice_req_find.c): the head and tail of the active voice-request list are pointers to the 48-byte request records
ptrfield voice_req_active_list_t 8 heap_800A4CB8_1536
ptrfield voice_req_active_list_t 12 heap_800A4CB8_1536
count arr_80157248 1024
# car_light_tex_select: a car whose light entry has no object (data == 0) still gets the eight u16 stored, at address 0 + 320 (the ROM does not test it)
global unk_80000140 0x80000140 u16 8
# (the left edge of the top-right quarter view's clip rectangle at 0x80149B58 is view_rect_quad_tr.left)
# (split_views_setup_2p_full_width reads the f32 at 0x80154188 as unk_80154188.unk_0_f32, the existing alternative of the generated member)
# tex_anim_update: the flag byte at 0x80156994 (set while a race is shown), which the state map files only under the track record
global unk_80156994 0x80156994 s8
# the count of scene nodes in use (one more than the highest used index), s32 at 0x80156990: a member of the 6056-byte unk_801551EC block
# before the lane r1-B5 roots (skid_marks, effect_objs) split that block
global scene_node_count 0x80156990 s32
#   the frame blit handle of the view frame (view_frame_quads_free): the s32 at 0x80114624, which was element 5 of the 16-byte records at 0x801145D4
#   before the point list slots (0x80114628) took the neighbouring bytes
global frame_quad_blit 0x80114624 ptr
ptrglobal frame_quad_blit Blit
# ---- lane r1-B5: bytes of the car record that the access tables left to placeholder blocks over the same bytes (the record has no member
# there, so a Car * cannot reach them). `field TYPE OFFSET KIND NAME`: one more member of an existing record type (gen_native.py load_spec_fields).
#   second front wheel-height word, read by view1_suscomp_offset (camera/view1_suscomp_offset.c)
field Car 0x760 f32 unk_760
#   antispin_gain_get (physics/antispin_gain_get.c): the gain table is 5 traction rows of 3 floats (row = traction type * 12, column = tune type * 4)
#   from 0x801111E0 to the traction-factor table at 0x8011121C; the state map has it as 3 records of one float at stride 16 (the touched words)
struct AntispinRow 12
  gain 0 f32[3]
root antispin_gain 0x801111E0 AntispinRow 5
#   the four per-wheel collision-grid cell words of the car (init_collision: each starts at the grid root g_grid_base)
field Car 0x3A0 u32 unk_3A0
field Car 0x3A4 u32 unk_3A4
field Car 0x3A8 u32 unk_3A8
field Car 0x3AC u32 unk_3AC
#   player_xform_table_clear (race/..: physics/player_xform_table_clear.c): the per-player scene transform table, 4 slots of one pointer
#   (set by view_scene_nodes_create, cleared to none); the state map has the first word and a one-word block. Each points at a 48-byte
#   transform record of the pool xform_pool (xform_alloc), which view_record_pos_to_player_node writes the view position into
struct XformSlot 4
  xform 0 ptr Xform
root player_xform 0x80124FD0 XformSlot 4
#   race_lap_state_reset (race/race_lap_state_reset.c): 3 rows of 5 signed bytes at 0x80151AC0, all set to -1 (the state map has the
#   first byte of each row as places[].player and the other four bytes as placeholders)
struct PlaceRow 5
  slot 0 s8[5]
root places 0x80151AC0 PlaceRow 3
#   impact_point_record (physics/impact_point_record.c): 4 players x 5 contact points of 24 bytes from 0x80140808 (player * 120 + point * 24):
#   strongest force, its vector, a timestamp and a flag. The state map has the touched words of a 120-byte row.
struct ImpactPoint 24
  force     0 f32
  vector    4 f32[3]
  timestamp 16 f32
  flag      20 s32
root impact_points 0x80140808 ImpactPoint 20
#   (r2-U3) the per-player impact sound state (physics/impact_state_reset.c, car_sounds_start): the state map has only player 0 (or
#   nothing) of each table as a piece of other blocks. Four players each: the sound handle of the scrape loop (s32, -1: none), and the
#   times of the last hit and the last collision-kind sound (f32); the scrape sound state (s16 x 4 at 0x80140A08) extends unk_801409E8 below
array impact_scrape_state 0x80140A08 s16 4
array impact_snd_handle 0x80140AE0 s32 4
array impact_hit_time 0x80140BE0 f32 4
array impact_kind_time 0x80142518 f32 4
#   billboard_yaw_mtx (camera/billboard_yaw_mtx.c): the yaw billboard matrix the renderer builds each view, a 4x4 float matrix (libultra
#   guLookAtF layout, 64 bytes) at 0x80124F30 next to the view matrix at 0x80124EF0; the state map has the nine touched words as pieces of
#   three other blocks
struct Mtx4F 64
  f 0 f32[16]
root billboard_mtx 0x80124F30 Mtx4F 1
#   The car's parameter records (ROM tables the car record points at; enginetorque, find_best_gear, transmission, whatslips,
#   steer_constants, carsetup, tire_desc_copy). Car+0 is the record of the car type (180 bytes, six distinct ones from 0x801108D0,
#   chosen through the pointer table at 0x80110D08), Car+4 the tuning record (44 bytes, from 0x801116D0, chosen by tune_type_B).
#   Names of the ported code (Parameters.enginvmi, .clutchmaxt, Tuning.clutch_gain, Car.tire_info, Car.tire_positions: four x positions, 12 bytes apart; the other two floats of each 12 are not tire positions), else unk_<offset>.
struct CarSpec 180
  unk_C            0xC f32
  unk_10           0x10 f32
  unk_14           0x14 f32
  springrate       0x18 f32[4]
  arspringrate     0x28 f32
  cdamping         0x30 f32[4]
  rdamping         0x40 f32[4]
  unk_50           0x50 f32
  unk_54           0x54 f32
  drag_quad        0x58 f32
  drag_const       0x5C f32
  tire_info_0      0x60 ptr TireDesc
  tire_info_1      0x64 ptr TireDesc
  tire_info_2      0x68 ptr TireDesc
  tire_info_3      0x6C ptr TireDesc
  tire_pos_x       0x70 f32[4:12]
  tire_pos_y       0x74 f32[4:12]
  tire_positions   0x78 f32[4:12]
  enginvmi         0xA0 f32
  unk_A4           0xA4 f32
  clutchmaxt       0xA8 f32
  unk_AC           0xAC f32
  unk_B0           0xB0 f32
root car_specs 0x801108D0 CarSpec 6
#   (r2-B2, anim_state_update) tire_x / tire_y: the other two floats of each 12-byte tire position (+112 + 12 * tire: x, y, then the z of tire_positions)
#   the wheel scale tables read by anim_state_update: five rows (the visual row: 0, or the player + 1 in mode 2) of thirteen car types, front then rear
array wheel_scale_front 0x801112DC f32 65
array wheel_scale_rear 0x801113E0 f32 65
#   a tire description: six floats copied into the car's tire record (tire_desc_copy)
struct TireDesc 24
  v 0 f32[6]
root tire_descs 0x8011F814 TireDesc 2
struct CarTuning 44
  rear_blend  0x0 f32
  unk_8        0x8 f32
  unk_C        0xC f32
  clutch_gain 0x10 f32
  unk_14      0x14 f32
  unk_18      0x18 f32
  unk_1C      0x1C f32
  scale       0x20 f32
  drift_gain  0x24 f32
root car_tunes 0x801116D0 CarTuning 3
ptrfield Car 0 CarSpec
ptrfield Car 4 CarTuning
#   gear ratios: eight transmission types of six floats from 0x80110EC0 (the symbol D_80110EC0 to D_80110F80), entry type * 6 + gear; the
#   gear below the first (-1) reads the last slot of the row before (find_best_gear, transmission)
struct GearRatios 192
  v 0 f32[48]
root gear_ratios 0x80110EC0 GearRatios 1
#   engine torque factors: three floats per car category (nine categories, 0x801110C4 to D_80111130), one per tune type (enginetorque)
struct TorqueFactorRow 12
  factor 0 f32[3]
root torque_factors 0x801110C4 TorqueFactorRow 9
#   the torque curve (enginetorque): 12 s16 per throttle step, 9 steps and the row above the last: 10 rows, 120 words from 0x8011F724
#   (carsetup stores its address in Car.torquecurve)
struct TorqueCurve 240
  v 0 s16[120]
root torque_curve 0x8011F724 TorqueCurve 1
ptrfield Car 0x40C TorqueCurve
#   the face the car is pushing against (rest2 L09: set by phys_wheel_force, read by phys_phase_b and surface_push_apply; was a word)
ptrfield Car 0x648 CollPoly
#   the car record bytes steer_constants and skid_quad_init use that no port touched in the sessions: the second steering constant
#   (steer_constants writes it) and the wheel heights of the rear wheels (skid_quad_init)
field Car 0x3C8 f32 unk_3C8
field Car 0x764 f32 unk_764
field Car 0x768 f32 unk_768
#   a skid-mark effect object: the pool at 0x80155B30 holds 100 of 36 bytes (poly_pool_reset: Pool.mem / count / size). Names of the ported
#   code (EffectObj.pos, .color, .f8, .f20, .dl, .next) as start, handle (the poly record number of the mark, a value, not a pointer), bytes (the colour), enabled
struct EffectObj 36
  next  0 ptr EffectObj
  pool_next 4 ptr EffectObj
  start 8 f32
  handle 12 ptr PolyRecord
  pos  16 f32[3]
  bytes 28 u8[4]
  enabled 32 s32
root effect_objs 0x80155B30 EffectObj 100
#   a skid mark in progress under one tire (car_skids_update's ns, segment_midpoint_store, skid_quad_init): 92 bytes, four per car, two
#   cars (the update does nothing with three or more humans), from 0x80155290. Names of the ported code (.obj .start .pos .lenSq .dir
#   .quad .left .right)
struct SkidMark 92
  obj      0 ptr EffectObj
  start    4 f32[3]
  pos     16 f32[3]
  len_sq  28 f32
  dir     32 f32[3]
  quad    44 f32[6]
  left    68 f32[3]
  right   80 f32[3]
root skid_marks 0x80155290 SkidMark 8
#   the view descriptors (arr_8017A510, 72 bytes: view_setup, view_projection_set, viewport_scale, split_views_setup_2p_narrow,
#   viewport_fullscreen_set): word +0 points at the view's libultra viewport (16 bytes, scale s16[4] then translate s16[4], from
#   0x8011EA30 at 16-byte steps, seven of them), word +4 at its clip rectangle (four s16: left, top, right, bottom). The rectangles the
#   layouts use lie at irregular addresses of the block the state map names split_view_bounds (D_80149870, 784 bytes), between words
#   of other state (the four or_enable bytes at 0x80149B64, the text gap at 0x80149B70, stick_dpad at 0x80149B74), so each one is a root
struct Vp16 16
  scale     0 s16[4]
  translate 8 s16[4]
root viewports 0x8011EA30 Vp16 7
struct Rect16 8
  left   0 s16
  top    2 s16
  right  4 s16
  bottom 6 s16
root view_rect_full 0x80149870 Rect16 1
root view_rect_two_top 0x80149B00 Rect16 1
root view_rect_two_bottom 0x80149B20 Rect16 1
root view_rect_quad_tl 0x80149B40 Rect16 1
root view_rect_quad_tr 0x80149B58 Rect16 1
root view_rect_quad_bl 0x80149B68 Rect16 1
root view_rect_quad_br 0x80149B78 Rect16 1
ptrfield arr_8017A510_t 0 Vp16
ptrfield arr_8017A510_t 4 Rect16
#   car_effect_pools_init (camera/car_effect_pools_init.c): the six per-car effect records (60 bytes from 0x80154FD8) and the six per-car
#   particle pools (400 bytes from 0x80154660, five slots at 84-byte steps) whose first word is a handle (-1: unused). The state map has
#   the first record's word inside the track block and only the first slot of each pool.
struct CarEffectRec 60
  handle 0 s32
#   explosion_ring_update (objects/explosion_ring_update.c): the ring's scale matrix (+4), the car position it follows (+40), the colour alpha
#   (+52), the phase counter (+53) and the delay (+56)
  mat 4 f32[9]
  position 40 f32[3]
  alpha 52 u8
  phase 53 u8
  delay 56 f32
root car_effect_recs 0x80154FD8 CarEffectRec 6
struct CarParticlePool 400
  handle_0   0 s32
  handle_1  84 s32
  handle_2 168 s32
  handle_3 252 s32
  handle_4 336 s32
#   car_explosion_particles_update (objects/car_explosion_particles_update.c): the car position the pool follows (+376), the colour alpha
#   (+388), the phase counter (+389), the remaining life (+392) and the timer (+396); the four particles are CarParticle records
#   (84-byte steps from +4; their handle is the pool's handle_0..3, the fifth handle_4 is the glow node)
#   glow_mat (+340, round 4 U3, car_explosion_spawn): the glow node's matrix, nine floats ahead of its position
  glow_mat 340 f32[9]
  pos 376 f32[3]
  alpha 388 u8
  phase 389 u8
  life 392 f32
  timer 396 f32
root car_particle_pools 0x80154660 CarParticlePool 6
struct CarParticle 80
  mat 0 f32[9]
  pos 36 f32[3]
  scale 48 f32
  dscale 52 f32
  yaw 56 f32
  dyaw 60 f32
  pitch 64 f32
  dpitch 68 f32
  alpha 72 u8
  fade 73 u8
  height 76 f32
root car_particles_0 0x80154664 CarParticle 4 84
root car_particles_1 0x801547F4 CarParticle 4 84
root car_particles_2 0x80154984 CarParticle 4 84
root car_particles_3 0x80154B14 CarParticle 4 84
root car_particles_4 0x80154CA4 CarParticle 4 84
root car_particles_5 0x80154E34 CarParticle 4 84
#   car_model_slot_init (cars/car_model_slot_init.c): the 512-byte data buffer a car model slot (arr_8013FEE0, +20) points at; the slots
#   share one buffer per car kind when the heap is short. Typed so the slot's word is a pointer; the buffer's own words are the car
#   model's (no member: no port of this lane reads them).
struct CarModelBuf 512
#   (round 3, car_paint_palette_build) the buffer is the car's 256-colour palette: the 160 colours in front of the light texture indices, those, and
#   the 88 colours behind them, so that all 512 bytes are state (the palette routine copies a whole palette in and out)
  palette_lo 0 u16[160]
#   the eight u16 light texture indices at +320 (car_light_tex_select)
  v 320 u16[8]
  palette_hi 336 u16[88]
#   The slot table: 24-byte slots indexed by car id from -3 (0x8013FE98) to 51 (4 players x 13 cars; it ends at pad_edge_now 0x801403C0): the
#   battle car-select screen gives car 41 its slot (fe_car_snd_alloc); the race sessions use indices -3 .. 28 (the car slots 0..5, the front end's, and -1..-3 for the ghost / empty
#   slots) from 0x8013FE98 (index -3); the state map had only slots 0..11 from 0x8013FEE0, so the writes at -3..-1 and 28 fell in other
#   blocks. Field names of the state map (arr_8013FEE0[i].flag .active .marker .value .data).
struct CarModelSlot 24 | native=32
  flag 0x0 u8 | at=0
  flag1 0x1 u8 | at=1
  active 0x10 u8 | at=16
  marker 0x11 u8 | at=17
  value 0x12 u16 | at=18
  data 0x14 ptr CarModelBuf | at=24
  @c union {
  @c     NlPalette palette;
  @c     struct {
  @c         u8 flag;
  @c         u8 flag1;
  @c         u8 name_rest[14];
  @c         u8 active;
  @c         u8 marker;
  @c         u16 value;
  @c         CarModelBuf *data;
  @c     };
  @c };
  @assert _Static_assert(sizeof(CarModelSlot) == 32, "CarModelSlot size");
  @assert _Static_assert(offsetof(CarModelSlot, flag) == 0, "CarModelSlot.flag");
  @assert _Static_assert(offsetof(CarModelSlot, flag1) == 1, "CarModelSlot.flag1");
  @assert _Static_assert(offsetof(CarModelSlot, active) == 16, "CarModelSlot.active");
  @assert _Static_assert(offsetof(CarModelSlot, marker) == 17, "CarModelSlot.marker");
  @assert _Static_assert(offsetof(CarModelSlot, value) == 18, "CarModelSlot.value");
  @assert _Static_assert(offsetof(CarModelSlot, data) == 24, "CarModelSlot.data");
  @assert _Static_assert(offsetof(CarModelSlot, active) == offsetof(NlPalette, first), "CarModelSlot.active");
  @assert _Static_assert(offsetof(CarModelSlot, marker) == offsetof(NlPalette, last), "CarModelSlot.marker");
  @assert _Static_assert(offsetof(CarModelSlot, value) == offsetof(NlPalette, spare), "CarModelSlot.value");
  @assert _Static_assert(offsetof(CarModelSlot, data) == offsetof(NlPalette, colors), "CarModelSlot.data");
cdoc CarModelSlot . A slot is a palette record (NlPalette): the car's two scene nodes draw with it as their palette
cdoc+ CarModelSlot (car_paint_palette_build), first / last / spare / colors being active, marker, value and data; the slot keeps its flags in the first bytes of the
cdoc+ CarModelSlot record's name (the other name bytes are no state).
# (lane A2-P2) the table of car ids 0..51 starts at 0x8013FEE0. The three records before it (0x8013FE98..0x8013FEDF, "slots -3..-1") are no car
#   model slots: car ids are >= 0 (fe10_carfns2.c car = p * 13 + model, car_slots_shuffle_load.c i < 13). Slots -3 and -2 keep the record type
#   (fe_car_models_reset clears them, profile_slots_init keeps the record array in slot -2's data word); slot -1 is the language id (+0, s16),
#   ghost_group_size, race_over, cheat_mines_abort (+2..+7) and the button words of pads 0..3 (+8..+0x17, pad_cur).
# (lane model-d) The 52 bytes from 0x8013FE90 are one flag table, the ready flags of car ids 0..51 (car_model_slot_ready: car_paint_palette_build sets
#   flag `index`, fe_car_models_reset clears it), so "slots -3 and -2" are its bytes 8..51; the word after it (0x8013FEC4, slot -2's data word) is
#   the record array of profile_slots_init.
global profile_slot_records 0x8013FEC4 ptr
ptrglobal profile_slot_records PakEntry
global language_id 0x8013FEC8 s16
root car_model_slots 0x8013FEE0 CarModelSlot 52
#   tex_tlut_load (render/tex_tlut_load.c): a 36-byte texture record; first / last palette entry (bytes) and the palette table's address
#   word (a display-list address word: the table lies in a loaded resource and goes into G_SETTIMG as it is)
struct Texture36 36
  first 16 u8
  last  17 u8
  table 20 u32
#   wheel_surface_flags_update (physics/wheel_surface_flags_update.c): the effect-level curves, 28 bytes per channel from 0x80120EEC: five
#   s32 thresholds, then the two flag thresholds (floats). The state map has the first word and the two floats of each row only. The
#   state map's count of rows is 18 (other ports read later rows).
struct SurfaceCurve 28
  level   0 s32[5]
  first  20 f32
  second 24 f32
root surface_curves 0x80120EEC SurfaceCurve 18
#   carsetup (cars/carsetup.c): the pointer table of the car parameter records (13 car types at 0x80110D08, several types share a record),
#   the index table of the mode / type parameter (s8, 13 per mode, 0x8011128C up to 0x801112D0) and the three floats it selects from
struct CarSpecPtr 4
  spec 0 ptr CarSpec
root car_spec_table 0x80110D08 CarSpecPtr 13
struct CarParamIdx 68
  v 0 s8[68]
root car_param_idx 0x8011128C CarParamIdx 1
struct CarParamVals 12
  v 0 f32[3]
root car_param_vals 0x801112D0 CarParamVals 1
#   road_node_section_find (physics/road_node_section_find.c): the road graph's branch table, the one heap block of 30656 bytes (1916
#   branches of 16 bytes: type u8 +0, next s8 +1, nextPos u16 +2, prev s8 +4, ...) road_graph.branches points at; the block's size is fixed
#   by its allocation site (heap_80097798_30656, every observed base of the word lands in it). Kept as the bytes the road graph code reads
#   at record * 16 + offset.
#   Round 4 (U3, race/branch.c): the table is typed as its 1916 branch records of 16 bytes (RoadBranch, above; section +8 is the route section the node
#   belongs to, road_graph_link_build)
struct RoadBranchTable 30656
  b 0 RoadBranch[1916:16]
ptrfield road_graph_t 4 RoadBranchTable
# ---- lane r1-B7: bytes of existing blocks that the access trace never touched but the converted functions read or write.
# `extend BLOCK` adds members to a generated block (root name) or record type; N64 offsets inside the record; KIND[N:ES] is N elements ES bytes apart.
#   Controller Pak: the port record (772 bytes) holds 16 file entries of 40 bytes from +128: the size word of an entry at +12 (+140), a
#   'modified' byte at +5 (+133; replaces the generated byte raw_85, the byte of entry 0); the 256-entry halfword code table at pak+12
#   (pak_str_encode searches it; the generated block only has element 0)
#   a file entry's extension (4 bytes) and game name (16 bytes) as osPfsFileState writes them (the entry itself starts at +140 + 40 * file)
struct PakFileText 20
  ext_name  0 u8[4]
  game_name 4 u8[16]
extend paks
  file_size 140 s32[16:40]
  file_on   133 s8[16:40]
#   rest round 4, lane L04 (pak): the OSPfs the port record holds at +12 (status, id, label, version: the members osPfsInitPak sets that no session
#   touched; the queue, channel, directory and inode members are generated) and the name and extension of each file entry (OSPfsState +10 / +14),
#   so that pak_poll and the note functions copy the typed OSPfs / OSPfsState in and out of the record
  pfs_status 12 s32
  pfs_id     24 u8[32]
  pfs_label  56 u8[32]
  pfs_version 88 s32
  file_text 150 PakFileText[16:40]
extend pak
  char_table 12 u16[256]
#   the circuit-code bit buffer: code_bits_begin clears and the bit functions index at most 32 bytes (byte_count > 32 is refused)
extend code_bits_8012E618
  data 0 u8[32]
#   stunt score records (120 bytes): the per-trick counters prevcnt (+52) and hist (+72) are ten halfwords each; the generated block has one
extend stunt_scores
  prevcnt 52 s16[10]
  hist    72 s16[10]
#   high-score name table (game/frontend/name_table_find_or_add.c): 20 names of 13 bytes at 0x80151968 (ages: arr_80151A78), and the score
#   tables (12 records of 60 bytes: 3 x 5 name indexes, -1 = none)
struct HighName 13
  chars 0 u8[13]
root name_table 0x80151968 HighName 20 fixed
#   Controller Pak entry pool (game/save/pak_entry_alloc.c): 64 pointer slots at 0x8013F1F8, each bound to one of 64 entries of 44 bytes at 0x8013F390
#   (the entry fields are not touched by the allocator; the first word is a placeholder)
#   (round 4, B6: ghost_record_match) an entry of the ghost list at 0x80152028 (a ghost note the scan found, pak_note_scan): the first word is the next
#   list link (a PakEntrySlot), word +4 the note's handle, +8 / +9 two bytes compared with the track index and the byte at 0x80152570, +10 the
#   13-byte name, +24 / +28 two words.
struct PakEntry 44
  next    0  ptr PakEntrySlot
  note    4  ptr PakNoteHandle
  track   8  s8
  hhigh   9  u8
  name    10 u8[13]
  ident_a 24 s32
  ident_b 28 s32
#   (round 5, U2-ghost-slots: pak_ghost_compress, ghost_slot_bind, ghost_load_inflate, ghost_entry_images_release, pak_block_verify) the score (+32,
#   from the block header), the handle of the inflated samples (+36: a GhostDataHandle, cleared by pak_note_scan) and the handle of the entry's ghost
#   block (+40: a GhostHandle; pak_block_verify and the ghost slot code take the entry through its PakEntrySlot). Earlier lanes had +36 / +40 on
#   PakNote (image, bound): the records those functions walk are these entries, whose +4 is the note handle (PakNote.prev was the same word).
  samples 36 ptr GhostDataHandle
  score   32 f32
  image   40 ptr GhostHandle
#   (round 5, U3: pak_note_scan, pak_ghost_save use the same members: the entry's +32 is the best time the list is sorted by, +36 the samples handle
#   the scan zeroes, +40 the ghost block handle the scan copies the summary fields from and clears again)
root pak_entries 0x8013F390 PakEntry 64 fixed
struct PakEntrySlot 4
  entry 0 ptr PakEntry
root pak_entry_slots 0x8013F1F8 PakEntrySlot 64 fixed
#   ghost id lists (game/save/ghost_ref_replace.c): two list heads (the link records GhostRefA / GhostRefB left the model when the heads were
#   retargeted to ProfileRef and PakEntrySlot, lane S2B-S2)
#   (round 5: the head is the 16-byte list record the list routines take by address: the indirect and doubly flags, the count, the first and the last link;
#   profile_slots_init clears all of it)
struct GhostRefHeadA 16
  indirect 0 u8
  doubly   1 u8
  count    4 s32
  first    8 ptr ProfileRef ;;   /* the profile list: ProfileRef nodes, linked through their slot (slot->link) */
  last    12 ptr ProfileRef
struct GhostRefHeadB 16
  indirect 0 u8
  doubly   1 u8
  count    4 s32
  first    8 ptr PakEntrySlot ;;   /* the ghost list: entry slots, linked through their entry (entry->next) */
  last    12 ptr PakEntrySlot
root ghost_refs_a 0x8012E6D8 GhostRefHeadA 1
root ghost_refs_b 0x80152020 GhostRefHeadB 1
#   profile handles (game/save/profile_mode_get.c): a handle variable points at a slot record; the slot's link (+44) gives the slot whose first
#   word points at the profile data block; byte +71 of the block is the game mode. The chain is made of heap objects (no static block).
#   (round 3, U1: the profile setters of game/save and objects/profile_mode_set.c.) The data block is the pak note's image (0x810 bytes in the
#   file, the dirty bitmap after it): the controller configuration (checksum word +56, 11 bytes +60), the game mode +71, and the four mode
#   groups, each a checksum word followed by the bytes it covers: modes 0..3 +72 / +76 (16 bytes: track +76, car +77, view +79, option bytes
#   from +80), mode 6 +92 / +96 (12), mode 4 +108 / +112 (16), mode 5 +128 / +132 (8). A slot record (the owner object of a profile handle) is
#   the note handle of its file (+8), the profile name (+20, 13 bytes), a copy of the controller configuration (+33, 11 bytes) and the link
#   to the data's handle slot (+44); the data handle slot is read through the same type (its first word is the block).
struct ProfileBlock 2064
#   (round 3, U4) the pak note's header bytes (0..27: profile_init clears and sets byte +12), the general options (a checksum word at +28 and the
#   21 option bytes from +32; profile_option_get / profile_option_set), the bytes up to the controller checksum at +56 are the note's own. The
#   block is the whole note image, from +0 to +0x810
  head     0   u8[28]
  opt_sum  28  u32
  opts     32  u8[24]
  ctrl_sum 56  s32
  ctrl     60  u8[11]
  mode     71  u8
  sum_a    72  u32
  a        76  u8[16]
  sum_6    92  u32
  b6       96  u8[12]
  sum_4    108 u32
  b4       112 u8[16]
  sum_5    128 u32
  b5       132 u8[8]
#   the progress regions profile_progress_erase clears (and marks dirty): 1152 bytes at +140, 256 at +1292, 96 at +1548, 24 at +1644, 112 at +1668 and
#   the 76-byte race record at +1780 (race_record_begin clears it, then sets its fields)
  prog_a   140  u8[1152]
  prog_b   1292 u8[256]
  prog_c   1548 u8[96]
  prog_d   1644 u8[24]
  prog_e   1668 u8[112]
  rec      1780 u8[76]
#   (round 3, U4) the per-car set-up table: 13 records of 16 bytes up to the note's 0x810 bytes
  cars     1856 u8[208]
struct ProfileSlot 48
#   (round 5, U3) +0 is the pointer to a 4-byte cell: the next cell of the ghost list for a slot made by pak_ghost_entry_add (list_insert_before writes the link record's next there), the data
#   handle cell (ProfileData) for the four static slots (profile_slots_init); no converted code read it as the block it was typed as
  link 0  ptr ProfileRef
#   (rest L03) +4 is the left link of the slot tree that fe_records_list walks (the larger side is link)

#   (also L03) +4 is the left link of the slot tree that the SELECT PLAYERS and records screens walk (the larger side is link)
  left 4  ptr ProfileRef

  note 8  ptr PakNoteHandle
  w12  12 s32
  w16  16 s32
  name 20 u8[13]
  ctrl 33 u8[11]
  next 44 ptr ProfileData
#   (round 3, U4) the data handle a slot's link points at: the four static ones at 0x801392F0 and the one pak_note_load leaves in the note's
#   handle slot (a heap handle slot); its word is the block
struct ProfileData 4
  data 0 ptr ProfileBlock
struct ProfileRef 4
  slot 0 ptr ProfileSlot
#   the four profiles of the game (game/frontend/profile_slots_init.c): the handles at 0x80146150 (default_car[i]: a ProfileRef, its word is the
#   slot record), the slot records (48 bytes) at 0x801391F8, the data handles at 0x801392F0 and the bodies (2064 bytes) at 0x8013A028
#   (lane w6-oracle) default_car is an array of ProfileRef: the original's profile handle is one record type, whether a default_car entry or a node
#   of the profile list (fe_players stores list nodes into the player's handle and compares them with the list's nodes by address)
rootattr default_car | struct=ProfileRef ;;   /* the four profile handles of the game: ProfileRef cells, each holding its slot record */
#   the profile handle of a player record (+72): one of the four default_car entries (set on first use from the player's port) or a node of the
#   profile list (the SELECT PLAYERS screen)
ptrfield PlayerRec 72 ProfileRef
#   the listener node of a player record (+68, snd_listeners_init / snd_listeners_free / snd_listeners_update): the node snd_listener_add took from the free list as a
#   pointer; no listener is the pointer-only value of -1 (game/audio/snd_listener.h)
ptrfield PlayerRec 68 heap_800C84FC_320
root profile_slots 0x801391F8 ProfileSlot 4 fixed
root profile_data_refs 0x801392F0 ProfileData 4 fixed
root profile_bodies 0x8013A028 ProfileBlock 4 fixed
#   Controller Pak note pool (game/save/pak_system_init.c, pak_port_dirty_refresh.c, pak_note_link.c): 64 note handles of 4 bytes (a pointer to the
#   note record) at 0x80144C60 and 64 note records of 76 bytes at 0x80144DC0. A list links handles (indirect list: the handle's first word
#   points at the record, whose first two words are the next and previous handles; word +8 is the completion callback, a code address called
#   through the registry: pak_notes_close_all). The port of a note is byte +16, its file entry byte +17,
#   the enabled flag word +72. Lists: the free list at 0x801460E0 and the four port lists at 0x80144D60 (16 bytes each), same header.
struct PakNote 76
  next    0  ptr PakNoteHandle
  prev    4  ptr PakNoteHandle
  func    8  fn PakNoteFn
#   round 5, B3 (pak_poll): the word after the callback (cleared with it when a note is made), the one-character extension of the file name
#   (pak_str_decode writes four characters at +53 of the eight bytes from +52, the second is cleared when the first is set; the name decode
#   writes 16 characters from +18) and the image length in 256-byte pages
#   (round 5, U3: the word is also the second callback of a ghost note, 0x800949D4 = ghost_ref_replace, stored by pak_note_scan, pak_ghost_entry_add and pak_ghost_save)
  func_arg 12 fn PakNoteReplaceFn
  port    16 u8
  file    17 u8
  name    18 u8[18]
#   rest lane L04: +44 is the loaded note image (0 while only the directory entry is known; the records screen loads it before it reads the stats)
  image   44 u32
  ext_name 52 u8[8]
  length  64 u32
  pages   68 u32
  image_handle 72 ptr HandleSlot ;;   /* the heap handle of the note's image in RAM (heap_handle_alloc: the file bytes, then the dirty bitmap); NULL: none loaded */
struct PakNoteHandle 4
  note 0 ptr PakNote
root pak_note_handles 0x80144C60 PakNoteHandle 64 fixed
root pak_notes 0x80144DC0 PakNote 64 fixed
extend pak_note_lists
  indirect 0 u8
  head     8 ptr PakNoteHandle
  tail     12 ptr PakNoteHandle
extend pak_801460E0
  indirect 0 u8
  doubly   1 u8
  count    4 s32
  head     8 ptr PakNoteHandle
  tail     12 ptr PakNoteHandle
#   the 41 option bytes at 0x80146108 (options_defaults_init fills all of them): the bytes no session touched (byte 17 is the global unk_80146119)
#   the count word of the active voice entity list (+4): voice_play_3d inserts into it with list_insert_before's counting (r2-B2)
extend voice_entity_active_list
  count 4 u32
extend options
  unk_19 25 s8
  unk_1A 26 s8
  unk_1D 29 s8
  unk_1E 30 s8
  unk_21 33 s8
  unk_24 36 s8
  unk_28 40 s8
#   resource slots (20 bytes, 64 of them: lang_res_swap clears and retypes one; player_state_get reads the state byte, player_coin_count and
#   player_cleanup_slots reach the others through res_slot_find): the generated members of the block plus bytes +0, +1 (loaded), +4 (mode) and +6
#   (type), which the state map had under the track record or under blocks over the same bytes. Names of the state map
#   (arr_80156D38[i].loaded .active .mode .sub .type .p0C .w10); +3 and +8 are the access trace's.
struct ResSlot 20
  f0       0  s8
  loaded   1  s8
  active   2  u8
  loaded_3 3  s8
  mode     4  u8
  sub      5  s8
  type     6  u8
  unk_8    8  u32
  p0C      12 u32
  w10      16 u32
root arr_80156D38 0x80156D38 ResSlot 64 fixed
#   the extra-cars halfword (options_defaults_init copies the option byte here): the state map splits it over two blocks by width
global unk_80142724 0x80142724 s16
#   (car_slot_nodes_init: the per-car record of 64 bytes at 0x80139320 is element `car` of car_part_slots; unk_18 is the word at +24)
#   screen background point lists (game/frontend/screen_point_lists_scroll.c): four list pointers at 0x80114628; a list is a count (+0) and
#   20-byte points (x, y halfwords at +0 / +2 of a point, from +20; four points at most: the copies in the velocity row hold four, and the next list starts 88 bytes on); the screen size record pointer at 0x80114638 (width +16, height +18); 16 velocity
#   rows of 56 bytes from 0x80114264 (dx +16, dy +20, four x copies +24, four y copies +40; row = (players - 1) * 4 + slot); a done flag
#   per player count at 0x8011463C
struct PointList 88
  count     0  s16
  flags     2  u16
  parameter 4  u16
  z         6  s16
  vx        8  f32[4:20]
  vy        12 f32[4:20]
  vz        16 f32[4:20]
  x         20 s16[4:20]
  y         22 s16[4:20]
  color     24 u32[4:20]
struct PointListSlot 4
  list 0 ptr PolyRecord
root point_lists 0x80114628 PointListSlot 4 fixed
struct ScreenDims 20
  width  16 u16
  height 18 u16
struct ScreenDimsRef 4
  dims 0 ptr ScreenDims
root point_scroll_dims 0x80114638 ScreenDimsRef 1
struct ScrollPoint 56
  rect 0 f32[4]
  dx 16 f32
  dy 20 f32
  xs 24 f32[4]
  ys 40 f32[4]
root scroll_points 0x80114264 ScrollPoint 16 fixed
array scroll_done 0x8011463C s32 4
#   the language name table the lang_res_swap reload fills (six words of a loaded block in the sessions' layout)
#   text state (the text_* functions): the character-to-glyph table is 256 halfwords at text+0xF8 (the generated block holds the first one)
extend text
  char_to_glyph 248 s16[256]
#   (round 3, text_font_tables_refresh) the page texture addresses of the font: one word per texture of the font file (1 in the game; the table is 4 words)
  page_tex 160 ptr[4] NlTexture
# ---- integration of lane r1-B8 (game/input/pad_homes.h): the per-pad controller tables, whole. The state map cuts each four-element table where a
# larger block overlaps it (element 0 and elements 1..3 were members of different globals).
#   current buttons of the four pads (a word each), written only by pad_process (access trace: 0x800E7134 is the only writer of
#   0x8013FED0..0x8013FEDF in the 22 sessions; car_model_slot_init never writes slot -1, car ids are >= 0).
struct PadWord 4
  buttons 0 u32
root pad_cur 0x8013FED0 PadWord 4 fixed
#   the scan's controller word of each pad (the generated root p1_cur had pad 0 only; blocks over the other pads' words kept them)
array p1_cur_words 0x80156978 u32 4 fixed
#   stick of each pad: X and Y floats, 8 bytes a pad
struct PadStick 8
  x 0 f32
  y 4 f32
root pad_sticks 0x80140620 PadStick 4
#   stick axes as the pad scan leaves them: horizontal and vertical floats, 8 bytes a pad
struct PadAxis 8
  h 0 f32
  v 4 f32
root pad_axes 0x80156958 PadAxis 4
# ---- U2-types-model, part 5: the language text.
# The text context lang_text_parse fills (0x8017A4E0, 40 bytes; game/frontend/lang_text_parse.c) and the data block it parses: the language
# resource, read into the heap block that res_slot_data_get(unk_80140AF0) names (heap record heap_80097798_12864 at 0x8019D4E0: the resource
# data starts 0x20 bytes into it). The data is a byte stream (u32 counts, u16 / u32 tables, text) that lang_text_parse relocates in place,
# so the block is bytes (the biggest language the sessions load ends at 0x801A0758, 12888 bytes: the array is 12896): every byte of it has a home, which is what a replay of the loader callees (res_slot_activate writes the whole
# resource) needs. Table pointers are into that byte run.
struct LangText 40
  count0   0 u16
  strs     4 ptr
  count1   8 u16
  count2  10 u16
  header  12 ptr
  strings 16 ptr
  count3  20 u16
  count4  22 u16
  count5  24 u16
  data3   28 ptr
  data4   32 ptr
  ptrs5   36 ptr
root lang_text 0x8017A4E0 LangText 1
array lang_data 0x8019D500 u8 12896

# ---- U2-types-model, part 4: members for the units whose literal address had none.
# xform_alloc (game/render/xform_alloc.c): the transform pool at 0x8015F740, 48-byte records: the 3x3 matrix (mat3_copy writes 9 floats,
# +0..+35), the position +36..+44; the count of records in use and its high-water mark. 131 records: index 130 is the highest
# any session reaches (xform_peak in the recorded calls; trace evidence, not a loader fact). scene_reset zeroes the count.
struct Xform 48
  m     0 f32[9]
  pos_x 36 f32
  pos_y 40 f32
  pos_z 44 f32
root xform_pool 0x8015F740 Xform 150
global xform_count 0x80156BAC s32
global xform_peak 0x80156BD0 s32
# scene_reset stores the address 0x8011EA18 in the layer table (arr_80140640[6].handle, and race_load stores it at unk_801403DC.unk_2DC):
# the default viewport record, 24 bytes before the viewport words at 0x8011EA30 (viewport_fullscreen_set writes it). No port reads a member
# of it, only its address is taken; the words are named by position.
struct ViewRecord 24
  w 0 u32[6]
root default_view 0x8011EA18 ViewRecord 1
# scene_reset and race_load store the default viewport's address at 0x801406B8 (the state map calls it element 6 of the layer table at
# 0x80140640, whose elements are 20 bytes; the model has it as the word unk_801403DC.unk_2DC, the other bytes of that element are not state): the
# word is a pointer to the viewport record
global viewport_ptr 0x801406B8 ptr
ptrglobal viewport_ptr ViewRecord

# ---- U2-types-model, part 2: the pointee of the global pointer words typed from the trace.
# (integration: data_lookup.macro_result / curve_result, snd_buffers.listener / voice_manager and text.bank / text.glyphs are not typed here: the
#  converted code of lanes B1 / B4 / B7 holds them as N64 address words)
# Each line is a ptrfield (a member of a state struct that types.h declared u32) or a ptrglobal (a global pointer word, a root of kind ptr). The
# pointee is the record type that took all the observed bases of the word in the 22 sessions (pointer_types_extra.tsv; the share is in the comment).
ptrfield hw_t 712 AudioBlock   # hw.sfd_current 0x800382D0: 140832/140832 of the observed bases were the 7744-byte command buffer (trace); round 3 types it AudioBlock (below)
ptrglobal unk_80114638 heap_80097798_285280   # 0x80114638: 1206856/1206856 of the observed bases in heap_80097798_285280 (trace)
ptrfield ghost_8012E6F8_t 0 heap_800CDEEC_160   # ghost_8012E6F8.slot_table 0x8012E6F8: 352/352 of the observed bases in heap_800CDEEC_160 (trace)
ptrglobal venue_scene_records heap_80097798_1194272   # 0x801392D0: 1738/1738 of the observed bases in heap_80097798_1194272 (trace)
ptrfield snd_voices_t 0 heap_800A4CB8_384   # snd_voices.table 0x80144C48: 1259323/1259323 of the observed bases in heap_800A4CB8_384 (trace)
ptrfield level_t 80 heap_80097798_17056   # level.placement_keys 0x801497C0: 242606/281381 of the observed bases in heap_80097798_17056 (trace)
# 0x801407F4 (stunt_rules.route_pts): the pointee has no native struct (heap_80097798_4896: the sessions' accesses through the word name no
# member); the block is the route point list, 4896 bytes. Round 4 (U3, cars/respawn_node_select.c): typed as its 816 points of 6 bytes
#   (G8, 1039f809c: sized for 2048 route points, the side path lists follow the main path in one block)
struct RoutePtsBlock 12288
  pts 0 RoadPoint[2048:6]
ptrglobal route_pts RoutePtsBlock
# 0x801526F0: the word right after the four chase_cam[] floats (0x801526E0..0x801526EF; the state map's array of 6 had grown over it): the
# pointee is the 351456-byte heap block (heap_80097798_351456) that took all the observed bases
global chase_cam_target 0x801526F0 ptr
ptrglobal chase_cam_target heap_80097798_351456

# ---- U2-types-model, part 2, the pointer words with no trace evidence: the pointee decided from the code that uses the word.
#   tail 0x80038354: the other end of the sample cache's line list whose head (0x80038358) the trace types as heap_8010FC80_6144
#   (hw_sample_cache_resolve.c moves nodes between the two, node links next_node / prev_node)
#   heap_8010FC80_6144.next_node (+0): the node's other link, same type (hw_sample_cache_resolve.c, unlink / move to front)
ptrfield heap_8010FC80_6144 0 heap_8010FC80_6144
#   heap_800CA3B4_89056.next (+4): this record type is the heap block header at the places heap_compact.c reads it (Block.next at +4,
#   written as `STR(heap_800CA3B4_89056, tail, next, ...)` and `cursor + 4 /*Block.next*/` in the same statement): the pointee is Block
ptrfield heap_800CA3B4_89056 4 Block
#   a 3x3 matrix, the pointee of the matrix argument car_orient_on_path.m (nine floats: matrix_heading and the stores m[0], m[5], ...)
struct Mat3x3 36
  m 0 f32[9]

# ---- U2-types-model, part 1: where a sample's bytes come from (game/native/loaders/nl_samplebank.h; design_decisions.tsv: cart-address,
# region-mask).  A SampleSource is a value, not an address: kind (SRC_BANK 1 / SRC_STREAM 2 / SRC_RESIDENT 3 / SRC_NONE 0), the byte offset in
# the sample bank, the length.  SampleBank is the resource handle of the bank (resource id 9, the loader's NlSamples extent) with the cartridge
# offset it starts at (audio_init stores 0x39B40).  Neither is an N64 record: they are native-only types, so the sizes are the native ones; the
# state words that hold a source (the sample directory's data word, the codebook and sample cache tags) stay u32 words the serializer maps
# byte for byte, and nl_sample_source_from_word / _to_word are the only code that reads the segment nibble.
struct SampleSource 12
  kind   0 u8
  offset 4 u32
  length 8 u32
struct SampleBank 12
  rom_base 0 u32
  size     4 u32
  bytes    8 ptr

# music_start (game/audio/music_start.c) indexes the song table at 0x8011F070 (4-byte rows, the sound group id at +2) by song number (the songs
# are resources 10..21: 12 rows) and audio_init walks rows 12..15 (0x8011F0A0..0x8011F0AF) for the four sample groups: 16 rows. The state map
# had the first six rows as an array and the rest as words of other blocks (music.group_id, unk_8011F092.unk_10[]); the spec root takes those bytes.
struct SongRow 4
  unk_0    0 u16
  group_id 2 u16
root song_table 0x8011F070 SongRow 16

#   recs 0x8003802C: the PI DMA request list, 12-byte requests {length +0, source (ROM address) +4, destination (RAM) +8}; nrec (0x80038028) counts
#   them (hw_codebook_fetch.c: recs + nrec * 12, +4 the id, +0 0x100, +8 the buffer; hw_sample_cache_resolve.c DMA_ENTRY)
struct PiRequest 12
  length 0 u32
  src    4 u32
  dst    8 u32

# ---- U2-types-model part 2b: pointee decisions for global pointer words with no trace evidence, read off the code that uses them.
# A pointer to a scalar is `ptrfield TYPE OFFSET u16` / `ptrglobal NAME u16` (the C type pointed to; the serializer makes no object for it).
#   0x80116FE4 code_symbols.chars: the symbol table the code string encoder indexes by byte (code_string_encode.c, fe10_ptcir.c)
ptrfield code_symbols_t 0 u8
#   0x801391F0 freelist: the head of the effect node free list (effect_node_free.c: head->next); the pool is effect_node_pool
ptrglobal freelist EffectNode
#   0x801409E8 (unk_801409E8 +0): the track vertex table, 6-byte elements of three s16 (track_bounds_compute.c: vertex = base + i * 6)
# (r2-U3) the track vertex table pointer (was ptrfield unk_801409E8_t 0 s16): impact_scrape_state (0x80140A08) takes the rest of the block,
# so the pointer is a word of its own
global track_vertex_table 0x801409E8 ptr
ptrglobal track_vertex_table s16
#   0x80156948 checkword's static match pointer: a byte of the word being matched (checkword.c)
global checkword_match 0x80156948 ptr
ptrglobal checkword_match u8
#   (rest5 L09) checkword's other two static locals: the word being matched (a byte string, the pointer the call was given) and the skip counter of the match scan
global checkword_word 0x80156940 ptr
ptrglobal checkword_word u8
global checkword_skip 0x80156950 s16
#   0x8015B250 gfx_frame.block: the frame's display list block, addressed by byte offsets (+640 lookats, +40128 the command area: frame_task_submit.c)
ptrfield gfx_frame_t 0 u8
# display list cursors: the next command word pair (gfx2p, gfxp, the list pointers of scene_walk.c) -- 8-byte commands {w0, w1}
struct GfxCmd 8
  w0 0 u32
  w1 4 u32
ptrglobal gfx2p GfxCmd
ptrglobal gfxp GfxCmd
#   0x80161430: the command scene_walk patches once it knows how many commands a pushed branch holds (the address of the command after the two it emitted);
#   non-NULL also makes the palette load repeat (tex_tlut_load)
global dl_patch 0x80161430 ptr
ptrglobal dl_patch GfxCmd
#   0x80161434: the vertex array render_view.c writes (16-byte vertices: the object-space position is three s16 at +0, the texture coordinates two s16 at +8, the colour four bytes at +12)
struct VtxRec 16
  ob 0 s16[3]
  flag 6 u16
  tc 8 s16[2]
  color 12 u8[4]
global vtx_cursor 0x80161434 ptr
ptrglobal vtx_cursor VtxRec
#   0x801497F8 g_polys: the collision polygons (track_collision.h, trk_poly_test.c): type +0, vertex count +2, the 3x3 s16 matrix +4, vertex index offset +22
struct CollPoly 24
  type 0 u16
  cnt  2 u16
  body 4 s16[9]
  off 22 s16
ptrglobal g_polys CollPoly
#   0x80149770 level.object_tree: the object tree, 28-byte nodes (race_car_object_hit_test.c)
struct ObjTreeNode 28
  flags  3 u8
  minx   4 f32
  maxx   8 f32
  minz  12 f32
  maxz  16 f32
  count 20 u16
  first 22 u16
  child2 24 u16
  child3 26 u16
ptrfield level_t 0 ObjTreeNode
#   0x801526DC (unk_801526D8 +4) the road header: six u16 counts, the tables follow it 16 bytes on (road_tables_init.c)
struct RoadHeader 16
  count 0 u16[6]
ptrfield unk_801526D8_t 4 RoadHeader
#   0x80150F38 movcoll_bodies: the moving-collision body table (ai_moving_body_slow_factor.c, movcoll_body_set.c, car_object_collide.c): see MovcollBody below
# ---- lane r1-U5-pointers-audio-core
#   a SoundMacro command: two big-endian words (the loader's words, as host u32 here). The per-opcode views (which bytes mean what) are
#   bit lanes of the two words, written out in each synth_mcmd_* function; the stream is an array of these 8-byte commands
#   (VoiceState.macro_cursor walks it).
struct MacroCommand 8
  word0 0 u32
  word1 4 u32
#   semitone ratio table of synth_mcmd_set_pitch: 13 u16 entries (0x8002D460 .. 0x8002D47A), table[i] ~ 4096 * 2^(i / 12), read from the game's data
array synth_pitch_ratio 0x8002D460 u16 13
# ---- lane U6-pointers-game-opaque
# The scene-node pool: the trace-based count (61) is the highest node the access trace saw; the sessions of the recorded cases reach
# node 219 (scene_node_tex_set, 22 sessions). The pool starts at 0x8012E700, 68 bytes per node, and cannot run into the profile
# record at 0x8013A028 (ghost_8012E6F8_t +0xB930): (0x8013A028 - 0x8012E700) / 68 = 696.
root models 0x8012E700 ModelRec 696

# 2D UI display list (game/frontend/ui_*.c, game/render/draw_tex_rect.c): two 19200-byte command buffers at 0x80124FE8 (index
# arr_8012E690[4].x), 8 bytes per command; the write cursor gfx2p (0x80149438) points into them. Names: the command words are w0 / w1
# (the .words/.w0/.w1 hints of the ported code).
root dl_buffers 0x80124FE8 GfxCmd 4800
# The 2D state words next to the cursor. The state map names the bytes of other tables there (routes[4].numPoints, team_table[4], ...:
# the access trace merged unrelated accesses); the ported code uses them as: draw flags (bit 0x10 / 0x20 / 0x8000 ...), the clip
# rectangle (0 .. width - 1, 0 .. height - 1: ui_dl_begin), the primitive depth, and the image whose palette was loaded last.
global ui_draw_flags 0x8012E608 u32
global ui_clip_x0 0x8012E60C s32
global ui_clip_x1 0x8012E610 s32
global ui_clip_y0 0x8012E668 s32
global ui_clip_y1 0x8012E674 s32
global ui_prim_depth 0x8012E67A s16
global ui_palette_img 0x8012E6D0 ptr
global unk_8012E680 0x8012E680 s32
global unk_8012E684 0x8012E684 u32
global unk_8012E688 0x8012E688 s64
# 0x8012E6C0: the index of the command buffer being built. ui_dl_begin adds 1 (the ported code reads it as track_render[38872].depth) and
# sets it to 0 when it reaches 2; the buffer is 0x80124FE8 + 19200 * index (ui_dl_end). No member in the state map covers it.
global ui_dl_index 0x8012E6C0 s32

# The speedometer position table (game/hud/hud_speed_bg_anim.c): x and y of the speed background of player `idx` when `n` players race, at
# 0x80115A48 + n * 32 + idx * 8 (four players per group, group n = 1 .. 4 for the player count). Group 0 of that formula (0x80115A48 .. 0x80115A68)
# is not a group: it is the last 32 bytes of the debug HUD blit descriptor at 0x80115A44 (race_hud_debug_blit, lane L21), so the table is the 16 entries
# from 0x80115A68 and the flat entry is (n - 1) * 4 + idx.
struct SpeedoSlot 8
  x 0 s32
  y 4 s32
root speedo_pos 0x80115A68 SpeedoSlot 16

# ---- round 2, batch B1 (game/audio/audio_options_anim.c, game/audio/musyx/hw_ai_thread.c)
#   The 64-byte records of the audio options screen (rows 0..7, the selector as row 8 inside audio_options): the 3x3 matrix at +12 is handled by
#   the matrix callees (memcpy from the identity, mat3_tilt_x, mat3_turn_z, mat3_scale) and drawn from; no member covered it.
extend arr_801102B4
  mat 12 f32[9]
extend audio_options
  selector_mat 6 f32[9]
#   0x801543D0: the selector's movement speed (units per second), kept between frames by audio_options_anim. Name: the unnamed-state convention.
global unk_801543D0 0x801543D0 f32
#   the AI ring buffer table (hw_ai_thread): 24 buffer addresses from 0x80038228 (hw.ai_buffer0 is the first), the playing index follows at
#   0x80038288. The state map has the first word as a member of `hw` and the rest in the OSMesgQueue block next to it.
root ai_buffers 0x80038228 ai_buffers_t 24 fixed

# The VIDEO options screen records (video_options_draw, round 2 B3; video_options_screen_setup, B6): see VideoNode below (rows 0..7 the
# four buttons' left and right copies, 8 the cursor; the turn angle is at +8).
# The two texture names the screen looks up (rodata, 16 bytes each: "BUTTON_SELECT" and "BUTTON"; the callee reads them by address).
# (a plain 24-byte run: the second name's 16 bytes would run over the palette array at 0x801226C0; "BUTTON" is at +16)
array button_names 0x801226A8 u8 24 fixed
# ---- lane r2-B4
#   tire_force_calc (camera/tire_force_calc.c): the four per-tire basis matrices of the car (3x3 floats, 36 bytes apart, 0x178 .. 0x207: the tire
#   rotation into the world, the caller passes car + 0x178 + 36 * tire), the two CarTuning floats it scales by (members of the struct CarTuning above), and two ROM float tables:
#   the surface scale (row = car category * 12, column = tune type * 4: 6 rows of 3) and the gear scale (row = transmission type * 24, column =
#   gear * 4: 7 rows of 6)
field Car 0x178 f32 tire_uv_0
field Car 0x17C f32 tire_uv_1
field Car 0x180 f32 tire_uv_2
field Car 0x184 f32 tire_uv_3
field Car 0x188 f32 tire_uv_4
field Car 0x18C f32 tire_uv_5
field Car 0x190 f32 tire_uv_6
field Car 0x194 f32 tire_uv_7
field Car 0x198 f32 tire_uv_8
field Car 0x19C f32 tire_uv_9
field Car 0x1A0 f32 tire_uv_10
field Car 0x1A4 f32 tire_uv_11
field Car 0x1A8 f32 tire_uv_12
field Car 0x1AC f32 tire_uv_13
field Car 0x1B0 f32 tire_uv_14
field Car 0x1B4 f32 tire_uv_15
field Car 0x1B8 f32 tire_uv_16
field Car 0x1BC f32 tire_uv_17
field Car 0x1C0 f32 tire_uv_18
field Car 0x1C4 f32 tire_uv_19
field Car 0x1C8 f32 tire_uv_20
field Car 0x1CC f32 tire_uv_21
field Car 0x1D0 f32 tire_uv_22
field Car 0x1D4 f32 tire_uv_23
field Car 0x1D8 f32 tire_uv_24
field Car 0x1DC f32 tire_uv_25
field Car 0x1E0 f32 tire_uv_26
field Car 0x1E4 f32 tire_uv_27
field Car 0x1E8 f32 tire_uv_28
field Car 0x1EC f32 tire_uv_29
field Car 0x1F0 f32 tire_uv_30
field Car 0x1F4 f32 tire_uv_31
field Car 0x1F8 f32 tire_uv_32
field Car 0x1FC f32 tire_uv_33
field Car 0x200 f32 tire_uv_34
field Car 0x204 f32 tire_uv_35
struct TireScaleRow 12
  k 0 f32[3]
root tire_scale 0x80111130 TireScaleRow 6
struct GearScaleRow 24
  k 0 f32[6]
root tire_gear_scale 0x80110F80 GearScaleRow 7
#   view_fog_update (camera/view_fog_update.c): the per-player-count tables the original indexes with num_humans * 8 + sel * 2 (s16: the fog
#   distance at 0x8011E7F0, the near clip at 0x8011E810, which is the same run of words: row 4 of the first is row 0 of the second) and
#   num_humans * 16 + sel * 4 (f32: the fog value at 0x8011E7A8, ends where the s16 run begins), and the per-track fog region lists:
#   fog_region_tab[track] points at a list of 12-byte regions (x, z, radius, near clip, far clip, fog: s16 each) ended by a zero radius, here at most 32
#   (the retail data holds only null pointers there)
struct ViewClipTab 72
  w 0 s16[36]
root view_clip_tab 0x8011E7F0 ViewClipTab 1
struct ViewFogTab 72
  f 0 f32[18]
root view_fog_tab 0x8011E7A8 ViewFogTab 1
struct FogRegionList 384
  x 0 s16[32:12]
  z 2 s16[32:12]
  radius 4 s16[32:12]
  near_clip 6 s16[32:12]
  far_clip 8 s16[32:12]
  fog 10 s16[32:12]
struct FogRegionTab 60
  list 0 ptr[15] FogRegionList
root fog_region_tab 0x8011E76C FogRegionTab 1
# ---- lane r2-B4: attract_state_run (physics/attract_state_run.c): attract_blit is the handle of the attract element (a Blit)
global attract_blit 0x80114150 ptr
ptrglobal attract_blit Blit
# ---- lane r2-B4: init_road (physics/init_road.c): the Car words the access trace did not show (the callees read them): the last body corner
#   positions (+676, four 3-vectors), the start position (+1748) and the start orientation (+1760)
field Car 676 f32 lastBODYRWR_0
field Car 680 f32 lastBODYRWR_1
field Car 684 f32 lastBODYRWR_2
field Car 688 f32 lastBODYRWR_3
field Car 692 f32 lastBODYRWR_4
field Car 696 f32 lastBODYRWR_5
field Car 700 f32 lastBODYRWR_6
field Car 704 f32 lastBODYRWR_7
field Car 708 f32 lastBODYRWR_8
field Car 712 f32 lastBODYRWR_9
field Car 716 f32 lastBODYRWR_10
field Car 720 f32 lastBODYRWR_11
field Car 1760 f32 inituv_0
field Car 1764 f32 inituv_1
field Car 1768 f32 inituv_2
field Car 1772 f32 inituv_3
field Car 1776 f32 inituv_4
field Car 1780 f32 inituv_5
field Car 1784 f32 inituv_6
field Car 1788 f32 inituv_7
field Car 1792 f32 inituv_8
#   the tire corner vectors of a CarSpec are 3-vectors at +0x70 + 12 * i (tire_pos_x, tire_pos_y, tire_positions = z) and the other three road boost halfwords
field Car 1574 s16 roadboost_1
field Car 1576 s16 roadboost_2
field Car 1578 s16 roadboost_3
# ---- lane r2-B4: movcoll_rotate (physics/movcoll_rotate.c): the vertex table g_verts holds 8-byte records (position: three s16 in 1/32 units
#   without the fraction, frac: the three 5-bit fractions packed in a u16)
struct CollVert 8
  pos 0 s16[3]
  frac 6 u16
ptrglobal g_verts CollVert
# ---- lane r2-B4: venue_ids_init_and_spawn (physics/venue_ids_init_and_spawn.c)
#   (the two cheat bytes g_cheats.cone_mines / car_mines are cheats_8013FECC.cone_mines / car_mines, 0x8013FECC; round 3 B4 removed the globals
#   cone_mines / car_mines this block declared at 0x8014FECC, which is a level-object record, and venue_ids_init_and_spawn reads the real ones)
#   the run of string handles the venue id tables read, 0x8011AF90 .. 0x8011B370 (248 words: four tables of 59, 8, 12 and 150 names); the venue ids at
#   0x801427C0 are 386 halfwords (texframes: the first 157 are the car model ids, the rest the venue ones)
count arr_8011AF90 248
# ---- lane r2-B4: hud_place_counter_draw (race/hud_place_counter_draw.c): the layout table of the place counters, 32 words at 0x80115CA8:
#   (x, y) of the counter of player p of n players at word n * 8 + p * 2 - 8
struct PlaceLayout 128
  w 0 s32[32]
root place_layout 0x80115CA8 PlaceLayout 1
# ---- lane r2-B5 (objects/car_anim_slot_update.c): the pose record a game car points at (CarData +896: the player's input record, whose stick x
#      is the f32 at +16). The two side records of a car (24 bytes from +668) are slots 16 and 17 of its slot table: their flag word is
#      CarSlot.flags
ptrfield CarData 896 PlayerRec
# ---- lane r2-B5 (cars/update_resurrecting_car.c): the respawn flight of a car model: the start and end orientation quaternions (+0x69C, +0x6AC),
#      the position it flies from (+0x6D4) and the third coordinate of the waypoint table (12 bytes per node from 0x80161450; the generated
#      block has x and y only)
extend cars
  wheel_basis 0x310 f32[36]
  quat_start 0x69C f32[4]
  quat_end   0x6AC f32[4]
  init_pos   0x6D4 f32[3]
extend resurrect_nodes
  pos 0 f32[3]
# ---- round 4, U3 (crash/crash_effect.c): the trail points of a car (24 bytes from 0x8013C098: the type 6 point at +0, the type 7 point at +12; the
#      generated block has the first only) and the exhaust alpha of each car (one byte per car from 0x8013A020)
extend arr_8013C098
  trail_b 12 f32[3]
array crash_fx_alpha 0x8013A020 u8 6 fixed
# ---- lane r2-B5 (cars/update_game_data.c): the tire position (x, y, z) of each of the four tires in the car spec: x and y are the members above,
#      z is tire_positions (the three floats of tire j are at +0x70 + 12 * j); the roll / pitch curves of the car bodies: three records of nine
#      floats (the body class of a car type picks one through body_force_curve)
struct BodyCurve 36
  v 0 f32[9]
root body_curves 0x801114F4 BodyCurve 3
ptrfield body_force_curve_t 0 BodyCurve
# ---- round 2, batch B6 (game/hud/Animate*.c, game/objects/view_*.c, video_options_screen_setup.c ...)
# The view record (152 bytes, game/objects/view_records_update.c): the matrix copy at +48 (nine floats; the generated record only has the four
# elements the update negates) and the previous position at +84 (mirror_x / y / z of the generated record).
extend views
  rot_30 48 f32[9]
#   the angle / velocity vector a spinning object's data word (TexAnimModel.data) points at (object_rotate_*_update, track_prop_car_match_update)
struct AngleVec 12
  v 0 f32[3]
#   the object whose note image pak_note_image_release frees (callers pass the address of a word that holds the object's address): the image pointer
#   at +8 and the word at +44 that says an image is attached (cleared after the free)
struct PakImageObj 48
  image  8 ptr PakNoteHandle
  linked 44 s32
# The HUD anchor tables (game/hud/Animate*.c, hud_time_remaining_clock.c): ROM data read as `base + (players - 1) * 32 + slot * 8` (x at +0, y at +4):
# four rows (one per player count) of four x / y pairs. The state map has the few elements the sessions read, scattered over other blocks.
struct HudAnchorRow 32
  x 0 s32[4:8]
  y 4 s32[4:8]
root radar_anchor 0x80116028 HudAnchorRow 4 fixed
root tach_anchor 0x80115B68 HudAnchorRow 4 fixed
root wrong_way_anchor 0x80115F28 HudAnchorRow 4 fixed
# ... and the tables of one x / y pair per player count (`base + (players - 1) * 8`): the track-map origin of AnimateDot and the clock position
struct HudXY 8
  x 0 s32
  y 4 s32
root map_origin 0x801160A8 HudXY 4 fixed
root clock_anchor 0x80115C68 HudXY 4 fixed
# the width and height of the radar blit, recorded by AnimateRadar and read by AnimateTraffic
global radar_w 0x8011617C s32
global radar_h 0x80116180 s32
# the start times of the wrong-way warnings (AnimateWrongWay): one f32 per player from 0x801543B8 (the generated block has the first)
extend track_801527A4
  wrong_way_time 7188 f32[4]
# The effect entities (game/hud/car_effect_entities_update.c, physics/effect_entity_pool_init.c): 100 records of 88 bytes at 0x8013C378, the pool
# header at 0x8013F1E0 (+0 doubly-linked flag, +16 the active list, +20 the free list; +4 count, +8 record size, +12 memory). The first word of a
# record links the list (the pool walks backwards: the active head is the newest). `handle` is a scene-node handle word, `index` its low half.
struct EffectEntity 88
  next      0 ptr EffectEntity
  matrix    4 f32[9]
  position  40 f32[3]
  handle    52 s32
  handle_hi 52 s16
  index     54 s16
  life      60 f32
  timer     64 f32
  velocity  68 f32[3]
  flags     80 u32
  car       84 s16
  frame     86 s16
root effect_entities 0x8013C378 EffectEntity 100 fixed
struct EntityPool 24
  doubly 0 u8
  count  4 s32
  size   8 s32
  mem    12 ptr
  active 16 ptr EffectEntity
  free   20 ptr EffectEntity
global entity_pool 0x8013F1E0 EntityPool
# (the animation frames of the dust puffs, two rows of nine halfwords from 0x80142948, are texframes[196 .. 213]: the same halfwords of the id table)
# view_frame_quads_create (round 2, B6): the flag words of the frame quads, `(players - 1) * 4 + view`: 16 words from 0x801145E4 (the original reads
# `players * 4 + view` from 0x801145D4; its first four words, players 0, are the last row's ys of scroll_points and no player count reaches them) and
# the four parameter bytes copied into the quads' frame (ROM data at 0x8011464C).
array frame_quad_flags 0x801145E4 u32 16 fixed
global frame_quad_param 0x8011464C u32
# video_options_screen_setup (round 2, B6): the 12 node records of the video options panel, 64 bytes from 0x8011A994: +0 kind (index of the record
# name table at 0x8011A970), +4 scene node (-1: none), +12 a 3x3 matrix (36 bytes), +48 position (x, y, z).
struct VideoNode 64
  kind 0  s32
  node 4  s32
  ang  8  f32
  mat  12 f32[9]
  pos  48 f32[3]
root video_nodes 0x8011A994 VideoNode 12 fixed
# ---- round 2, batch B7: the HUD position tables and per-player tables of the blit callbacks (game/hud/hud_crossbones_anim.c,
# hud_elapsed_bg_anim.c, hud_laptime_box_anim.c, hud_laptime_popup_anim.c, hud_odometer_anim.c, hud_icons_task.c).
#   Position tables, x and y (s32) of an element for the player count n (1 .. 4) and player p: the entry (n - 1) * 4 + p of the table
#   at the base given (the same layout as speedo_pos above, where the base is one group earlier). The state map has only the entries a session drew.
root crossbones_pos 0x801160C8 SpeedoSlot 16 fixed
root odometer_pos 0x80115AE8 SpeedoSlot 16 fixed
root laptime_pos 0x80115EA8 SpeedoSlot 16 fixed
#   the elapsed-time background: one entry per player count (n - 1), 8 bytes
root elapsed_bg_pos 0x80115C88 SpeedoSlot 4 fixed
#   the lap-time popup timers (seconds left of the popup of player p) at 0x80142740
array laptime_timer 0x80142740 f32 4 fixed
#   the lap-time box fade colours: the blit image word of player p points at record p (4 bytes, the alpha is the last byte)
struct LapColor 4
  rgb   0 u8[3]
  alpha 3 u8
root laptime_color 0x80116188 LapColor 4 fixed
#   the spin angle of the HUD icons (hud_icons_task advances it by hud_icons.spin_rate * tick_dt)
global hud_icon_angle 0x80116178 f32
#   Controller Pak file entries, byte +134 of an entry (+128 + 6): the busy flag pak_note_load sets for a partial read and pak_note_image_free clears
extend paks
  file_busy 134 s8[16:40]
#   the dirty-bitmap length in bytes of a file entry (+136 of the entry: pak_dirty_next walks that many bytes of the image's bitmap)
  file_bitmap 136 u16[16:40]
#   the game code (word +4) and company code (halfword +8) of a file entry: pak_note_delete hands them to osPfsDeleteFile
  file_game    144 u32[16:40]
  file_company 148 u16[16:40]
#   ghost records (game/save/ghost_record_insert.c): the table at the ghost state's slot_table is 40 pointers (rows of three slots; row =
#   (mode ? 6 : 0) + player) to 44-byte records; a record's handle word points at a heap handle slot whose first word is the payload address of
#   the ghost block, an 88-byte header followed by the payload. The raw_ members hold bytes of the on-disk header and record no code reads here
#   (the callees copy them whole).
#   (round 5, U2-ghost-slots: ghost_load_inflate, ghost_slot_bind, pak_ghost_compress) the header of a ghost note image: the checksum word +0 of the 64
#   bytes from +4, the format byte +4 (0x11), the loaded flag +5 (ghost_load_inflate sets it), the player / mode / name / two ident words / score the
#   pak entry copies, +60 the length of the deflated stream that follows the header at +88, +64 the length of the inflated samples (three arrays of
#   `tail` bytes), +68 / +72 the checksums of the stream and of the samples, +76 the inflated samples (a byte buffer in its own heap block, reached
#   through a handle slot), +80 head and +84 tail (the entry count). The halfword +36 is cleared before the block is compressed.
struct GhostHeader 88
  checksum 0 u32
  format 4  u8
  loaded 5  s8
  player 6  s8
  mode   7  u8
  car    8  u8
  setup_front 9 u8[3]
  tire   12 s8
  setup_mid 13 u8[2]
  paint_r 15 u8
  paint_g 16 u8
  paint_b 17 s8
  tyre   18 s8
  setup_gap 19 u8
  wheel_front 20 s8
  wheel_rear 21 s8
  name   22 u8[13]
  raw_35 35 u8
  cleared_36 36 s16
  raw_38 38 u8[2]
  ident_a 40 s32
  ident_b 44 s32
  best_time 48 u32   # (rest3 L03) race_load_ghosts: the venue's best time of the profile, the halfword of its record table widened to a word
  tick_len 52 f32     # (L11) the tick length of the replay stream, read by race_replay_step (the stream is the record's samples block: offset, head = position, tail = length)
  score  56 f32
  bytes  60 u32
  samples_bytes 64 s32
  stream_sum 68 u32
  samples_sum 72 u32
  offset 76 ptr
  head   80 u32
  tail   84 u32
struct GhostHandle 4
  header 0 ptr GhostHeader
#   (round 5, U2-ghost-slots) the handle slot of the inflated samples of a ghost block (ghost_load_inflate: heap_handle_alloc's slot, its word the
#   payload of the byte buffer the header's +76 names)
struct GhostDataHandle 4
  samples 0 ptr
#   (the 44-byte GhostRecord view of the pak entry records left the model: the table holds PakEntrySlot records, rows the PakEntry pointers, 2a5533361)
struct GhostSlotTable 160
  recs 0 ptr[40] PakEntry
  @c PakEntrySlot recs[40];
ptrfield ghost_8012E6F8_t 0 GhostSlotTable   # replaces the trace's heap_800CDEEC_160: the table is 40 record pointers
# ---- round 2, lane r2-B8 (controller_poll, options_menu_setup, options_menu_anim): tables the state map cut or left without members.
# ---- round 2, lane r2-B9 (input_init, pad_process): the pad tables the state map cut. Same rows as r2-B8's pad_calib and pad_repeat_ts (B8 adds them for controller_poll).
#   stick calibration of the four pads: range X and range Y bytes, 2 bytes a pad (the generated blocks `calib` and `calib_80149AF9` held pad 0 and a
#   7-byte run without the last byte)
struct PadCalib 2
  x 0 s8
  y 1 s8
root pad_calib 0x80149AF8 PadCalib 4 fixed
#   the time of the last auto-repeat pulse of each button bit, per pad: 32 words, 128 bytes a pad (controller_poll)
struct PadRepeatTs 128
  ts 0 u32[32]
root pad_repeat_ts 0x80149B90 PadRepeatTs 4 fixed
#   an options-screen row (options_menu_setup / options_menu_anim): +0 the kind (an index into the name table arr_801164E8), +4 the scene node, +8 the
#   slide angle, +12 the node's 3x3 matrix, +48 its position, +60 its alpha. Rows 0..13 are the first node of a row, 14..27 the second, 28..31 the
#   selector and the arrows (the generated block had the members the sessions touched without the matrix and the first and last position word)
extend arr_8011650C
  kind 0 s32
  mat 12 f32[9]
  pos 48 f32[3]
#   the colour word the options rows copy into their scene nodes (alpha is its low byte)
global options_row_colour 0x80116DB0 u32
# ---- round 2, lane r2-B9 (event_post): the four argument words of an event record (written by event_post, +28 .. +43; the generated record has no member there)
field heap_800992AC_384 0x1C s32 arg0
field heap_800992AC_384 0x20 s32 arg1
field heap_800992AC_384 0x24 s32 arg2
field heap_800992AC_384 0x28 s32 arg3
#   the list link words of an event node (+0 next, +4 prev: the free list, then the event list; written by event_alloc / list_insert_before, which are still registry calls and hold N64 addresses)
field heap_800992AC_384 0x0 u32 link_next
field heap_800992AC_384 0x4 u32 link_prev
#   the prev link of an event node is a typed pointer to the previous node (the free list and the event list are doubly linked: game/native/event.h)
ptrfield heap_800992AC_384 4 heap_800992AC_384
# ---- round 2 U1-platform-handports
#   the screen record of the projection helper (title_pos_calc): the second inverse scale at +0x20 is a float (the generated member is a u32)
extend arr_8017A510
  invy 32 f32
# ---- lane U4-pointers-frontend-save (round 2)
# The HUD anchor tables of the blit callbacks (game/hud/hud_player_name_anim.c, hud_rumble_insert_prompt.c, AnimateShifter.c): the position of an element of player `i`
# when `n` players race is at base + (n - 1) * 32 + i * 8 (the roots start at the n = 1 group, so that no group overlaps the neighbouring anchor tables). hud_name_pos: x and y words of the name / rumble prompt anchors
# (0x80115F88; the code reads base 0x80115FA8 and subtracts 32); hud_shifter_pos: the x word and the y halfword (+6) of the gear letter anchors (0x80115BC8).
struct HudNameSlot 8
  x 0 s32
  y 4 s32
root hud_name_pos 0x80115FA8 HudNameSlot 16 fixed
struct HudShifterSlot 8
  x 0 s32
  y 6 s16
root hud_shifter_pos 0x80115BE8 HudShifterSlot 16 fixed
# ---- round 2, U5-pointers-physics-render
#   moving collision bodies (movcoll_body_set, car_object_collide, venue_object_node_activate): the table behind the word at 0x80150F38 is
#   count * 64-byte records (allocated by venue_placements_spawn: heap_alloc(0, count * 64); count at 0x80150F78, next index at 0x80150F80):
#   +0 the body's shape record, +4 its 3x3 matrix, +40 position, +52 velocity. The shape is a 32-byte row of the object table
#   (0x80118C10 + index * 32): four box limits (-/+ z at +8/+12 in the 0..3 order the code reads them) and the mass at +28.
#   Round 4, B2 (object_box_car_collide): the box's two y limits at +16 (upper) and +20 (lower) and its bounding radius at +24 (names are proposals).
struct MovcollRec 32
  bodyr  0 f32[4]
  bodyy 16 f32[2]
  radius 24 f32
  mass  28 f32
struct MovcollBody 64
  record  0 ptr MovcollRec
  m       4 f32[9]
  pos    40 f32[3]
  vel    52 f32[3]
ptrglobal movcoll_bodies MovcollBody
#   the controller byte of a finished car (0 racing, 1 just finished, 2 circling): six cars, 0x80110680 + car (init_view clears six bytes)
count finished 6
#   the fixed camera of a view (fix_camera_in_space): its position (3 floats, 12 bytes apart for the four views) and a flag byte per view
extend fixed_camera_pos
  z 8 f32
count arr_8012E670 4
# ---- round 2, task U6: the target objects of the level (game/objects/target_*.c). A Target is a level object record (112 bytes) that the
# object lists hold; the code reaches it only through a pointer. flags +4 (bit 1 and 2: hit and turning, bit 4: collected, bit 7: all
# parts collected), node +12 (the scene node handle), type +16 (an index into object_models), uv +20 (the 3x3 frame: the third row, +44,
# is the direction), soundPos +56, state +90, slot +92 (the car that hit it), data +108 (the coin record of a pickup).
# Round 4, B2: index +101, the slot of the object's moving collision body in the table at 0x80150F38 (venue_object_spawn_node stores it as Node.index;
# object_box_car_collide reads it; the name is a proposal).
struct TargetData 76
  handle 0 s32
  matrix 4 f32[9]
  position 40 f32[3]
  spin 60 f32[3]
  mask 72 u16
  coin 74 u16
struct Target 112 | native=120
  link 0x0 ptr Target | at=0
  flags 0x4 u8 | at=8
  key 0x8 s32 | at=12
  node 0xC s32 | at=16
  type 0x10 s16 | at=20
  uv 0x14 f32[9] | at=24
  soundPos 0x38 f32[3] | at=60
  pos 0x44 f32[3] | at=72
  base_texture 0x50 s16 | at=84
  radius 0x54 f32 | at=88
  texture 0x58 s16 | at=92
  state 0x5A s16 | at=94
  slot 0x5C s8 | at=96
  voice 0x60 s32 | at=100
  object_state 0x64 s8 | src=level object pool | at=104
  index 0x65 s8 | at=105
  phase 0x68 f32 | at=108
  data 0x6C ptr TargetData | at=112
  @c Target *link;
  @c u8 flags;
  @c s32 key;
  @c s32 node;
  @c s16 type;
  @c f32 uv[9];
  @c f32 soundPos[3];
  @c f32 pos[3];
  @c s16 base_texture;
  @c f32 radius;
  @c s16 texture;
  @c s16 state;
  @c s8 slot;
  @c s32 voice;
  @c s8 object_state;
  @c s8 index;
  @c f32 phase;
  @c TargetData *data;
  @assert _Static_assert(sizeof(Target) == 120, "Target size");
  @assert _Static_assert(offsetof(Target, link) == 0, "Target.link");
  @assert _Static_assert(offsetof(Target, flags) == 8, "Target.flags");
  @assert _Static_assert(offsetof(Target, key) == 12, "Target.key");
  @assert _Static_assert(offsetof(Target, node) == 16, "Target.node");
  @assert _Static_assert(offsetof(Target, type) == 20, "Target.type");
  @assert _Static_assert(offsetof(Target, uv) == 24, "Target.uv");
  @assert _Static_assert(offsetof(Target, soundPos) == 60, "Target.soundPos");
  @assert _Static_assert(offsetof(Target, pos) == 72, "Target.pos");
  @assert _Static_assert(offsetof(Target, base_texture) == 84, "Target.base_texture");
  @assert _Static_assert(offsetof(Target, radius) == 88, "Target.radius");
  @assert _Static_assert(offsetof(Target, texture) == 92, "Target.texture");
  @assert _Static_assert(offsetof(Target, state) == 94, "Target.state");
  @assert _Static_assert(offsetof(Target, slot) == 96, "Target.slot");
  @assert _Static_assert(offsetof(Target, voice) == 100, "Target.voice");
  @assert _Static_assert(offsetof(Target, object_state) == 104, "Target.object_state");
  @assert _Static_assert(offsetof(Target, index) == 105, "Target.index");
  @assert _Static_assert(offsetof(Target, phase) == 108, "Target.phase");
  @assert _Static_assert(offsetof(Target, data) == 112, "Target.data");
cdoc Target . One record of the level object pool (level_objects) as the venue code sees it: the same native
cdoc+ Target layout as LevelObject and AnimObj (each N64 offset at the same native offset), so the three are views of one record, not copies.

# ---- round 3, batch B1 (game/audio/snd_listener_add.c, snd_listeners_free.c, audio_options_setup.c, audio_options_input.c)
#   the listener node (heap_800C84FC_320, 60 bytes a node, the pool of snd_listener_voice_pools_init): the previous link at +4 of the doubly linked
#   free and active lists (list_insert_before / list_remove write it; no trace word covered it, so a link written by a registry callee was lost)
field heap_800C84FC_320 0x4 u32 prev
ptrfield heap_800C84FC_320 4 heap_800C84FC_320
# ---- lane r3-B3: bytes of existing blocks that the converted voice request and chase camera units read or write (names are proposals)
#   voice slot flag bytes (voice_request_start clears +2..+5, voice_request_stop sets +2; the generated record has +0, +1, the handle, resource, state)
field heap_800A4CB8_384 0x2 s8 stopping
field heap_800A4CB8_384 0x3 s8 key_off_sent
field heap_800A4CB8_384 0x4 s8 stop_marked
field heap_800A4CB8_384 0x5 s8 deferred
#   wheel contacts of each view's car (wheel_contacts in race/player_update.c): the count of wheels in contact and their average; View3Cam reads both
array wheel_contact_count 0x801525F8 s8 4
array wheel_contact_avg 0x80152680 f32 4
# ---- round 3, batch B4 (level_object_pools_init, steady_move_cam, audio_options_exit, init_view)
#   the steady-move camera's start point per view (steady_move_cam): the state map has x and z of arr_8012E690[] as words, the code uses floats
extend arr_8012E690
  x 0 f32
  z 8 f32
#   the camera hold time per view (race/player_update.c G_DELAY, cleared by init_view); the table ends where arr_801106C0 starts
struct CamHold 4
  time 0 f32
root cam_hold 0x801106B4 CamHold 3 fixed
#   the blit of the race-setup page (audio_options_exit hands it to RemoveBlit)
extend audio_options
  blit 374 ptr Blit
#   the level-object pool (level_object_pools_init): the header is the pool record (flag, slot count, slot size, slot memory, used list, free list;
#   the layout of HostPool in native/host.h) and the memory is 130 records of 112 bytes at 0x8014D280, chained through the first word. The
#   record is the one the target_* functions reach as Target; its link and its other bytes are named here only as far as the pool needs.
struct LevelObjPool 24
  doubly 0 u8
  count 4 s32
  size 8 s32
  mem 12 ptr LevelObject
  active 16 ptr LevelObject
  free 20 ptr LevelObject
global level_obj_pool 0x80143FC8 LevelObjPool
#   the list of disallowed words (FilterBadChars): 22 string pointers at 0x801149B4 into the bytes of the strings (0x80120678, 164 bytes: the
#   words are game data, loaded with the state); the list ends at the first entry that is null or points at an empty string
struct BadWordTable 88
  word 0 ptr[22] u8
global bad_words 0x801149B4 BadWordTable
array bad_word_text 0x80120678 u8 164 fixed
#   the 15-node pool of the battle mode (level_object_pools_init, mode 6): the header at 0x80151AA8 (the pool record layout above), its memory a heap
#   block of 120 bytes whose address is kept in 0x80151A70. The nodes are 8 bytes, a link word and a payload word; the model has the link words
#   (the payload is not touched by the pool code)
global unk_80151A70 0x80151A70 ptr
ptrglobal unk_80151A70 ObjNode
# the heap handle table (game/memory/heap_alloc.c, heap_free.c): 8-byte slots at 0x802D0FC0, payload address +0; heap_alloc and heap_free write the
# word at +4 whole (the access trace showed only its low halfword)
extend rec572
  unk_4 4 u32
#   (rest4 L08) the pickup and mine objects are entries of the same pool: flags +4 (2 = live, 4 = touched this frame, 0x20 = a battle pickup), the scene node at +12, the
#   frame at +20 (bomb: 3x3 orientation), the blast point at +68, the pickup type at +80 (350 .. 360), the touching player at +92, the owner player at +101, the age at +104 and,
#   for a dropped bomb the word at +108 (`ctrl`, the animation control record of the animated objects) is its BombState
# ---- lane r3-B5 (objects/anim_object_sound_*.c): the level-object pool, 130 entries of 112 bytes from 0x8014D280 (level_object_pools_init
# pool_init). The pool memory is the bytes the generated `cars` block would have as cars 6..8 (the real car count is six, rule R6), so cars
# stays at 6. An entry is one scene object of the race or the attract demo; members are the ones the sound routines use.
#   model: index into object_models (0x80117530); pos: world position; handle: the positioned voice (-1 none); state: 0 idle, 1 looping,
#   2 second voice; ctrl: the animation control record (an AnimCtl: scene, time, key index, mode, ...)
struct LevelObject 112 | native=120
  next 0x0 ptr LevelObject | at=0
  flags 0x4 u8 | at=8
  key 0x8 s32 | src=level object pool | at=12
  node 0xC s32 | at=16
  model 0x10 s16 | at=20
  uv 0x14 f32[9] | at=24
  pos 0x38 f32[3] | at=60
  blast 0x44 f32[3] | at=72
  kind 0x50 s16 | at=84
  radius 0x54 f32 | src=level object pool | at=88
  texture 0x58 s16 | src=level object pool | at=92
  target_state 0x5A s16 | src=level object pool | at=94
  victim 0x5C s8 | at=96
  handle 0x60 s32 | at=100
  state 0x64 s8 | at=104
  owner 0x65 s8 | at=105
  age 0x68 f32 | at=108
  ctrl 0x6C ptr AnimCtl | at=112
  @c LevelObject *next;
  @c u8 flags;
  @c s32 key;
  @c s32 node;
  @c s16 model;
  @c f32 uv[9];
  @c f32 pos[3];
  @c f32 blast[3];
  @c s16 kind;
  @c f32 radius;
  @c s16 texture;
  @c s16 target_state;
  @c s8 victim;
  @c s32 handle;
  @c s8 state;
  @c s8 owner;
  @c f32 age;
  @c AnimCtl *ctrl;
  @assert _Static_assert(sizeof(LevelObject) == 120, "LevelObject size");
  @assert _Static_assert(offsetof(LevelObject, next) == 0, "LevelObject.next");
  @assert _Static_assert(offsetof(LevelObject, flags) == 8, "LevelObject.flags");
  @assert _Static_assert(offsetof(LevelObject, key) == 12, "LevelObject.key");
  @assert _Static_assert(offsetof(LevelObject, node) == 16, "LevelObject.node");
  @assert _Static_assert(offsetof(LevelObject, model) == 20, "LevelObject.model");
  @assert _Static_assert(offsetof(LevelObject, uv) == 24, "LevelObject.uv");
  @assert _Static_assert(offsetof(LevelObject, pos) == 60, "LevelObject.pos");
  @assert _Static_assert(offsetof(LevelObject, blast) == 72, "LevelObject.blast");
  @assert _Static_assert(offsetof(LevelObject, kind) == 84, "LevelObject.kind");
  @assert _Static_assert(offsetof(LevelObject, radius) == 88, "LevelObject.radius");
  @assert _Static_assert(offsetof(LevelObject, texture) == 92, "LevelObject.texture");
  @assert _Static_assert(offsetof(LevelObject, target_state) == 94, "LevelObject.target_state");
  @assert _Static_assert(offsetof(LevelObject, victim) == 96, "LevelObject.victim");
  @assert _Static_assert(offsetof(LevelObject, handle) == 100, "LevelObject.handle");
  @assert _Static_assert(offsetof(LevelObject, state) == 104, "LevelObject.state");
  @assert _Static_assert(offsetof(LevelObject, owner) == 105, "LevelObject.owner");
  @assert _Static_assert(offsetof(LevelObject, age) == 108, "LevelObject.age");
  @assert _Static_assert(offsetof(LevelObject, ctrl) == 112, "LevelObject.ctrl");
cdoc LevelObject . The record of the level object pool (level_objects); Target and AnimObj have the same native
cdoc+ LevelObject layout and name the same bytes for the venue and the path-animation code.
root level_objects 0x8014D280 LevelObject 130 fixed
count cars 6

# ---- lane r3-B5 (frontend/results_standings_text.c): the five time texts of the standings table, 10 bytes each from 0x80143F20 (the
# generated arr_80143F20 saw only the first word of each; the text is written whole by sprintf and read by the text callees)
struct StandingsText 10
  text 0 u8[10]
root standings_text 0x80143F20 StandingsText 5 fixed
# ---- round 3, batch B6 (objects/anim_path_reset.c, objects/coin_object_update.c)
# The path-animated level objects: a level object record (112 bytes, the same records as Target, flags +4) with a control record behind +108 (the scene it
# follows, the time, the key index, mode, the look-at point and a copy of the matrix: 72 bytes, allocated one after another), the scene (36 bytes:
# flags +16, the key count s16 +20, the key array +28, the control record that is current +32) and the keys (68 bytes: position +0, scale +24,
# the orientation quaternion +36). anim_path_reset moves the object to key idx; the objects are reached through a pointer and made with n64_obj_at
# at the record's address, the keys of the array through anim_key (objects/anim_path_reset.c).
struct AnimKey 68
  pos 0 f32[3]
  dir 12 f32[3]
  scale 24 f32[3]
  rot 36 f32[4]
  speed 52 f32
  duration 56 f32
  f3c 60 f32
  key_flags 64 s32
struct AnimCtl 72
  scene 0 ptr AnimScene
  t 4 f32
  idx 12 s16
  mode 14 u16
  f10 16 f32
  f14 20 f32
  look 24 f32[3]
  mat 36 f32[9]
struct AnimScene 36
  name 0 u8[16]
  flags 16 s32
  count 20 s16
  id 22 s16
  linked 24 ptr AnimScene
  keys 28 ptr AnimKey
  cur 32 ptr AnimCtl
struct AnimObj 112 | native=120
  link 0x0 ptr | at=0
  flags 0x4 u8 | at=8
  slot 0xE s16 | at=16
  tbl 0x10 s16 | at=20
  m 0x14 f32[9] | at=24
  pos 0x38 f32[3] | at=60
  frame 0x50 s16 | at=84
  frame_first 0x58 s16 | at=92
  s5a 0x5A s16 | at=94
  state 0x64 s8 | at=104
  index 0x65 s8 | at=105
  ctl 0x6C ptr AnimCtl | at=112
  @c void *link;
  @c u8 flags;
  @c s32 key;
  @c union {
  @c     s32 node;
  @c     s16 slot;      /* the low half of node (N64 +0xE): the host is little-endian */
  @c };
  @c s16 tbl;
  @c f32 m[9];
  @c f32 pos[3];
  @c f32 blast[3];
  @c s16 frame;
  @c f32 radius;
  @c s16 frame_first;
  @c s16 s5a;
  @c s8 victim;
  @c s32 handle;
  @c s8 state;
  @c s8 index;
  @c f32 age;
  @c AnimCtl *ctl;
  @assert _Static_assert(sizeof(AnimObj) == 120, "AnimObj size");
  @assert _Static_assert(offsetof(AnimObj, link) == 0, "AnimObj.link");
  @assert _Static_assert(offsetof(AnimObj, flags) == 8, "AnimObj.flags");
  @assert _Static_assert(offsetof(AnimObj, slot) == 16, "AnimObj.slot");
  @assert _Static_assert(offsetof(AnimObj, tbl) == 20, "AnimObj.tbl");
  @assert _Static_assert(offsetof(AnimObj, m) == 24, "AnimObj.m");
  @assert _Static_assert(offsetof(AnimObj, pos) == 60, "AnimObj.pos");
  @assert _Static_assert(offsetof(AnimObj, frame) == 84, "AnimObj.frame");
  @assert _Static_assert(offsetof(AnimObj, frame_first) == 92, "AnimObj.frame_first");
  @assert _Static_assert(offsetof(AnimObj, s5a) == 94, "AnimObj.s5a");
  @assert _Static_assert(offsetof(AnimObj, state) == 104, "AnimObj.state");
  @assert _Static_assert(offsetof(AnimObj, index) == 105, "AnimObj.index");
  @assert _Static_assert(offsetof(AnimObj, ctl) == 112, "AnimObj.ctl");
cdoc AnimObj . A record of the level object pool as the path-animation code sees it: the same native layout
cdoc+ AnimObj as LevelObject and Target.
# (round 3, B6: TargetData above, the coin record behind a coin pickup (Target.data, 76 bytes), gained matrix, position and spin) the scene node of the coin model +0 (its low halfword is the node index the
# free call takes), the coin's matrix +4, position +40, spin rates +60 (rotation per second about x, y, z), the missing mask +72, the number +74
# The level-object pool (level_object_pools_init: 130 records of 112 bytes from 0x8014D280, header 0x80143FC8): the first word of every record
# links it into the pool's chain (pool_node_remove rewrites the link words of the neighbours of the node it removes, whatever type they are:
# targets, coins, path objects). Records the code reaches through a pointer are objects (Target, AnimObj: the link is their member +0); the root
# keeps the link of every other record.
# (integration: the root of these records is level_objects, whose member next is the link every record has; B6's separate link-only root is gone.)
# ---- round 3, batch B8 (game/race/race_car_object_hit_test.c): the level object pool of battle mode. Proposals for the naming lane.
# The pool header at 0x80151AA8 (obj_pool_alloc / pool_node_remove address it): the list of active nodes +16 (the last node, linked back
# through +0), the free list +20 (the nodes' object words are stale there: untyped). A node is 8 bytes: the link and the level object (a Target
# record) it stands for. The object's position (+68, three floats) and size (+84) are what the shape tests read (Target.pos, Target.radius).
struct ObjNode 8
  link 0 ptr ObjNode
  obj  4 ptr Target
#   (integration with round 3 B4: the same header is the 15-node pool of level_object_pools_init, mode 6: the pool record layout of LevelObjPool;
#   its nodes are 15 heap records of 8 bytes in one 120-byte block whose address is kept in 0x80151A70, the first node)
struct ObjPool 24
  doubly 0 u8
  count 4 s32
  size 8 s32
  mem 12 ptr ObjNode
  active 16 ptr ObjNode
  free   20 ptr
global obj_pool 0x80151AA8 ObjPool
# ---- U2-types-model (round 3), part 2: the deflate state of the game's zlib (game/inflate/*.c). The offsets and names are the ones the ported code
# carries in its `s + OFF /*internal_state.NAME*/` comments (zlib 1.0.4 deflate.h on the N64: 32-bit pointers, big endian); widths from the accesses.
# ct_data_s is one code / frequency / father / length node of a Huffman tree (4 bytes); the trees are nested struct arrays (dyn_ltree 573 nodes,
# dyn_dtree 61, bl_tree 39), the descriptors tree_desc_s are three words.
struct ct_data_s 4
  freq 0 u16
  code 0 u16
  dad  2 u16
  len  2 u16
struct tree_desc_s 12
  dyn_tree  0 ptr ct_data_s
  max_code  4 s32
  stat_desc 8 ptr
struct internal_state 5800 heap
  strm                  0 ptr
  pending_buf           4 ptr
  pending_out           8 ptr
  pending              12 s32
  w_size               20 u32
  w_bits               24 u32
  w_mask               28 u32
  window               32 ptr
  window_size          36 u32
  prev                 40 ptr
  head                 44 ptr
  ins_h                48 u32
  hash_size            52 u32
  hash_bits            56 u32
  hash_mask            60 u32
  hash_shift           64 u32
  block_start          68 s32
  match_length         72 u32
  prev_match           76 u16
  match_available      80 s32
  strstart             84 u32
  match_start          88 u32
  lookahead            92 u32
  prev_length          96 u32
  max_chain_length    100 u32
  max_lazy_match      104 u32
  level               108 s32
  good_match          112 u32
  nice_match          116 s32
  dyn_ltree           120 ct_data_s[573:4]
  dyn_dtree          2412 ct_data_s[61:4]
  bl_tree            2656 ct_data_s[39:4]
  l_desc             2812 tree_desc_s
  d_desc             2824 tree_desc_s
  bl_desc            2836 tree_desc_s
  bl_count           2848 u16[16]
  heap               2880 s32[573]
  heap_len           5172 s32
  heap_max           5176 s32
  depth              5180 u8[573]
  l_buf              5756 ptr
  lit_bufsize        5760 u32
  last_lit           5764 u32
  d_buf              5768 ptr
  opt_len            5772 u32
  static_len         5776 u32
  compressed_len     5780 u32
  matches            5784 u32
  last_eob_len       5788 s32
  bi_buf             5792 u16
  bi_valid           5796 s32

# ---- U2-types-model (round 3), part 2: pointer words that were u32 in types.h. Pointee decided from the code that writes and reads the word.
#   hw.voice_slots / hw.voice_block 0x80038294 / 0x80038298: the voice block hw_voices_alloc allocates (count x 104 bytes); both hold the same
#   address, which is the first element of the root audio_voices (the trace votes heap_8010FC80_3328, the record of that first element)
ptrfield hw_t 652 AudioState
ptrfield hw_t 656 AudioState
#   hw.sfd_used_ptr 0x800382D4: the address of the used-block counter of the current command buffer (hw_frame_begin: hw.sfd_used0 or hw.sfd_used1)
ptrfield hw_t 716 u16
#   hw.delay_loop 0x800382E8: the loop descriptor of the delay in the current command block (hw_subframe_build stores it in AudioBlock.loop and reads its
#   length at +4); written only with zero in the game code (hw_delay_alloc, hw_delay_release frees it through the callback when it is not zero)
#   (integration with U3: one record, AudioLoop below, 16 bytes with the start word at +0)
ptrfield hw_t 736 AudioLoop
#   data_lookup.macro_result / curve_result / keymap_result 0x80042640 / 0x80042678 / 0x80042688: the result of sndBSearch over the macro table (8-byte
#   entries, arr_8003E228), the curve table (CurveEntry) and the keymap table (arr_8003C618): dataGetMacro / dataGetCurve / dataGetKeymap return its payload
ptrfield data_lookup_t 0 arr_8003E228_t
ptrfield data_lookup_t 56 CurveEntry
ptrfield data_lookup_t 72 arr_8003C618_t
#   rest round 5, lane L12: the payload of a curve, keymap and layer entry is the pointer to the resource bytes the group loader registered
#   (snd_group_insert_*), not an N64 address word: dataInsertCurve / Keymap / Layer take it and dataGetCurve / Keymap / Layer return it
extend arr_8003C618
  payload 0 ptr
#   (rest6 L14: the same for a SoundMacro entry: dataInsertMacro takes the pointer to the macro's command bytes, dataGetMacro returns it)
extend arr_8003E228
  payload 0 ptr
extend arr_8003CE20
  payload 0 ptr
#   snd_buffers.listener / voice_manager 0x8011025C / 0x80110260: the listener block (5 records of 60 bytes) and the voice entity block (64 records of 44
#   bytes) voice_buffers_alloc makes; typed as the record of the first element (the trace's block types)
ptrfield snd_buffers_t 0 heap_800C84FC_320
ptrfield snd_buffers_t 4 heap_800C84FC_2816
#   models.obj 0x8012E708 + 68 * i (ModelRec.obj, +8) is NOT typed: the object handle names a transform whose owner differs (the transform pool, an effect object,
#   a car part: native/../render/scene_native.h), so a pointer type of one of them would put the f32 at +36 at the wrong native member for the others; the
#   word stays an address word read through the address map until the owners share a type
#   heap_800B2DF8_832.record (+0): the first word of a movcoll body, the record the body was made from (object_box_car_collide reads its radius and box):
#   the same pointer as MovcollBody.record
ptrfield heap_800B2DF8_832 0 MovcollRec
#   ghost_44024.base (ghost_8012E6F8 +44024, the word of the profile data block): the profile (the loader's 0x810-byte NlProfile, game/native/loaders/nl_save.h);
#   no converted code reads the word yet
ptrfield ghost_8012E6F8_t 44024 ext:NlProfile
#   model_tabs.ptr 0x801161F4 + 8 * slot (the legacy record results_menu_x): the table of 88-byte object records of the resource in the slot (OBHD, `count`
#   records, four levels each): the loader's NlModel array (game/native/loaders/nl_objs.h). The loader owns the memory; the model points at it.
#   Typed (NlModel, a late extern struct with its four NlModelLevel records): the import makes the bank's records over the resource block, whose levels the scene
#   walk draws (scene_node_model_draw) and the SELECT TRACK screen saves and puts back (fe_track_leave)
ptrfield model_tabs_t 0 NlModel
#   gfx_state.last_texture 0x8017A508 (rest4 L17): the texture record the display list last loaded (render_view compares the next poly record's texture with it, the
#   scene walk and the frame setup reset it to 0): the loader's NlTexture of the record, an identity, not an address
ptrfield gfx_state_t 0 ext:NlTexture
#   routes.points 0x8012E5EC + 8 * k (Route.points, +4): the 8-byte points of the k-th AI path (NlRoutePath.pts of the route resource, native/loaders/nl_formats.h);
#   road_data_load points it behind the path header it copies, the path and camera code reads the points through it
ptrfield Route 4 ext:NlRoutePt8

# ---- U2-types-model round 3: control configs. A player's button config is 10 signed bytes (an index into ctrl_button_table per button); the five
# configs are at 0x8013C068 (controls_map_apply indexes them by the player's selector). The trace only touched byte +2 of a config (steer_kind).
extend ctrl_config
  values 0 s8[10]
# ---- round 3, task U3-pointers-audio: the MusyX 3D sound records (game/audio/musyx/s3d_*.c, s3dHandle.c, sndRemoveEmitter.c).
# An Emitter (decomp: StateNode / EmitObject / Emitter) is a 68-byte record that the application hands to the engine; the engine links it
# into the emitter list (s3d.emitter_list, next / previous), and the per-frame code keeps its position (+12), velocity (+24), the distance
# range and volume range (+36 .. +48), the voice handle (+52, -1 none), the group id (+56), the sound id (+60), the start counter (+62) and
# the fade-in value (+64). A listener (S3dListener, the list at 0x8004FD54 = s3d + 4) holds the same position and velocity at +12 / +24, a
# 3x3 orientation matrix at +72, the front and back ranges (+120 / +124), the speed of sound (+128) and its gain (+132).
struct Emitter 68
  next      0 ptr Emitter
  previous  4 ptr Emitter
  flags     8 u32
  pos      12 f32[3]
  vel      24 f32[3]
  max_dist 36 f32
  vol_max  40 f32
  vol_min  44 f32
  curve    48 f32
  handle   52 u32
  group    56 u32
  sound_id 60 u16
  counter  62 u16
  fade     64 f32
struct S3dListener 136
  next      0 ptr S3dListener
  previous  4 ptr S3dListener
  flags     8 u32
  pos      12 f32[3]
  vel      24 f32[3]
  matrix   72 f32[12]
  front   120 f32
  back    124 f32
  speed   128 f32
  gain    132 f32
extend s3d
  listeners 4 ptr S3dListener
ptrfield s3d_t 0 Emitter
ptrfield arr_8004FDA0_t 4 arr_8004FF28_t
ptrfield arr_8004FDA0_t 8 arr_800502B0_t
ptrfield arr_8004FF28_t 0 arr_8004FF28_t
ptrfield arr_8004FF28_t 24 Emitter
ptrfield arr_800502B0_t 0 arr_800502B0_t
ptrfield arr_800502B0_t 8 Emitter
# ---- round 3, task U3-pointers-audio: the audio command buffer (game/audio/musyx/hw_subframe_build.c, hw_frame_begin.c, hw_voice_build_sfd.c).
# A command buffer (hw.sfd_buffer0 / sfd_buffer1, hw.sfd_block_count blocks, 3 in the sessions) is a run of 2576-byte blocks: a 16-byte header
# (count of commands, sample offset, bit mask of changed voices, work buffer address, delay loop record) and 32 commands of 80 bytes. The record
# is one AudioBlock per block: hw.sfd_current is the first one, the others are made at buffer + 2576 * k. Every command word is a member (an
# array of 32 with the stride of the command), so what hw_voice_build_sfd writes is state; the two words the block builder reads and writes are
# named: the status halfword at +44 and the output buffer address at +68 of a command. AudioLoop is the delay loop record (only its length is
# known). hw.delay_loop (U2) and a block's `loop` are typed pointers to it.
struct AudioLoop 16
  start  0 u32
  length 4 s32
# round 4 (U2-types-model): the 80-byte command is a struct of its own (hw_voice_build_sfd fills it, hw_subframe_build closes the block with its output
# address). Gains: the four start values (the voice's gain as a 16.16 word) and per-frame steps; phase = the sub-sample position in 1/65536, rate = the voice's
# pitch; pieces = where the first and the second part of the read lie (AudioPieces: two RAM addresses and two lengths); blocks_a / blocks_b the 32-sample
# blocks of each piece (ADPCM), skip_a / skip_b the samples to skip at the start of each; codebook = the codebook address of ADPCM, which the PCM format holds
# as two halfword lengths; output = the output buffer address (the last command of a block); end_a / end_b the end positions, step_len the samples a
# frame step covers, loop_skip the lead-in of a read that starts inside the loop.
struct AudioPieces 12
  ram 0 u32[2]
  len 8 u16[2]
struct AudioCmd 80
  start    0 u32[4]
  step    16 u32[4]
  phase   32 u16
  rate    34 u16
  pieces  36 AudioPieces[2:12]
  blocks_a 60 u8
  blocks_b 61 u8
  skip_a  62 u8
  skip_b  63 u8
  codebook 64 u32
  output  68 u32
  end_a   72 u16
  end_b   74 u16
  step_len 76 u16
  loop_skip 78 u16
struct AudioBlock 2576
  count   0 u16
  sample  2 u16
  changed 4 u32
  work    8 u32
  loop   12 ptr AudioLoop
  cmd    16 AudioCmd[32:80]
# ---- round 3, U3-pointers-audio: voices_init stores the voice count a second time at 0x80144DB8, which the state map had as best_lap[4] (the lap array has 4 entries)
count best_lap 4
global snd_voices_total 0x80144DB8 s32
# ---- round 3, U3-pointers-audio: the car sound state (car_sounds_start.c, car_sound_update.c).
# A sound layer state is 20 bytes: the sound handle (-1 none) and four values (level, style and two more; -2.0 means unchanged). A car's sound set
# (0x80140420 + slot * 84) holds the definition pointer (a CarSndDef: the sound object of each of its two engine layers, 32 bytes apart), the two
# engine layer states at +4 / +24 and the extra layer state at +64; the wheel layers are 20 bytes at 0x80140640 + slot * 20 and the three impact
# layers of a player are the 60 bytes at 0x801406C0 + slot * 60. The ready bytes (one per slot, set by car_sounds_start) follow the sound flag.
# round 4, B1 (car_engine_sound_update): each engine layer record (32 bytes, two per definition) also holds the tuning that the engine sound reads:
# two reference rpm values (the volume is their ratio scaled), three rpm breakpoints and the pitch at each (proposed names; they replace the
# layer-0-only members scale / words / vector, which no converted file used and which covered the same bytes as these)
struct CarSndDef 64
  object  0 s32[2:32]
  rpm_ref0 4 u16[2:32]
  rpm_ref1 6 u16[2:32]
  bp0     8 u16[2:32]
  bp1    10 u16[2:32]
  bp2    12 u16[2:32]
  pitch0 16 f32[2:32]
  pitch1 20 f32[2:32]
  pitch2 24 f32[2:32]
root car_snd_defs 0x8010FD80 CarSndDef 13
extend arr_80140420
  definition 0 ptr CarSndDef
  handle 4 s32[2:20]
  level  8 f32[2:20]
  style 12 f32[2:20]
  value2 16 f32[2:20]
  value3 20 f32[2:20]
  extra_handle 64 s32
  extra_value 68 f32[4]
extend arr_80140640
  value2 12 f32
  value3 16 f32
extend layers
  handle 0 s32[3:20]
  level 4 f32[3:20]
  style 8 f32[3:20]
  value2 12 f32[3:20]
  value3 16 f32[3:20]
array sfx_ready 0x8010FFC4 s8 8
global unk_801407D8 0x801407D8 s16
count arr_8011F060 4
# ---- round 3, U3-pointers-audio: the tables car_model_build reads. The car texture words are entries 3..15 (and the default one, 16) of texdef_ref; the
# table that picks a car's texture by variant row (up to 14 rows of 13 bytes) and the texture index word of the model file at 0x8016137A.
array car_tex_index 0x8011157C s8 149 fixed
# ---- round 3, task U4: frontend and save.
#   the symbol table of the circuit code (code_symbols.chars points at it: 32 characters, code_bits_begin inverts it)
array code_symbol_chars 0x8012108C u8 32
#   the default part tables of the cars (profile_car_parts_default_set, profile_init): 13 bytes from the base of each generated block (the access
#   trace saw bytes 0 and 13 only)
extend car_trans
  defaults 0 s8[13]
extend car_engine
  defaults 0 s8[13]
extend car_tire
  defaults 0 s8[13]
extend car_frame
  defaults 0 s8[13]
extend car_part9
  defaults 0 s8[13]
#   the active byte of a Controller Pak file entry (+4 of the 40-byte entry at +128; pak_file_active_set); the generated one-byte member
#   `files` at +132 is entry 0
extend paks
  file_active 132 s8[16:40]
#   the name being entered by each local player (13 bytes, name_entry_init / GetHighScoreName): the generated block has the first byte of each
root entry_names 0x80143A50 HighName 4 fixed
#   the session statistics the race-end functions add to (and copy into the profile's progress regions, which are note bytes: ProfileBlock.prog_*):
#   stunt arena records (game/audio/stunt_stats_add.c, 64 bytes x 4 from 0x80151410: checksum word, maximum score +4, best rate +8, total +12,
#   frame count +16, extra counter +18, ten counters from +20), battle records (game/render/profile_battle_stats_accumulate.c, 12 bytes x 8 from
#   0x80151578), the obstacle record (game/render/profile_obstacle_stats_accumulate.c, 24 bytes at 0x801515F8)
struct StuntStat 64
  checksum 0  u32
  maximum  4  u32
  rate     8  u32
  total    12 u32
  frames   16 u16
  extra    18 u16
  counters 20 u32[10]
root stunt_stats 0x80151410 StuntStat 4 fixed
struct BattleStat 12
  checksum 0  u32
  count    4  u16
  wins     6  u16
  others   8  u16
  absolute 10 u16
root battle_stats 0x80151578 BattleStat 8 fixed
struct ObstacleStat 24
  checksum 0  u32
  minimum  4  f32
  total    8  f32
  count    12 u16
  finished 14 u16
  sum      16 u16
  enabled  18 u16
  enabled_finished 20 u16
root obstacle_stats 0x801515F8 ObstacleStat 1 fixed
#   the lap times of a player (race_stats_commit_mode2: up to eight floats from 0x80149A78 + player * 32; the generated block has the first)
extend lap_times
  t 0 f32[8]
#   the score matrix of a battle (battle_stats_accumulate: who scored on whom, s8 at 0x80149428 + row * 4 + column; the generated block has the first byte of each row)
array score_grid 0x80149428 s8 16
#   the circuit statistics (game/save/circuit_stats_add.c): 28-byte records, one per circuit kind, in the session (4 from 0x80151618) and in the profile
#   (ProfileBlock.prog_e): checksum word, races +4, placings 1st/2nd/3rd +6 (three halfwords), counters +12 and +14, best score +16, best time +20, score sum +24
struct CircuitStat 28
  checksum 0  u32
  total    4  u16
  count    6  u16[3]
  unkC     12 u16
  unkE     14 u16
  best     16 u16
  bestTime 20 f32
  sum      24 s32
root circuit_stats 0x80151618 CircuitStat 4 fixed
# ---- U5-pointers-physics-render-inflate (round 3): the stream record of the game's zlib. deflate_mem keeps it in its frame (z_stream_s at _fp + 0): next_in /
# next_out are the caller's buffers (raw bytes), state is the internal_state above. Names are the ones the ported code carries (`z_stream_s.next_in`, ...).
struct z_stream_s 28 heap
  next_in   0 ptr
  avail_in  4 u32
  total_in  8 u32
  next_out 12 ptr
  avail_out 16 u32
  total_out 20 u32
  state    24 ptr internal_state

# The static tables of the compressor (zlib trees.c): the three static tree descriptors are ROM data (static_l_desc, static_d_desc, static_bl_desc), the static literal
# and distance trees are filled by tr_static_init (_tr_init) on first use. base_dist has 30 entries (the generated block had the 23 the sessions touched).
count arr_80152600 30
struct static_tree_desc_s 20
  static_tree 0  ptr ct_data_s
  extra_bits  4  ptr
  extra_base  8  s32
  elems      12  s32
  max_length 16  s32
root static_desc 0x8011E9D4 static_tree_desc_s 3 fixed
root static_ltree 0x801249F0 ct_data_s 288 fixed
root static_dtree 0x80124E70 ct_data_s 30 fixed
# ---- round 3, U6-pointers-objects-race-hud-modes
#   snd_listener_voice_pools_init: the float 0x8013C090 (its second argument f32 arg3) sits where the model has the fifth 10-byte row of ctrl_config (only its steer_kind byte is a member)
global unk_8013C090 0x8013C090 f32
# ---- lane r3-B5 (frontend/results_menu_row_blit_update.c): the results screen's row tables
#   ResultsRow: the 17 rows of one player's results list (64 bytes, the same record as a row of the options slide list arr_8011650C: kind and scene-node
#   handle first, the screen position of the row at +0x30, its alpha at +0x3C); four players, 0x80111998 + 1088 * player
#   ResultsLayout: the position of a row of the results menu without a projected list, one 24-byte record per (player count, player) from the one-player
#   group at 0x80113EE4 (+0 the y, +8 the menu height that mainui_ncols_update reads, +12 the x)
struct ResultsRow 64
  kind   0 s32
  handle 4 s32
  ang    8 f32
  mat   12 f32[9]
  pos   48 f32[3]
  alpha 60 u8
root results_rows 0x80111998 ResultsRow 68 fixed
struct ResultsLayout 24
  box_x  0 s32
  y      4 s32
  width  8 s32
  height 12 s32
  x     16 s32
  box_y 20 s32
root results_layout 0x80113EE0 ResultsLayout 16 fixed
#   the enable byte of each of the ten rows of a player (the generated block saw the first word), the control kind of each row of a control configuration
#   (the generated block saw the steer kind at +2) and the per-player byte after the field of view word of the split-screen block (unk_80154188 +4..+7; its generated unk_5..unk_7 had no user)
extend arr_80149DA8
  on 0 s8[10]
array unk_8015418C 0x8015418C s8 4 fixed
# ---- round 4, U2-types-model (circuit_session_rebuild, modes/circuit_session_rebuild.c)
#   a standings row (76 bytes, six from 0x80154450, one per racer): id +0 (the computer opponent's driver id, 0..54), place +1, score +2, per race of the
#   schedule the finishing position (3 bits of the saved result, 6 = did not run) +4 and the points that position earns +28 (24 races), and the twelve
#   skill values of an opponent +52; the generated block named only the first byte of each run
extend gShadowTextureId
  races 4 u8[24]
  points 28 u8[24]
  skill 52 s16[12]
#   the skill table of the computer opponents: five rows of twelve words (an opponent takes one row, rows are shuffled among the opponents)
struct SkillRow 48
  skill 0 s32[12]
root skill_rows 0x801117C4 SkillRow 5 fixed
#   the saved scores of a controller port's circuit session (six halfwords a port, from 0x80155148; the count of finished races of a port is the byte
#   at 0x80155140 + port, arr_80155140): the standings are seeded from them when the saved session record's flag is set
struct CircuitScoreRow 12
  score 0 u16[6]
root circuit_score_rows 0x80155148 CircuitScoreRow 4 fixed
# ---- round 4, U2-types-model (car_models_quads_create, audio/car_models_quads_create.c)
#   the four corners of the unit quad that the car overlay polygons take as their positions (0x8011AD90, three floats each; the generated block had the
#   first two floats of three corners); a Vec3 array for prim_alloc
struct QuadCorner 12
  x 0 f32
  y 4 f32
  z 8 f32
root corner 0x8011AD90 QuadCorner 4 fixed
# ---- round 4, U2-types-model: pointer words that the state still held as u32
#   text.bank / text.glyphs (text_t +112 / +128, 0x801497F0 / 0x80149800): the loaded font's metrics (the loader's NlFontMetrics: header, glyph records, kerning rows)
#   and its glyph records (NlFontGlyph, the run behind the header); the loader owns the memory, the model points at it (the converted text_* functions read them
#   through native/font.h)
ptrfield text_t 112 ext:NlFontMetrics
ptrfield text_t 128 ext:NlFontGlyph
#   arr_80150E68[5] (0x80150E7C): the base of the venue object slots venue_placements_spawn walks, 136 bytes each (three scene-node handles at +0, the active
#   halfword at +134); it is a pointer of its own, not an element of the eight-word table around it
struct VenueSlot 136
  object 0 s32[3]
  active 134 s16
#   (round 5: the base of category 5 is element 5 of venue_pool_base below; the table around it is one array of eight pointers)
#   models.obj (ModelRec +8, 0x8012E708 + 68 * i): the scene node's transform, an Xform (3x3 matrix at +0, position at +36). scene_node_create receives the
#   address of the transform embedded in the node's owner (a pool transform, a particle, an object or a menu row) and stores it; every reader
#   (scene_node_world_pos, scene_node_matrix_get, car_anim_slot_update, car_spark_*) goes to the matrix and the position floats. The owners' native records
#   hold the matrix and the position as consecutive floats, so one pointee type serves all of them.
ptrfield ModelRec 8 Xform
# ---- round 4, U2-types-model, part 3: storage for the variables of tools/native/shape_check.tsv that had none (pointer_decided.tsv types each variable by it)
#   the handle table of a heap (heap_handle_alloc: heap_block_alloc(h, 12, 0, 1) for each table after the first; the first is the heap header's tbl_count / tbl_slots /
#   tbl_next): the slot count, the slot array (words, each holding a block's payload address or 0) and the next table
struct HeapHandleTable 12
  count 0 s32
  slots 4 ptr c:HandleSlotArray
  next  8 ptr HeapHandleTable
#   one slot of a handle table: the payload address of the block it names (heap_handle_alloc returns the slot's address; pak_note_load reads the payload through it)
struct HandleSlot 4
  payload 0 ptr
#   a world object node of the venue (venue_object_node_activate, sound_node_state_assign; the "Node.*" names of the ported code): a record of the 112-byte level-object pool.
#   flags +4 (bit 16: moving collision body, bit 8: has a scene record), handle +12 (the scene node handle; the camera view of the same bytes reads its low half as AnimObj.slot),
#   metadata +16 (the index into the 48-byte object model table), matrix +20, texture +88 (index into texframes, -1: none), index +101 (the slot in the per-category pool),
#   state +108 (the node's pool slot: a scene record, a matrix or a 136-byte venue slot, by category)
struct VenueNode 112
  flags    4 u8
  handle  12 s32
  metadata 16 s16
  matrix  20 f32[9]
  texture 88 s16
  index  101 s8
  state  108 ptr

# ---- round 4, U4-frontend-save-text: the text command queue (text_draw_string appends, text_cmd_queue_replay replays)
# the style the queue last recorded: its colour word is at 0x80153F60 (+0x17BC of the track block); amount, x, y, bank (font), mode (line gap) and variant
# (character gap) are the generated members of the same block. The queue itself is 800 bytes at 0x80149DD8 (the generator counted the 752 the sessions touched).
extend track_801527A4
  shadow_color 6076 u32
count text_cmd_buf 800
# the static title text (title_text_draw passes the string at 0x8012029C to text_draw_wrapped): the 12 bytes between the name strings of unk_80120288
array title_text 0x8012029C u8 12 fixed
# the attract-mode text pages (attract_text_draw): 13 rows of 44 bytes, each up to 11 string pointers (the text of the page, static strings of the game's data)
extend arr_80114A0C
  strs 0 ptr[11]
# the pause panel anchor positions (pause_panel_setup): one x / y pair per human player and layout, element ((humans - 1) * 4 + player) of 24-byte records from 0x80117110
struct PausePos 24
  x 0 s32
  y 4 s32
root pause_pos 0x80117110 PausePos 16 fixed
# the entered high-score name (postrace_screen_draw lays out at most 22 characters of it, text_char_count measures up to its terminator): 24 bytes from 0x80143EF0
array entry_name 0x80143EF0 u8 24 fixed

# ---- round 4, U5-pointers-render-physics-track: the camera list at 0x8013C300 (anim_object_start appends the scene-camera objects, camera_scene_dir_get
# walks it) holds words that name path-animated level objects: pool records of level_objects, which a function makes as AnimObj at the word's address
# (n64_obj_at, as anim_path_reset does); a typed pointer member of a global root would resolve to the LevelObject element instead, so the word stays a u32
# the surface record under a car (Car.unk_648, surface_push_apply): the collision polygon the car stands on (a CollPoly of the road table, made with
# n64_obj_at: a typed pointer member of the root Car would be a token, the polygons are loader memory); its flags word (+2) holds the push
# magnitude in bits 11 to 15 and the direction (three s16 scaled by 1/16384) is the first three body words (+4)
# ---- round 4, U5-pointers-render-physics-track (camera/tex_anim_init.c): the texture animation tables of the track data. A scroll / palette row
# (20 bytes, the list of a track ends at the row whose name is 0): the resource name +0 (a string address), kind +9, timer +12, the resolved
# resource data +16. A flipbook sequence (20 bytes, the list ends at count 0): frame count +0, last frame +2, current frame +6, timer +8,
# the timer's reload value +12, the items +16 (12 bytes: resource name +0, resolved resource +4, output image or display list +8).
# (rest6 L16: the name words are pointers to the name string bytes of the track data: `ptr u8`; the resolved resource words stay u32, they hold bank addresses)
struct TexAnimRow 20
  name  0 ptr u8
  first 4 s16
  last  6 s16
  step  8 s8
  kind  9 s8
  ticks 10 s16
  time 12 f32
  data 16 u32
struct TexItem 12 | native=32
  name     0 ptr u8
  resource 4 u32
  output   8 u32
struct TexSequence 20
  count        0 s16
  maximum      2 s16
  direction    4 s16
  current      6 s16
  time         8 f32
  default_time 12 f32
  items       16 ptr TexItem
# (tex_anim_update, 80e61dc44: the table words tex_anim_table[].row / tex_flipbook_table[].sequence point at the roots tex_anim_rows / tex_sequences)
array unk_8011B5AC 0x8011B5AC u16 8

# ---- round 4, U6-objects-race-battle (game/battle/battle_*.c): the battle overlay's per-player HUD and lock-on records (image B BSS)
#   BattleLock: the lock-on markers of one player (268 bytes x 4 from 0x80399120): five scene-node handles (-1: none) from +0, the flash time at +0x108
#   BattleHud: the HUD markers of one player (328 bytes x 4 from 0x80399550): five handles from +0, the centre marker handle at +0x104 (+0x139: its frame,
#   -1: none), +0x138 a flag byte, +0x144 a float timer; both replace the s16 views of the state map (the code reads whole words)
struct BattleLock 268
  handle 0   s32[5]
  xf     20  Xform[5]
  active 260 u32
  flash  264 f32
root battle_lock 0x80399120 BattleLock 4 fixed
struct BattleHud 328
  handle 0   s32[5]
  xf     20  Xform[5]
  centre 260 s32
  centre_xf 264 Xform
  step   312 s8
  frame  313 s8
  flash  314 s16
  scale  316 f32
  ring_timer 320 f32
  timer  324 f32
root battle_hud 0x80399550 BattleHud 4 fixed
#   battle_hud_attach: the HUD draw record of a player is slot 20 of its car_slots_N table (CarSlot: state, handle, index = the player, time, cb = the ROM address of battle_player_hud)
#   the HUD mount offsets of the cars (battle_hud_attach, battle_update, battle_hud3): one row of 13 vectors (a car type each) per weapon, 156 bytes apart from 0x803943A4
#   (row 1 is the HUD marker offset, row 3 the weapon-3 one at +0x1D4); the generated mount_tab had 168-byte records
struct MountVec 12
  v 0 f32[3]
struct MountRow 156
  pos 0 MountVec[13]
root battle_mount 0x803943A4 MountRow 8 fixed
#   battle_scorch_place (game/battle/battle_scorch_place.c): the ring of the scorch marks left by exploding cars (image B, 0x80399A70): a full flag, the next slot, the 25 poly
#   records of the marks (prim_alloc results, NULL: none) and the sprite id battle_scorch_reset registers at +0x68; the generated arr_80399A70 had the 25 words only
struct ScorchRing 108
  full   0   s8
  next   2   u16
  mark   4   ptr[25] PolyRecord
  sprite 104 u16
root scorch_ring 0x80399A70 ScorchRing 1 fixed
#   round 4 (U6, race_prepare_step): the fog colour of a track, three bytes a row, 19 rows (the track slot old_trans_flag is kept below 0x13) from 0x80114658
#   (the generated battle_state had the first row only, as color_r / color_g / color_b)
struct FogColor 3
  r 0 u8
  g 1 u8
  b 2 u8
extend battle_state
  fog 4 FogColor[19:3] ;;   /* the venue light colours 0..18, then the colours of the venue light cheat 19..26 (old_trans_flag 0x13 + 0..7) */
# ---- round 5, lane r5-U2-ghost-slots (results_screen_mode_set).
#   the box rectangles of the post-race screens: for a player count n (1..4) the four records of 48 bytes from 0x801148E8 + (n - 1) * 48, one box per
#   human player (results_screen_mode_set places the per-player boxes with them: x, y, width, height; unlocks_msg_draw centres its text on centre_x / centre_y)
struct ResultsBox 12
  x      0 s16
  y      2 s16
  w      4 s16
  h      6 s16
  centre_x 8 s16
  centre_y 10 s16
root results_player_boxes 0x801148E8 ResultsBox 16 fixed
#   the row cursor of the ghost save screen (ghost_save_update steps it 0..3 with wrapping; results_screen_mode_set clears it on entering mode 4)
global ghost_save_row 0x80144DA0 s32
# ---- round 5, U1-render-chain
#   trk_scenery_cull (game/track/trk_scenery_cull.c): the road-stretch boxes are the ModelNode records behind scene_boxes (pos is the centre the camera is
#   measured from, sibling the link to the next box, -1 ends the chain, minimum / maximum the limits of the box around the centre; maximum[1] only scales
#   the height test). The per-track scenery masks are rodata of the data block: one 128-bit row (four words, a bit per scenery node) per road
#   stretch, the rows of the 19 tracks one after the other from 0x8011B898; the row used when no stretch matches (all bits set) is at 0x8011E75C; the
#   scenery node count of each track follows the rows (0x8011E748, a byte per track).
array scenery_masks 0x8011B898 u32 2988 fixed
array scenery_mask_none 0x8011E75C u32 4 fixed
array scenery_node_count 0x8011E748 u8 19 fixed
#   (the chains of the recorded sessions reach box 154; the mask rows are indexed by the position in the chain, at most 122)
#   the first scenery node of the track (a node index, s16 at 0x80149D90) and the switch that turns all scenery off (s8 at 0x8014061A)
#   (the state map block at 0x80149D90 holds this halfword and, 64 bytes on, the length word of the text command queue written by text_draw_string)
global scenery_first 0x80149D90 s16
global text_cmd_count 0x80149DD0 s32
extend scenery_off
  scenery_disabled 0 s8
#   render chain (render_display_list, scene_node_model_draw, scene_walk, render_view, ui_frame_draw), the records it reads:
#   DlRect: a rectangle in 11.5 fixed point screen units (a node's rect / clip, the display-list texture rectangles); the clip of a node whose flag 0x80000 is set
#   points at a local of scene_node_model_draw while the node is drawn
struct DlRect 8
  x0 0 u16
  y0 2 u16
  x1 4 u16
  y1 6 u16
#   NodeLights: what a scene node's light word points at (the display-list data of its lights: the ambient record (8 bytes) and two lights (16 bytes each));
#   its address goes into G_MOVEMEM words
struct LightDef 16
  raw 0 u8[16]
struct NodeLights 40
  ambient 0 u8[8]
  light 8 LightDef[2:16]
#   scene node (ModelRec, 68 bytes at 0x8012E700), the words scene_walk and scene_node_model_draw read: lights (the count of lights in bits 0..2, the index of their
#   vertex block in bits 3..12), mode (the lighting mode, -1 none), light (the NodeLights record), tex (the texture of each level of detail), rect, clip (the node's
#   texture rectangle and clip rectangle) and pal (the palette record loaded for the node). The record types of the generated model name the same bytes w4, raw_1A,
#   w28_1C, value and sound.
extend models
  lights 4 u32
  mode 26 s16
  light 28 ptr NodeLights
  tex 32 ptr[4] NlTexture
  rect 48 ptr DlRect
  clip 52 ptr DlRect
  pal 56 ptr NlPalette
#   the texture table and the palette table of each model list: the address of the list's first record (36-byte texture records, 24-byte palette records).
#   The texture table is typed (NlTexture, the loader's TXHD record, a late extern struct below): the import makes the records of the bank over the
#   resource block's bytes, whose width, height, flags and image pointer the lookups (MBOX_FindTexture_Err, poly_record_set, tex_anim_*) read
ptrfield arr_80151AE8_t 0 NlTexture
#   The palette table is typed too (NlPalette, the loader's PLHD record, a late extern struct): the records of the bank over the resource block, whose colour
#   pointer the 2D palette load (ui_palette_set) and the palette animations read
ptrfield arr_80138670_t 0 NlPalette
#   the cache of the last projection mode the 3D list set (arr_8017A510 element 4's word at +8: 1 = orthographic, 0 = perspective, -1 = unknown)
global scene_ortho_state 0x8017A638 s32
#   the matrices of the scene walk (scene_walk, render_view): the view matrix (the rotation of the camera as guLookAtF builds it, scaled by the scene's view
#   scale) at 0x80124EF0 (the billboard matrix follows it at 0x80124F30), the copy of it a scaled node multiplies (0x801403D8), and the camera matrix guLookAtF
#   builds before it is converted to the RSP's fixed point format (0x801613F0); 4x4 floats each
root view_mtx 0x80124EF0 Mtx4F 1 fixed
root scaled_view_mtx 0x801403D8 Mtx4F 1 fixed
root look_mtx 0x801613F0 Mtx4F 1 fixed
#   the two bounding boxes scene_walk loads before it culls a pushed sub-list (nodes with flag 0x10 use the first, flag 0x20 the second): eight 16-byte vertices each,
#   rodata of the data block that goes to the RSP as an address (G_VTX, then G_CULLDL over the eight)
root cull_box_flag16 0x8011EF10 VtxRec 8 fixed
root cull_box_flag32 0x8011EF90 VtxRec 8 fixed
#   render_view / ui_frame_draw: the vertex buffer of a frame (3200 vertices of 16 bytes, 51200 bytes at 0x80161498 and 0x8016DC98; vtx_cursor runs through the
#   one of the frame) is output to the RSP, a native object of the display-list family (gfx3d.h vtx_buffer), not a root. The colour of a slot of format 3 is
#   the fourth byte of the table at 0x8011ED08 (ui_frame_draw writes it before the palette set; the four bytes after it are arr_8011ED0C's first entries)
array ui_ia_color 0x8011ED08 u8 4 fixed
# ---- round 5, U3-pak-save (blast_effect_spawn, pak_note_scan, pak_ghost_entry_add, pak_ghost_save, pak_note_check_repair, ghost_save_update)
#   the 50 transforms blast_effect_spawn positions at a car or a point (car_effect_pools_init allocates them with xform_alloc): each word is an element of xform_pool
ptrfield blast_effects_8013C238_t 0 Xform
#   the ghost the save screen offers (ghost_t +0xE8, ghost_save_update, pak_ghost_save, results_screen_step): the entry slot pak_ghost_compress returns (the slot's word is the
#   PakEntry whose data is the ghost block); 0 once it is saved or dropped
ptrfield ghost_t 232 PakEntrySlot
#   the ghost profiles pak_ghost_entry_add makes (4 ports of 16 file entries): 64 handle cells (a pointer to the slot) from 0x8013C128 and 64 slot records (ProfileSlot, 48 bytes) from
#   0x8013E5D8; the cell and the slot of a note are at index port * 16 + file
root ghost_profile_refs 0x8013C128 ProfileRef 64 fixed
root ghost_profile_slots 0x8013E5D8 ProfileSlot 64 fixed
#   the four ghost slots the front end binds (0x80152698: pak_ghost_save clears the one that holds the entry it replaces; ghost_slot_bind sets them): each word is the
#   entry slot (PakEntrySlot) bound to the slot. Replaces slot_table (+0) and the first word of ghost_8015269C.
struct GhostBind 4
  slot 0 ptr PakEntrySlot
root ghost_binds 0x80152698 GhostBind 4 fixed
# ---- round 5, U4-venue-objects (game/camera/voices_update.c)
#   the voice slot flag bytes got names (proposals, from voices_update, voice_request_stop and voices_stop_all): stopping = a stop request is queued (voice_request_stop sets it),
#   key_off_sent = the key-off was sent to the synth, stop_marked = marked for the staged stop (voices_stop_all sets it; voices_update stops one marked voice per call
#   until a quarter of the voices are left), deferred = a request for the voice was postponed this call (set on a failed attempt, cleared at the end of voices_update)
#   the number of voices that ended in each of the last five calls (voices_update: the window shifts up one element per call, element 0 counts the voices released in this call,
#   the oldest element is added to the running total snd_voices_total); the state map had the first and the last element as separate words
array voice_release_history 0x801460C8 s32 5 fixed
# ---- round 5, U4-venue-objects (venue_object_node_activate, venue_object_spawn_node, venue_placements_spawn, model_node_tree_create)
# A venue object is a level object record (Target, 112 bytes) made by venue_object_spawn_node from a placement record. Members it fills, names are proposals:
#   key +8 (the model key of the object: a resource record id, or the key of a placement), base_texture +80 and texture +88 (texture index of the object type, the second
#   is the current one, -1 none), voice +96 (positioned voice, -1 none), phase +104 (a float cleared at spawn), data +108 (the record of the object's category: a pool
#   slot of its category, the coin record for category 6, or the placement record for objects with descriptor flag 1024).
# The per-category pools of the venue (venue_placements_spawn allocates them from the heap: counts +0x80150E28, bases +0x80150E68, record sizes from the byte table
# +0x80117510; the cursor advances by the record size per object; the static tables +0x80118DDC give the record base of the categories without a pool):
array venue_pool_count 0x80150E28 s8 8 fixed
array venue_stride 0x80117510 u8 8 fixed
struct PoolPtrs 32
  p 0 ptr[8]
struct StaticPtrs 44
  p 0 ptr[11]
root venue_pool_base 0x80150E68 PoolPtrs 1 fixed
root venue_pool_next 0x80150E98 PoolPtrs 1 fixed
root venue_static_state 0x80118DDC StaticPtrs 1 fixed
# the model nodes of a venue (the list behind scene_boxes, 104 bytes each, linked by sibling and child indices): the name is inline (the prefix compared with the object
# descriptors), the transform is a matrix and a position, flags +64, the bounding box at +80 and +92
struct ModelNode 104
  name 0 u8[16]
  matrix 16 f32[9]
  pos 52 f32[3]
  flags 64 u32
  sibling 68 s16
  child 70 s16
  key 76 s32
  minimum 80 f32[3]
  maximum 92 f32[3]
# the placement scenes (AnimScene, 36 bytes: the name is inline) and their key records
# the record of a category-4 object in its pool (72 bytes): the first word is the placement scene the object stands for (venue_object_node_activate stores it)
struct VenueSceneRef 72
  scene 0 ptr AnimScene
# the moving-collision shape records the bodies point at (movcoll_body slot `record`, the venue_object_node_activate of a kind-4 object picks row floor(value) of the
# descriptor): 11 rows of 32 bytes from 0x80118C10 (ROM data); the first row after them is the record table of category 0
root movcoll_recs 0x80118C10 MovcollRec 11 fixed
# the object descriptors' name and file words are the addresses of strings (the name prefix a placement is matched against, the model resource name)
ptrfield ObjectModel 0 u8
ptrfield ObjectModel 4 u8
# the node of the model tree being created (model_node_tree_create keeps it for the scene-node callees)
global model_node_current 0x80149D94 ptr
ptrglobal model_node_current ModelNode
# ---- round 5, U5-menu-opaque (hud_coin_icons_draw, race_hud_and_hint_update, game_results_exit, results_player_panel_anim, GetHighScoreName, profile_slots_init)
#   ResultsRow +8 (the slide-in angle the results list filters its rows by, as the options slide list's; the row's z, pos[2], is the value its dim curve takes),
#   ResultsLayout +4 (the box width, whose low halfword the box code reads) and +16 (the box y, likewise): members the results screen code reads
#   the coin counters of the race HUD: two icon records a player (52 bytes: the scene-node handle, the model matrix and position as an Xform at +4, whose
#   position the icon's screen point is written to), four players from 0x801541A8; their screen anchors, x / y for player count n (1 .. 4) and player p at
#   entry (n - 1) * 4 + p of the table at 0x80115E28 (the battle overlay has its own table, 0x80394050); the two resource names the icons are made from
struct CoinIcon 52
  handle 0 s16
  xf     4 Xform
root hud_coin_icon 0x801541A8 CoinIcon 8 fixed
root coin_pos 0x80115E28 SpeedoSlot 16 fixed
root battle_coin_pos 0x80394050 SpeedoSlot 16 fixed
#   the letter grid of the high-score name entry (GetHighScoreName): the string name_entry_80117420.charset points at (54 letters, nine a row, then the terminator): ROM data
extend name_entry_80117420
  charset 0 ptr u8
array name_charset 0x80121178 u8 55 fixed

# ---- rest lane L01 (audio and boot)
#   the format of the video options title text (video_options_title_box_set): a number and a name, ROM data read as a string
array video_title_format 0x80122614 u8 16 fixed
#   the main menu's rows (boot/boot_menu.c): 18 records of 60 bytes from 0x803B6610 (frontend overlay data): the ten menu rows, then the player-count
#   marker row, the scenery text rows, the selection bar and the player-count digits marker; each is a string id (rows 0 to 9: the name table index), the scene
#   object handle, an eased highlight level, and a transform with position
struct MenuRow 60
  string_id 0  u32
  handle    4  s32
  highlight 8  f32
  xf        12 Xform
root menu_rows 0x803B6610 MenuRow 18 fixed
#   main menu scalars the frontend overlay keeps (boot/boot_menu.c): the row spacing, the first row's y and the projection depth the rows are laid out with
#   (0x803B6A54, 0x803B6A5C, 0x803B6A64: f32, next to main_menu_scale / x0 / z), the text style word the row objects take (0x803B6A74), and the
#   blit descriptor table of the menu music (0x803B65B8: one 36-byte descriptor NewMultiBlit reads)
extend fe_ovl
  main_menu_spacing 3396 f32
  main_menu_y0      3404 f32
  main_menu_depth   3412 f32
  main_menu_style   3428 u32
#   the table of the main menu's row names (eight addresses of the resource names a row's string id indexes; 0x803B65F0), the button sequence of the
#   cheat code the menu arms (0x803B41D4, 41 words: the count in the first, then the press and hold masks of each step).
global menu_row_names 0x803B65F0 ptr 8
ptrglobal menu_row_names u8
#   the constants of the main menu layout (frontend overlay rodata, 0x803B93C4..0x803B93FC: f32)
struct MenuConsts 60
  ease_rate        0  f32
  angle_offset     4  f32
  marker_scale     8  f32
  highlight_on     12 f32
  bar_spin         16 f32
  bar_scale        20 f32
  music_blend      24 f32
  scenery_tilt     28 f32
  scenery_a_y      32 f32
  scenery_a_x      36 f32
  scenery_b_turn   40 f32
  scenery_b_x      44 f32
  scenery_c_y      48 f32
  scenery_c_x      52 f32
  scenery_d_x      56 f32
root menu_consts 0x803B93C4 MenuConsts 1 fixed
#   the highlight windows the 3D menu's text draws by (0x803B99C0..0x803B99D0: f32): fade_high / fade_low bound the fade window, hidden_high /
#   hidden_low the window in which a row is not drawn, lit_below the highlight under which a row is drawn in the plain colour
struct MenuFade 20
  fade_high   0  f32
  fade_low    4  f32
  hidden_high 8  f32
  hidden_low  12 f32
  lit_below   16 f32
root menu_fade 0x803B99C0 MenuFade 1 fixed
#   the texture / format names of the main menu (frontend overlay rodata from 0x803B8CD8, each name runs to the next)
#   (lane w6-oracle) title_dim is "CURSOR_B": its end byte and the pad after it are bytes 104..107 (the next block starts at 0x803B8D44)
struct MenuNames 108
  fmt_flat     0  u8[4]
  fmt_projected 4  u8[4]
  scenery_0    8  u8[16]
  scenery_1    24 u8[4]
  scenery_2    28 u8[4]
  scenery_3    32 u8[8]
  row_lit      40 u8[16]
  row_dim      56 u8[8]
  count_lit    64 u8[16]
  count_dim    80 u8[8]
  title_lit    88 u8[8]
  title_dim    96 u8[12]
root menu_names 0x803B8CD8 MenuNames 1 fixed
#   the SELECT MODE screen (boot/boot_mode.c, frontend overlay data): 13 records of 64 bytes from 0x803B42F4 (seven modes, the selection bar at 7, the
#   scenery text rows 8 to 12); a record is the string id (rows 0 to 6: the index into mode_names), the scene object handle, the eased highlight level and a
#   transform with position
struct ModeRecord 64
  string_id 0  u32
  handle    4  s32
  highlight 8  f32
  xf        12 Xform
root mode_records 0x803B42F4 ModeRecord 13 fixed
global mode_names 0x803B42D4 ptr 8
ptrglobal mode_names u8
#   which mode is enabled for a player count: one byte per [(players - 1) * 7 + mode], players 1 to 4 (the ROM indexes from 0x803B4679 with players * 7 + mode)
array mode_enabled 0x803B4680 s8 28 fixed
extend fe_ovl_803B4638
  mode_select_spacing 8  f32
  mode_select_y0      16 f32
global mode_select_depth 0x803B4650 f32
global mode_select_style 0x803B46A4 u32
#   the blit descriptor of the screen's sound (0x803B4654: one 36-byte descriptor NewMultiBlit reads)
global mode_select_blit 0x803B4654 BlitDescriptor
#   (rest4 L14) the sound blit chain of the SELECT MODE screen and the main menu: NewMultiBlit answers a Blit
global mode_screenobj 0x803B467C ptr
ptrglobal mode_screenobj Blit
global menu_obj 0x803B65E0 ptr
ptrglobal menu_obj Blit
#   the constants of the screen's layout (frontend overlay rodata from 0x803B951C: f32)
struct ModeConsts 44
  angle_offset 0  f32
  ease_rate    4  f32
  highlight_on 8  f32
  bar_spin     12 f32
  scenery_tilt 16 f32
  scenery_y    20 f32
  scenery_a_x  24 f32
  scenery_b_turn 28 f32
  scenery_b_x  32 f32
  scenery_c_x  36 f32
  scenery_d_x  40 f32
root mode_consts 0x803B951C ModeConsts 1 fixed
#   the texture names of the screen (frontend overlay rodata from 0x803B8864, each name runs to the next)
struct ModeNames 56
  bar        0  u8[8]
  scenery_1  8  u8[4]
  scenery_2  12 u8[4]
  scenery_3  16 u8[16]
  row_lit    32 u8[16]
  row_dim    48 u8[8]
root mode_names_text 0x803B8864 ModeNames 1 fixed
#   the front-end overlay's start-up, title and after-title screens (boot/boot_frontend.c): flags, handles, blit descriptors (36-byte records NewMultiBlit
#   reads: two for the start-up jingle screen, one for the title, three for the after-title screen) and texts (ROM data read as strings)
global startup_blits 0x803B4284 BlitDescriptor 2
global startup_jingle 0x803B42CC ptr
ptrglobal startup_jingle Blit
global startup_jingle_started 0x803B42D0 u8
global title_choice 0x803B839C s8
global title_pak_count 0x803B83A0 u8
global title_blit 0x803B83A4 BlitDescriptor
global title_music 0x803B83C8 ptr
ptrglobal title_music Blit
global after_title_blits 0x803B6A78 BlitDescriptor 3
global after_title_started 0x803B6AE4 u32
global after_title_music 0x803B6AE8 ptr
ptrglobal after_title_music Blit
global after_title_flag 0x803B6AEC s32
global main_menu_exit_blend 0x803B9400 f32
array menu_row_enabled 0x803B65E4 s8 10 fixed
array title_pak_format 0x803B92B4 u8 20 fixed
array after_title_text 0x803B8D64 u8 48 fixed
array version_format 0x803B87E8 u8 32 fixed

# ---- lane rest-L02 (game/frontend/fe10_mainui.c, fe10_plydraw.c, fe10_ptcird.c)
#   ResultsRow +12: the 3x3 matrix of the row's scene node (the row is the owner scene_node_create is given; the matrix and the position +48 are one Xform).
#   ResultsLayout is rebased on the first word of its 24-byte record (the box the name-entry board makes for each player: x, y, width, height; the results
#   screen reads the y, width, height and x of the same record at +4 .. +16): box_x at +0 is the word the old base (0x80113EE4) put at -4 of the first record.
#   The layout of a list of menu rows (the circuit / players screens at 0x803B5D0C, the name-entry board at 0x80112A98): +0 1.0, +4 the scale, +8 the pitch between
#   rows, +12 the x of the list, +16 the top y, +20 the bottom y, +24 the depth, +28 the camera distance the x and y are projected with.

# ---- lane rest-L16 (game/boot/boot_players.c: the players screen; the same state as rest-L02's fe10_plydraw.c, the same names and records)
#   ResultsRow +12 (the 3x3 matrix of a row's scene node) as in rest-L02.
#   The layout of a list of menu rows (the circuit / players screens at 0x803B5D0C): +0 1.0, +4 the scale, +8 the pitch between rows, +12 the x of the list, +16 the top y,
#   +20 the bottom y, +24 the depth, +28 the camera distance the x and y are projected with.
struct MenuLayout 32
  unit   0 f32
  scale  4 f32
  pitch  8 f32
  x0    12 f32
  top   16 f32
  bottom 20 f32
  depth 24 f32
  dist  28 f32
global players_layout 0x803B5D0C MenuLayout
global board_layout 0x80112A98 MenuLayout

#   the panel of one player of the players screen: 22 rows (the 14 list rows, the cursor marker rows 14 and 15, row 16 and the rows 18 .. 21 are shown and hidden by
#   sub-state, row 17 is the panel itself: angle +0x448, matrix, position), 0x580 bytes, four players from 0x803B470C
struct PlayersPanel 1408
  rows 0 ResultsRow[22:64]
root players_panels 0x803B470C PlayersPanel 4 fixed
#   per player of the players screen: the panel's entry built flag, the sub-state, the snap flag (rows jump to their targets), the panel and row slide speeds,
#   the rows enabled flags (14 a player), how many rows fit, the cursor row, the confirmed flag, the cursor row of the car sub-state, the name pending and dialog flags
array panel_built 0x803BA868 u32 4 fixed
array player_substate 0x803BACE0 u32 4 fixed
array panel_snap 0x803BA888 u32 4 fixed
array panel_slide_speed 0x803BA8A0 f32 4 fixed
array row_slide_speed 0x803BA8F8 f32 4 fixed

#   per player of the players screen: the panel's entry built flag, the sub-state, the snap flag (rows jump to their targets), the rows enabled flags (14 a player),
#   how many rows are shown, the cursor row, the confirmed flag, the cursor row of the car sub-state, the name pending and dialog flags
array panel_built 0x803BA868 u32 4 fixed
array player_substate 0x803BACE0 u32 4 fixed
array panel_snap 0x803BA888 u32 4 fixed
array rows_enabled 0x803BAD40 s8 56 fixed
array rows_visible 0x803BAD78 s8 4 fixed
array cursor_row 0x803BAD80 s32 4 fixed
array confirmed 0x803BADB8 s8 4 fixed
array car_row 0x803BADC8 s8 4 fixed
array name_pending 0x803BADCC s8 4 fixed
array dialog_open 0x803BADD4 s8 4 fixed
#   the name-entry (controls) board: built flag, the blit of its background, the done word (0 running, 2 finished), per player the snap flag, the panel slide speed,
#   the row slide speed, the duplicate-binding flag and the controls-changed byte of each port
global mainui_ready 0x80113ED4 u8
global mainui_blit 0x80113ED8 ptr
ptrglobal mainui_blit Blit
global mainui_done 0x80113EDC u32
array board_snap 0x80154630 u32 4 fixed
array board_slide_speed 0x80154648 f32 4 fixed
array board_row_slide_speed 0x80154FC0 f32 4 fixed
array has_duplicates 0x80149DD4 u8 4 fixed
array controls_changed 0x80139300 s8 8 fixed
#   the descriptor tables NewMultiBlit reads for the board's background (ROM data): 36 bytes each, the race / pause board (81), one player (21), several players (41)

#   the name-entry (controls) board: built flag and the blit of its background
global mainui_ready 0x80113ED4 u8
global mainui_blit 0x80113ED8 ptr
ptrglobal mainui_blit Blit
#   the descriptor NewMultiBlit reads (ROM data): 36 bytes
struct BlitDesc 36
  texname 0 ptr u8
  dulx    4 s16
  duly    6 s16
  width   8 s16
  height 10 s16
  top    12 s16
  bot    14 s16
  left   16 s16
  right  18 s16
  zdepth 20 u32
  alpha  24 u32
  animfunc 28 fn BlitFn
  animid 32 u32
root board_blits_race 0x80112AB8 BlitDesc 81 fixed
root board_blits_solo 0x8011361C BlitDesc 21 fixed
root board_blits_multi 0x80113910 BlitDesc 41 fixed
#   the circuit screen's box (the message box group the text boxes are sized in): the group record
#   the circuit screen: the models-built flag, the scale of the list's text positions, the circuit kind (index of circuit_mode: 0 .. 3) the screen is showing

# ---- lane rest-L03 (fe10_ptres.c, fe10_ptu.c, fe10_ptpg.c)
#   the rows of the records / totals screen overlay (fe_records_list, fe_records_page; fe10_ptrec places the same rows): 64-byte records from 0x803B5F28; a row has
#   its kind (the list column it belongs to), the slide phase the draw tests against the window of the screen, the projected position (x, y, z; z is the depth
#   screen_dim_curve_set takes) and the fade byte (0: hidden)
struct ScreenObject 64
  kind  0  u32
  phase 8  f32
  pos   48 f32[3]
  alpha 60 u8
root screen_objects 0x803B5F28 ScreenObject 18 fixed

# ---- rest lane L04 (game/frontend/fe10_ptend.c, fe10_ptrec.c, fe10_track.c). Changes to the model, all additive except where noted:
#   ResultsBox: raw_8 (u8[4]) became entry_x (s16 at +8, the x the high-score name entry centres on) and raw_a (the two bytes after it)
#   the finish order of the cars is read for up to six cars (the generated block saw four), the SELECT TRACK screen has 48 row records and 20 venue records
count slots_80143F54_s1 6
count fe_ovl_track_rows 48
count fe_ovl_track_venues 20
count arr_803BABC8 7
count arr_803BABE8 7
#   a row of the front-end screens that show 3D rows (RECORDS and TOTALS): +0 the row kind (the index of its name in records_row_names), +4 the scene node (-1: none), +8 the
#   tilt angle, +12 the node's 3x3 matrix, +48 its position, +60 its alpha. 23 rows from 0x803B5F28: 0..10 the records page rows (3..10 the note rows), 11 and 12 the totals rows,
#   12 also the dialog, 13 the confirm marker, 14 the value beside the controller row, 15 and 16 the values beside the totals rows, 17 the title, 18 the heading, 19..22 the labels
struct ScreenRow 64
  kind  0 s32
  node  4 s32
  angle 8 f32
  mat  12 f32[9]
  pos  48 f32[3]
  alpha 60 u8
root records_rows 0x803B5F28 ScreenRow 23 fixed
#   the RECORDS and TOTALS screen's flags: the enabled (selectable) and visible rows of the records page (11 rows) and of the totals page (2 rows), the dialog's text
#   (the note's name or the delete prompt, 13 bytes), the stunt arena shown on the totals page (track 25..28 -> 0..3), the tables of which tracks and which stats a page offers
#   (32 tracks; 6 kinds of 13 stats), the heading blit and the frame box handles, and the three row colours
array records_row_enabled 0x803BA7E0 s8 11 fixed
array records_row_visible 0x803BA7F0 s8 11 fixed
array records_totals_enabled 0x803BA7FC s8 2 fixed
array records_totals_visible 0x803BA7FE s8 2 fixed
array records_dialog_text 0x803BA840 u8 13 fixed
global records_arena 0x803BA860 s8
array records_track_enabled 0x803B6534 s8 32 fixed
array records_stat_enabled 0x803B6554 s8 78 fixed
global records_blit_desc 0x803B6504 BlitDescriptor
global records_blit 0x803B652C ptr
ptrglobal records_blit Blit
global records_box 0x803B6530 ptr
ptrglobal records_box arr_80116DE4_t
global records_node_colour 0x803B65A8 u32
global records_rows_colour 0x803B65AC u32
global totals_rows_colour 0x803B65B0 u32
#   the name of each row model's record (the addresses of strings in the overlay: n64_ptr), indexed by the row kind
global records_row_names 0x803B5EF0 ptr 14
ptrglobal records_row_names u8
#   the screen's constants (the overlay's data): the perspective (view depth; the heading's z), the turn rate and wrap of the heading, the tilt and scale of its matrix, the tilt step and limit
#   of the rows, for the records page and for the totals page; the set-up tilt, the y of the label rows and their x positions (a to d) and the turn of the second one
global records_view_depth 0x803B64FC f32
global records_title_depth 0x803B6500 f32
global records_title_turn 0x803B942C f32
global records_title_tilt 0x803B9430 f32
global records_title_scale 0x803B9434 f32
global records_row_tilt_step 0x803B9438 f32
global records_row_tilt_limit 0x803B943C f32
global records_totals_title_turn 0x803B9440 f32
global records_totals_title_tilt 0x803B9444 f32
global records_totals_title_scale 0x803B9448 f32
global records_totals_tilt_step 0x803B944C f32
global records_totals_tilt_limit 0x803B9450 f32
global records_setup_tilt 0x803B9454 f32
global records_setup_y 0x803B9458 f32
global records_setup_x_a 0x803B945C f32
global records_setup_turn 0x803B9460 f32
global records_setup_x_b 0x803B9464 f32
global records_setup_x_c 0x803B9468 f32
global records_setup_x_d 0x803B946C f32
#   the texture names (strings of the overlay): the title, the heading, the first and the third label; a records row's normal and highlighted texture, the confirm marker's, a totals row's
array records_tex_title 0x803B8C10 u8 16 fixed
array records_tex_heading 0x803B8C20 u8 8 fixed
array records_tex_label 0x803B8C28 u8 4 fixed
array records_tex_label_c 0x803B8C2C u8 4 fixed
array records_row_tex_hi 0x803B8C30 u8 16 fixed
array records_row_tex_lo 0x803B8C40 u8 8 fixed
array records_confirm_tex_hi 0x803B8C48 u8 16 fixed
array records_confirm_tex_lo 0x803B8C58 u8 8 fixed
array records_totals_row_tex_hi 0x803B8C60 u8 16 fixed
array records_totals_row_tex_lo 0x803B8C70 u8 16 fixed
#   SELECT TRACK: the first level of a venue model that the screen replaces while it shows the venue (the saved copy of NlModelLevel: texture, flags, switch distance, display
#   list, vertices), one per row model and the heading; and two words of the screen the generated model has no member for (the venue models are built; the venue the screen shows)
struct ModelLevelSave 16
  tex   0 u16
  flags 2 u16
  dist  4 f32
  dl    8 ptr u8
  vtx  12 ptr u8
root track_level_saves 0x803BAB58 ModelLevelSave 7 fixed
global track_select_models_built 0x803BAAE0 u8
global track_select_target_venue 0x803BAC90 u32

# ---- lane rest-L05: the car-select screen (game/frontend/fe10_car.c) and the circuit-select screen (game/frontend/fe10_ptcir.c).
# Overlay data of the two screens, as the arrays and records the code indexes (names from what the code does with them).
#   the per-car option tables of the car screen: 13 default bytes, then the chosen value of each (player, car) at 13 + 13 * player + car
#   (the generated blocks have the first chosen byte only)
extend car_trans
  current 13 s8[52]
extend car_engine
  current 13 s8[52]
extend car_tire
  current 13 s8[52]
extend car_frame
  current 13 s8[52]
extend car_colour
  current 13 s8[52]
count car_tex_index 201
count arr_80111648 65
count arr_8011168C 65
array car_row_cursor 0x803B28B8 s32 4 fixed
array car_confirm_anchor 0x803B3030 f32 3 fixed
#   the string pool of the car-select overlay (the strings are addressed by their byte offset)
array car_select_text 0x803B83CC u8 645 fixed
#   step, lowest and highest value of a wheel-scale option (the rear one has no highest value in use)
struct WheelLimits 12
  step 0 f32
  low  4 f32
  high 8 f32
root wheel_limits_front 0x803B978C WheelLimits 1
#   the rear one has no highest value in use: its record is the step and the lowest value only (the next word belongs to car_draw_limits)
struct WheelLimitsRear 8
  step 0 f32
  low  4 f32
root wheel_limits_rear 0x803B9798 WheelLimitsRear 1
array car_stats_dirty 0x803B9BA0 u32 4 fixed
struct CarBox 4
  box 0 ptr arr_80116DE4_t
root car_boxes 0x803B9FC0 CarBox 4 fixed
array car_choice 0x803B9FD0 s8 4 fixed
array car_list_pos 0x803B9FD4 s8 4 fixed
array car_list 0x803B9FD8 s8 52 fixed
global car_extra_slots 0x803BA00C s8
global car_slot_base 0x803BA010 ptr
ptrglobal car_slot_base PakEntrySlot
array car_count 0x803BA020 s16 4 fixed
array car_confirmed 0x803BA028 s8 4 fixed
global car_all_confirmed 0x803BA02C s8
global car_confirm_frames 0x803BA030 s32
array car_input_armed 0x803BA048 s8 4 fixed
array car_repeat_armed 0x803BA04C s8 4 fixed
array car_row_count 0x803BA050 s32 4 fixed
struct CarRows 76
  kind 0 u32[19]
root car_rows 0x803BA060 CarRows 4 fixed
array car_part_sound 0x803BA1D0 s32 4 fixed
#   the circuit screen: twelve model records of 64 bytes (rows 0..3, their sub-records 4 and 5, then the trophy pieces), the screen's flags and floats
struct CirModel 64
  id    0  s32
  node  4  s32
  tilt  8  f32
  xform 12 f32[9]
  pos   48 f32[3]
  alpha 60 u8
root cir_models 0x803B30C0 CirModel 12 fixed
global cir_model_names 0x803B309C ptr 9
ptrglobal cir_model_names u8
global cir_built 0x803B33C0 s32
global cir_snap 0x803B33C4 s32
global cir_scale 0x803B33C8 f32
global cir_pitch 0x803B33CC f32
global cir_x 0x803B33D0 f32
global cir_top 0x803B33D4 f32
global cir_bottom 0x803B33D8 f32
global cir_depth 0x803B33DC f32
global cir_trophy_depth 0x803B33E0 f32
#   one 36-byte descriptor of a blit group (NewMultiBlit)

# ---- rest lane L15 (game/frontend/fe10_carsetup.c, game/frontend/fe10_menudraw.c, game/hud/NewMultiBlit.c). Where another lane's block names the same bytes, the line is
#   written as that lane writes it (marked "also L05/L07/L09/L01"): the integration keeps one copy.
#   the car-select screen's flags and per-player arrays (the names car_select_* are the ones L07 and L09 use)
global car_select_blit 0x803B28AC ptr
ptrglobal car_select_blit Blit
array car_select_slot_car 0x803BA018 s16 4 fixed
#   (L15) the list of the 13 cars of a player, in car-select order (13 entries a player, 4 players), the cursor row, the top row of the option window and whether the player's
#   input is armed
array car_select_top_row 0x803BA038 s32 4 fixed
#   (L15) the car ids in the order the list starts from (13 of the 16 bytes of the overlay's data), the camera values the screen sets (1 view / more views: a float triple each),
#   the heading a list entry starts with
array car_select_order 0x803B3010 s8 13 fixed
array car_select_view_params 0x803B9720 f32 6 fixed
global car_select_entry_heading 0x803B973C f32
global car_select_view_scale 0x803B25A8 f32
#   (also L09) the row window of the screen: seven floats the set-up writes
array car_select_row_layout 0x803B25AC f32 7 fixed
#   (also L09) the boxes of the four players
struct CarSelectBox 4
  box 0 ptr arr_80116DE4_t
#   (also L07, with offset added by L15) a car-select list entry (12 bytes; 13 a player from 0x803B9BC8): the highlight (0..1, rises on the selected entry), the heading (radians),
#   the entry's distance from the selected one (the selected one is 0, counted round the list) and the car id
struct CarSelectEntry 12
  highlight 0 f32
  heading   4 f32
  offset    8 s8
  car       9 s8
root car_select_entries 0x803B9BC8 CarSelectEntry 52 fixed
#   (also L07) the two name board matrices of a player (two transforms, 96 bytes a player)
struct NameBoard 96
  board 0 Xform[2:48]
root car_name_boards 0x803B9E40 NameBoard 4 fixed
#   (also L09) the scene nodes of a player's two arrows
struct CarSelectArrowNodes 8
  node 0 s32[2]
root car_select_arrow_nodes 0x803B25CC CarSelectArrowNodes 4 fixed
#   (also L07) the option tables of the car select: 13 default entries then 4 rows of 13 (the current option of each car for each player)
extend car_trans
  defaults 0 s8[13]
  current 13 s8[52]
extend car_engine
  defaults 0 s8[13]
  current 13 s8[52]
extend car_tire
  defaults 0 s8[13]
  current 13 s8[52]
extend car_frame
  defaults 0 s8[13]
  current 13 s8[52]
extend car_colour
  defaults 0 s8[13]
  current 13 s8[52]
#   (also L05) the option tables 6 and 7 of the car select (the tune and the variant a car is built with): 13 defaults, then the current option of each car for each player
count arr_80111648 65
count arr_8011168C 65
#   (also L05) one 36-byte descriptor of a blit group (NewMultiBlit); the car-select screen's group is 38 of them
struct BlitDescriptor 36
  texname  0  ptr u8
  dulx     4  s16
  duly     6  s16
  width    8  s16
  height   10 s16
  top      12 s16
  bot      14 s16
  left     16 s16
  right    18 s16
  zdepth   20 u32
  alpha    24 u32
  animfunc 28 fn BlitFn
  animid   32 u32
global cir_blit_desc 0x803B33E4 BlitDescriptor
global cir_blit 0x803B3408 ptr
ptrglobal cir_blit Blit
global cir_ready 0x803B340C s8
global cir_leave 0x803B3410 s32
global cir_code_dialog 0x803B3414 s8
global cir_confirm_dialog 0x803B3418 s8
global cir_code_wrong 0x803B341C s8
global cir_code_invalid 0x803B3420 s8
global cir_continue_offered 0x803B3424 s8
global cir_started 0x803B3428 s8
global cir_spin 0x803B342C s8
global cir_trophy_names 0x803B3430 ptr 3
ptrglobal cir_trophy_names u8
global cir_trophy_text_names 0x803B343C ptr 3
ptrglobal cir_trophy_text_names u8
global cir_trophy 0x803B3448 s32
global cir_trophy_text 0x803B344C s32
global cir_trophy_tint 0x803B3450 u32
global cir_build_tint 0x803B3458 u32
global cir_row_tint 0x803B345C u32
array cir_text 0x803B8651 u8 407 fixed
struct CirConsts 64
  pivot            0  f32
  highlight        4  f32
  rise             8  f32
  fall             12 f32
  trophy_turn      16 f32
  trophy_scale     20 f32
  tilt             24 f32
  lower_y          28 f32
  model8_x         32 f32
  model9_turn      36 f32
  model9_x         40 f32
  upper_y          44 f32
  model10_x        48 f32
  model11_x        52 f32
  trophy_node_size 56 f32
  trophy_spin_size 60 f32
root cir_consts 0x803B957C CirConsts 1
array cir_trophy_xform 0x803B9A50 f32 12 fixed
global cir_code_cursor 0x803B9A80 s16
global cir_code_length 0x803B9A82 s16
global cir_race_pick 0x803B9A84 s16
global cir_box_width 0x803B9A86 s16
global cir_box_height 0x803B9A88 s16
global cir_box_y 0x803B9A8A s16
global cir_box_top 0x803B9A8C s16
global cir_box 0x803BACF0 ptr
ptrglobal cir_box arr_80116DE4_t
global cir_trophy_speed 0x803BA228 f32
global cir_row_speed 0x803BA22C f32
global cir_row 0x803BACF8 s32
global cir_circuit 0x803BAD38 s32
global circuit_progress 0x803BAD90 ptr
ptrglobal circuit_progress u8
array cir_code_buffer 0x803BAD98 u8 32 fixed
global cir_confirm_yes 0x803BADC4 u8
#   a word of the track and car screens: 0 hides the second circuit row and picks the shorter empty-slot text (set by the overlay's own set-up)

# ---- rest lane L06 (game/frontend/fe10_video.c: the VIDEO screen draw)
#   the text height in pixels of the two message boxes of the adjust view (a halfword each, 4 bytes apart; the box handle words are unk_8011AD60.unk_0 / unk_4)
array video_adjust_box_height 0x8011AD80 s16 2 4 fixed
#   the wrapped text width of each box (a halfword, 40 bytes apart)
array video_adjust_box_width 0x80156988 s16 2 40 fixed
# ---- rest lane L06 (game/frontend/fe10_trackdraw.c: the SELECT TRACK draw callbacks)
#   the row records of the track select screen: 21 rows of labels and 21 of values (42 records of 64 bytes); a row's anchor point is the float triple
#   at +0x30 (x, then the generated y and z), which title_pos_calc projects
extend fe_ovl_track_rows
  x 0x30 f32
#   the title anchor of the screen (three floats title_pos_calc projects)
#   the position table of the selection arrows (screen x, y of arrow k1 in group k2: entry k2 * 4 + k1) and the resource names of the arrow images
#   (two words a kind: normal and selected)
struct ArrowPos 4
  x 0 s16
  y 2 s16
root track_arrow_pos 0x803B9224 ArrowPos 8 fixed
array track_arrow_blit_name 0x803B8294 u32 32 fixed
# ---- rest lane L06 (game/frontend/fe10_ptpak.c: the Controller Pak manager screen)
#   the screen's state in the front-end overlay: set-up flag, the screen's blit, the draw-on flag, the message box kind (0 none, 1 no controller, 2 no pak);
#   the page (0 controller list, 1 note list, 2 delete confirmation, 3 / 4 message pages), the note slots shown, the delete answer, the selected controller,
#   the free pages of its pak, the selected note handle, the note count and the cursor; the 8-row window of the note list (first row, rows, cursor row)
struct FePakOverlay 16
  set_up  0  s8
  blit    4  ptr Blit
  draw_on 8  s8
  msgbox  12 s32
root fe_pak_overlay 0x803B46A8 FePakOverlay 1 fixed
struct FePakPage 24
  page        0  u32
  slots       4  s32
  confirm     8  s8
  port        10 s16
  free_pages  12 s16
  note        16 ptr PakNoteHandle
  note_count  20 s16
  note_cursor 22 s16
root fe_pak_page 0x803B9BB0 FePakPage 1 fixed
struct FePakList 6
  top    0 s16
  rows   2 s16
  cursor 4 s16
root fe_pak_list 0x803B9E38 FePakList 1 fixed

# ---- lane L07 (rest of the conversion), crash_detect: its tuning floats (ROM data), named by what the code compares
#   wheel load levels 1..3: a wheel's load above the first / second / third floor raises the level of the thump
#   body impact: a corner force counts as long above crash_corner_ratio * the crash threshold; with 4 / 3 long corners the impact speed is cut by the summed length * crash_corner_cut_4 / _3
#   roof: the up component of the car's axes below crash_roof_up_slow / crash_roof_up_fast counts as upside down for the slow / fast roof cases
global crash_load_floor_1 0x80124394 f32
global crash_load_floor_2 0x80124398 f32
global crash_load_floor_3 0x8012439C f32
global crash_corner_ratio 0x801243A0 f32
global crash_corner_cut_4 0x801243A4 f32
global crash_corner_cut_3 0x801243A8 f32
global crash_roof_up_slow 0x801243AC f32
global crash_roof_up_fast 0x801243B0 f32
#   (lane L07) the car setup bytes of the header (+8 .. +21: the car id and the option bytes the car select applies to an extra slot in mode 2: car, tire option, paint colour, tyre texture, wheel scales in percent minus 75)
# ---- lane L07, fe10_carfns2 (car select screen, overlay image A): the screen's records, named by what fe_car_frame / fe_car_model / fe_car_stats do with them
#   a car-select list entry (12 bytes; 13 a player from 0x803B9BC8): the highlight (0..1, rises on the selected entry), the heading (radians) and the car id
struct CarSelectEntry 12
  highlight 0 f32
  heading   4 f32
  car       9 s8
root car_select_entries 0x803B9BC8 CarSelectEntry 52 fixed
#   the shown model of a car id (24 bytes, 52 car ids from 0x803BA2F0): shown / hide-pending flags, the sound record state, the paint colour and tyre last applied, the wheel scales last applied
struct CarSelectModel 24
  shown           0 u8
  hide_pending    1 u8
  sound_ready     2 u8
  sound_allocated 3 u8
  sound           4 u32
  paint_r         8 u8
  paint_g         9 u8
  paint_b        10 u8
  tyre           12 s32
  wheel_front    16 f32
  wheel_rear     20 f32
root car_select_models 0x803BA2F0 CarSelectModel 52 fixed
#   the 16 car sound records (12 bytes: resource handle, in-use flag, car id; handle -1 / car -1 when free)
struct CarSoundRecord 12
  handle 0 u32
  in_use 4 u8
  car    5 s8
root car_sound_records 0x803BA230 CarSoundRecord 16 fixed
#   a stat bar of the car select (52 bytes; the panel is shown for one player only, 11 bars from 0x803B2618): the text node (-1 none), the value shown, the node's transform
struct StatBar 52
  node  0 s16
  value 2 s16
  xf    4 Xform
root car_stat_bars 0x803B2618 StatBar 11 fixed
#   the two light records the stat bar nodes use (NodeLights), the header node of the stat panel (a scene node handle, -1 none; its low half is the parent of the bars)
root car_stat_lights 0x803B2858 NodeLights 2 fixed
#   per bar: the option kind it shows (0..4: engine, frame, transmission, tyres, colour) as u16, and per kind the address of the format string of its text
array car_stat_bar_kind 0x803B2600 u16 11 fixed
global car_stat_format 0x803B25EC ptr 5
ptrglobal car_stat_format u8
#   the direction the stat panel's light is taken from (a vector), the name of the stat panel text resource (a string, 16 bytes read)
array car_stat_axis 0x803B303C f32 3 fixed
#   the colours car 1's model is tinted with (flag 1 / flag 0), and the colour word the car parts take (the last byte is the alpha)
array car_tint_colours 0x803B3054 u32 2 fixed
global car_part_colour 0x803B65B4 u32
#   per player: the car shown, the highlighted list entry, the number of cars in the list, the confirmed flag, the part texture, the cursor row; the shown car of the extra (network) slots
array car_select_part_texture 0x803B28B0 s16 4 fixed
array car_select_slot_car 0x803BA018 s16 4 fixed
#   the kind of each row of a player's screen (19 words a player: 1 .. 5 = an option row the stat bars show, 11 = the turntable row)
struct CarSelectRows 76
  kind 0 s32[19]
#   the two name board matrices of a player (two transforms, 96 bytes a player)
struct NameBoard 96
  board 0 Xform[2:48]
root car_name_boards 0x803B9E40 NameBoard 4 fixed
#   the option tables of the car select: 13 default entries then 4 rows of 13 (the current option of each car for each player): the rows replace `current`
extend car_trans
  defaults 0 s8[13]
  current 13 s8[52]
extend car_engine
  defaults 0 s8[13]
  current 13 s8[52]
extend car_tire
  defaults 0 s8[13]
  current 13 s8[52]
extend car_frame
  defaults 0 s8[13]
  current 13 s8[52]
extend car_colour
  defaults 0 s8[13]
  current 13 s8[52]
#   ROM constants of fe_car_frame / fe_car_stats (floats)
global car_select_neg_pi 0x803B9674 f32
global car_select_pi 0x803B9678 f32
global car_select_two_pi 0x803B967C f32
global car_select_settle_heading 0x803B9680 f32
global car_select_confirm_step 0x803B9684 f32
global car_select_confirm_offset 0x803B9688 f32
global car_turntable_bias_in 0x803B968C f32
global car_turntable_upper 0x803B9690 f32
global car_turntable_rate_a1 0x803B9694 f32
global car_turntable_rate_a2 0x803B9698 f32
global car_turntable_lower 0x803B969C f32
global car_turntable_rate_b1 0x803B96A0 f32
global car_turntable_rate_b2 0x803B96A4 f32
global car_turntable_rate_c1 0x803B96A8 f32
global car_turntable_rate_c2 0x803B96AC f32
global car_turntable_rate_d1 0x803B96B0 f32
global car_turntable_rate_d2 0x803B96B4 f32
global car_turntable_bias_out 0x803B96B8 f32
global car_select_spin_rate 0x803B96BC f32
global car_select_tilt 0x803B96C0 f32
global car_select_y_hatch_single 0x803B96C4 f32
global car_select_y_hatch_split 0x803B96C8 f32
global car_select_y_single 0x803B96CC f32
global car_select_y_split 0x803B96D0 f32
global car_select_mirror_roll 0x803B96D4 f32
global car_select_mirror_scale 0x803B96D8 f32
global car_select_board_tilt_a 0x803B96DC f32
global car_select_board_tilt_b 0x803B96E0 f32
global car_select_board_y_single 0x803B96E4 f32
global car_select_board_y_split 0x803B96E8 f32
global car_stat_gain 0x803B9628 f32
global car_stat_turn_a 0x803B966C f32
global car_stat_turn_b 0x803B9670 f32
#   the paint colour of each car id for each player (green: u8; blue: s8; 13 cars a player, 4 players; the red one is car_tex_index[149 + 13 * player + car]), the shown model id of each car id (52, the table the car select and the race slots share)
array car_paint_green 0x80111655 u8 52 fixed
array car_paint_blue 0x80111699 s8 52 fixed
array car_model_slot 0x80142B08 s16 52 fixed

# ---- lane L08, boot_sched (the RCP scheduler of the libultra-style module at 0x80000450..0x80001350, boot/boot_sched.c)
#   A scheduler task record (OSScTask, 88 bytes): next in its list, state flags (+4: 1 RSP pending, 2 RDP pending, 0x10 yield requested, 0x20 yielded), task
#   flags (+8: low three bits the kind, 0x20 swap the frame, 0x40 final task of the frame), the frame buffer to swap to, the embedded OSTask (+0x10: its type,
#   1 graphics / 2 audio, and at +0x38 / +0x3C the RDP output buffer and the pointer to its size), the reply queue and message. The RDP output size is a u64
#   in two words that the task points at.
struct OSScSize 8
  high 0 u32
  low  4 u32
struct OSScTask 128 heap
  next        0x00 ptr OSScTask
  state       0x04 u32
  flags       0x08 u32
  framebuffer 0x0C u32
  task_type   0x10 u32
  task_flags  0x14 u32
  ucode_boot  0x18 u32
  ucode_boot_size 0x1C u32
  ucode       0x20 u32
  ucode_size  0x24 u32
  ucode_data  0x28 u32
  ucode_data_size 0x2C u32
  dram_stack  0x30 u32
  dram_stack_size 0x34 u32
  rdp_buffer  0x38 u32
  rdp_size    0x3C ptr OSScSize
  data_ptr    0x40 u32
  data_size   0x44 u32
  yield_data_ptr 0x48 u32
  yield_data_size 0x4C u32
  reply_queue 0x50 ptr ext:OSMesgQueue
  reply_msg   0x54 ptr s16
  commands    0x58 u32
  reply_kind  0x5C s16
  next_framebuffer 0x7C u32
#   The scheduler (OSSched, 0x284 bytes at 0x8002E8E8): the retrace message (type 1) and the pre-NMI message (type 4) it hands to its clients, the interrupt
#   queue (OSMesgQueue, 24 bytes) with its 8 slots, the command queue with its 8 slots, the scheduler thread (OSThread, 432 bytes), the client list head,
#   the audio and graphics task lists (head and tail), the tasks the RSP and RDP are running, the retrace count and the audio flag (1: an audio task is queued).
#   rest lane L01: the scheduler's two queues and its thread are platform objects (platform.h: OSMesgQueue with its slot buffer, OSThread) that bs_create_scheduler makes and the
#   members point at; a client of the scheduler (OSScClient: the next client, the queue its retrace message goes to) is the caller's own record.
struct OSScClient 8
  next   0x00 ptr OSScClient
  queue  0x04 ptr ext:OSMesgQueue
struct OSSched 644
  retrace_msg      0x000 u16
  prenmi_msg       0x020 u16
#   (the interrupt and command queues +0x40 / +0x78 and the thread +0xB0 are the platform's: native-only, out of the table, M4-triage)
  interrupt_queue  0x040 native:ptr ext:OSMesgQueue | flag=assert
  command_queue    0x078 native:ptr ext:OSMesgQueue | flag=assert
  thread           0x0B0 native:ptr ext:OSThread | flag=assert
  client_list      0x260 ptr OSScClient
  audio_head       0x264 ptr OSScTask
  gfx_head         0x268 ptr OSScTask
  audio_tail       0x26C ptr OSScTask
  gfx_tail         0x270 ptr OSScTask
  rsp_task         0x274 ptr OSScTask
  rdp_task         0x278 ptr OSScTask
  retrace_count    0x27C u32
  audio_pending    0x280 u32
root sched 0x8002E8E8 OSSched 1
#   rest lane L01 (kernel): the video mode records of libultra (OSViMode, 80 bytes: the type, the nine common registers, the two field register sets). The table the game
#   selects from by index (osViModeTable, 0x8002B1B0, 56 records: NTSC, PAL, MPAL and FPAL, 14 each; bsp_vi_mode_index picks 0, 14 or 28) and the three default modes of osViInit (PAL, MPAL, NTSC LAN1, 0x8002C4E0). The field names are libultra's.
struct OSViFieldRegs 20
  origin     0x00 u32
  y_scale    0x04 u32
  v_start    0x08 u32
  v_burst    0x0C u32
  v_intr     0x10 u32
struct OSViMode 80
  type       0x00 u32
  ctrl       0x04 u32
  width      0x08 u32
  burst      0x0C u32
  v_sync     0x10 u32
  h_sync     0x14 u32
  leap       0x18 u32
  h_start    0x1C u32
  x_scale    0x20 u32
  v_current  0x24 u32
  field      0x28 OSViFieldRegs[2:20]
root vi_mode_table 0x8002B1B0 OSViMode 56 fixed
root vi_default_modes 0x8002C4E0 OSViMode 3 fixed
#   the pending video mode change (vi_mode_tick, boot/boot_sched.c): the swaps left before it takes effect, and the address of the OSViMode record to set (a row of the ROM's mode table)
#   (the pending video mode change is element 3 of gViewportOffsetXExtra: the swaps left are the halfword at its +0, the OSViMode address is unk_4)
count gViewportOffsetXExtra 8

# ---- rest lane L09: the car-select screen (game/frontend/fe10_carfns1.c) and the cheats screen (game/frontend/fe10_cheats.c)

# ---- lane L14 (frontend/fe10_cardraw.c): the draw callbacks of the car-select screen. Names are proposals (from what the code does with the words); the
# records and arrays shared with the other car-select lanes keep the names those lanes use (L05, L07, L09), so the integrator finds the same line.
#   One element of the car-select screen: a scene-node pair shown for a row or a title piece (64 bytes). kind is the row kind (rows only), node the scene node
#   (-1 none), level the row's highlight (the turntable's spin angle), the 3 x 3 matrix and position the node is placed with, alpha the row's fade.
struct CarSelectElement 64
  kind   0  u32
  node   4  s32
  level  8  f32
  matrix 12 f32[9]
  pos    48 f32[3]
  alpha  60 u8
#   Per player (four, 2816 bytes each): the 19 option rows, their 19 echoes (the second node pair of every row), then the six title pieces (banner,
#   turntable, the two player-ready marks, the two all-ready marks).
struct CarSelectScreen 2816
  rows    0    CarSelectElement[19:64]
  echoes  1216 CarSelectElement[19:64]
  titles  2432 CarSelectElement[6:64]
root car_select_screens 0x803AF9A8 CarSelectScreen 4 fixed
#   the row kinds a player's option list holds (the first row_count of the 19 words)
struct CarSelectRowKinds 76
  kind 0 u32[19]
#   four stat factors (a 16-byte record), one record per option of a car part; the product over the five parts of a player's choices is car_select_stats
struct CarSelectFactors 16
  v 0 f32[4]
root car_select_stats 0x803BA190 CarSelectFactors 4 fixed
root factor_colour 0x803B28C8 CarSelectFactors 8 fixed
root factor_trans 0x803B2948 CarSelectFactors 3 fixed
root factor_engine 0x803B2978 CarSelectFactors 9 fixed
root factor_tire 0x803B2A08 CarSelectFactors 5 fixed
root factor_frame 0x803B2A58 CarSelectFactors 16 fixed
#   the option chosen for a car part: the table is a row of 13 defaults (one byte a car) and a row of 13 a player after it (the generated block has the
#   first byte of the first player's row as `current`): choice[13 * player + car]

#   four stat factors (a 16-byte record), one record per player: the product over the five parts of the player's choices
struct CarSelectFactors 16
  v 0 f32[4]
root car_select_stats 0x803BA190 CarSelectFactors 4 fixed
global car_select_rows_built 0x803B9B90 u32 4
global car_select_ghost_rows 0x803AF980 u32
global car_extra_slots 0x803BA00C s8
array car_select_part_texture 0x803B28B0 s16 4 fixed
#   layout constants the overlay's data holds: the row window (camera scale, row pitch, x, window top, window bottom, focal length, plane depth)
array car_select_row_layout 0x803B25AC f32 7 fixed
#   the string pool of the car-select overlay (the strings are addressed by their byte offset)
array car_select_text 0x803B83CC u8 645 fixed
#   the colours a player's stat bars and swatches show: three RGBA entries a player (one per paint slot); the paint table they are read from is arr_801226C0
struct Rgba8 4
  r 0 u8
  g 1 u8
  b 2 u8
  a 3 u8
struct CarSelectSwatches 12
  slot 0 Rgba8[3:4]
root car_select_swatches 0x803B9B60 CarSelectSwatches 4 fixed
#   the option chosen for a car part: each table is 13 default bytes (one a car) and 13 a player after them (choice[13 * player + car] after the defaults); the
#   five part tables gain the choices (as the car-select lane L09 names them), the parameter table is car_param_idx.v (13 + 13 * player + car), the three tables from
#   0x8011157C (two texture options, the first paint slot, 68 bytes apart) are the curated byte array car_tex_index and the choices of the other two paint slots
#   follow their 13 default bytes (arr_80111648, arr_8011168C)
#   the scene nodes of a player's two arrows, and of the eleven car previews of player 0 (52 bytes each: node, shadow node)
struct CarSelectArrowNodes 8
  node 0 s32[2]
root car_select_arrow_nodes 0x803B25CC CarSelectArrowNodes 4 fixed
global car_select_rows_built 0x803B9B90 u32 4
#   the easing steps: 0 .. 3 the camera height of a player, 4 .. 7 the row y of a player
global car_select_ease_step 0x803BA200 f32 8
global car_select_option_mask 0x803B3020 s8 16
global car_select_ghost_rows 0x803AF980 u32
global car_select_row_names 0x803AF984 ptr 9
ptrglobal car_select_row_names u8
global car_select_row_color 0x803B305C u32
global car_select_split_scale 0x803B3060 f32
global car_select_fade_color 0x803B3064 u32
global car_select_title_node 0x803B25C8 s32
global car_select_blit 0x803B28AC ptr
ptrglobal car_select_blit Blit
global car_select_open 0x803B28A8 u8
#   layout constants the overlay's data holds: the row window (camera scale, row pitch, x, window top, window bottom, focal length, plane depth), the highlight
#   (turntable period, turntable scale, tilt, highest level, rise per second, fall per second) and the title pieces (tilt, then positions)
array car_select_row_layout 0x803B25AC f32 7 fixed
array car_select_highlight_layout 0x803B9610 f32 6 fixed
array car_select_title_layout 0x803B96F8 f32 10 fixed
#   the texture names of the screen's pieces (strings in the overlay's data)
#   a model record of the car-select screen (24 bytes, 52 of them from 0x803BA2F0): fe_car_models_reset clears them
# the cheats screen: the screen's blit and the code record in play (the 21 code records of 164 bytes: the cheat codes are a sequence of words), the menu
# value of the first item (the tail lock)
struct CheatCode 164
  words 0 u32[41]
root cheat_codes 0x803B3460 CheatCode 22 fixed
global cs_handle 0x803B3090 ptr
ptrglobal cs_handle Blit
global cheat_seq 0x803B4278 ptr
ptrglobal cheat_seq CheatCode
extend cheats
  tail_lock_value 0 s16
# the car-select screen's saved-ghost slots: sbase points at the three slots (the same table as ghost.compressed)
ptrglobal sbase PakEntrySlot

# ---- lane L11 (race_player_update): the camera tables of the viewports and the viewed-car cursor's wrap count.
#   unk_801106A0.last_clock: the race clock of the last automatic view change of each of the four viewports (0x801106A4 ..; the hold times of the viewports follow in cam_hold, the fourth one in arr_801106C0[0])
extend unk_801106A0
  last_clock 4 f32[4]
# ---- lane L11 (race_respawn_place): the time of the last placement of each car in a battle arena (0x80117360, the word after the random seed)
array arena_last_placed 0x80117360 f32 4 fixed

# ---- lane L12 (frontend/fe10_trackframe.c): the SELECT TRACK screen of the front-end overlay. Names are proposals (from what the code does with the
# words); the constants named below are f32 values of the overlay's data (tuning values of the screen), read-only.
#   the row list: the 21 rows are the 64-byte records 0..20 of fe_ovl_track_rows, the second text of row k is record 21 + k (the generated block saw 34);
#   a record: scene node handle +4 (its low halfword is the node index the text calls take), highlight +8, the text's matrix +12, position +48 / +52 / +56, alpha +60
extend fe_ovl_track_rows
  matrix 12 f32[9]
  x 48 f32
#   the venue records (72 bytes, 20 of them: 18 venues, the heading as record 19): the screen offsets +4 / +8, the model's matrix +24 (record 19's is the venue-copy
#   model), its position +60 / +64 / +68 (members of the generated block)

#   the name of each car (address of its string), the position of the waiting text, the limits and divisors of the screen's draws
global car_name_strings 0x80110D70 ptr 13
ptrglobal car_name_strings u8
array car_select_wait_pos 0x803B3048 f32 3 fixed
array car_draw_limits 0x803B97A0 f32 10 fixed

# ---- lane L14 (frontend/fe10_tracksetup.c): set-up of the SELECT TRACK screen of the front-end overlay. Names are proposals (from what the code does with the
# words); the records the screen's draw lane (L12, fe10_trackframe.c) names keep its names and member lines.
#   the row list: the 48 screen records of 64 bytes (records 0..20 the rows, 21..41 their second texts, 42..47 the heading, the arrow and the button pieces): kind
#   +0 (an index into track_row_names), the scene node handle +4 (-1: none), the text's matrix +12, position +48 / +52 / +56
extend fe_ovl_track_rows
  matrix 12 f32[9]
  x 48 f32
  kind 0 u32
count fe_ovl_track_rows 48
#   the venue records (72 bytes, 20 of them: 18 venues, the heading as record 19): the scene node handle +0, the target scale +20, the model's matrix +24, its position +60
extend fe_ovl_track_venues
  x_off 4 f32
  y_off 8 f32
  matrix 24 f32[9]
count fe_ovl_track_venues 20
#   the list's transform (matrix, position) and the spin angle before it; the name object's transform (matrix, position); the camera's y
global track_name_xform 0x803BAC30 Xform
global track_camera_y 0x803B9A94 f32
#   the blend between the shown venue and the new one (0 .. 1)
global track_venue_blend 0x803BACCC f32
#   the list window: x, upper and lower y, the depth the rows are placed at and the depth the list origin is scaled by
global track_list_x 0x803B7724 f32
global track_list_y_high 0x803B7728 f32
global track_list_y_low 0x803B772C f32
global track_row_depth 0x803B7730 f32
global track_list_depth 0x803B7734 f32
#   tuning values of the overlay's data: spin range of the venue models, tilt angles, scales, the highlight ramp, the sky turn
global track_venue_tilt 0x803B92C8 f32
global track_venue_current_scale 0x803B92CC f32
global track_model_tilt 0x803B92D0 f32
global track_name_tilt 0x803B92D4 f32
global track_spin_range 0x803B92D8 f32
global track_blend_tilt_in 0x803B92DC f32
global track_blend_tilt_out 0x803B92E0 f32
global track_list_spin_range 0x803B92E4 f32
global track_list_scale 0x803B92E8 f32
global track_list_tilt 0x803B92EC f32
global track_highlight_max 0x803B92F0 f32
global track_highlight_rise 0x803B92F4 f32
global track_highlight_fall 0x803B92F8 f32
global track_sky_down_speed 0x803B92FC f32
global track_sky_down_wrap 0x803B9300 f32
global track_sky_up_wrap 0x803B9304 f32
global track_sky_up_speed 0x803B9308 f32
#   positions of the venue models: the name object (x, y, z), the venue origin, the offset the blend moves to, the offset of the models drawn in the list; the camera y of each venue
global track_name_pos 0x803B832C f32 3
global track_venue_origin 0x803B8338 f32 3
global track_venue_focus 0x803B8344 f32 3
global track_venue_draw_offset 0x803B8388 f32 3
array track_venue_camera_y 0x803B7A20 f32 19 fixed
#   the text style of the rows (a colour word, the alpha in the low byte) and the names of the four row-text resources (lit / dim, first and second text)
global track_text_color 0x803B8398 u32
array track_text_name_lit 0x803B9284 u8 16 fixed
array track_text_name_dim 0x803B9294 u8 8 fixed
array track_text2_name_lit 0x803B929C u8 16 fixed
array track_text2_name_dim 0x803B92AC u8 8 fixed
#   per venue: the name of its sound blit owner and the resource name of its heading text; the owner record of the second sound
array track_venue_blit_owner 0x803B7788 u32 19 fixed
global track_venue_name 0x803B7738 ptr 19
ptrglobal track_venue_name u8
#   the light of the venue sound blit: the colour and its alpha (the blit's alpha is copied from it), four cleared bytes; the blit image points at +8; track_light_ref holds its address
struct TrackLight 32 | native=40
  color 0x0 u8[3] | at=0
  alpha 0x3 u8 | at=3
  clear 0x4 u8[4] | at=4
  palette.name 0x8 u8[16] | at=8
  palette.first 0x18 u8 | at=24
  palette.last 0x19 u8 | at=25
  palette.spare 0x1A u16 | at=26
  palette.colors 0x1C ptr | at=32
  @c u8 color[3];
  @c u8 alpha;
  @c u8 clear[4];
  @c NlPalette palette;
  @assert _Static_assert(sizeof(TrackLight) == 40, "TrackLight size");
  @assert _Static_assert(offsetof(TrackLight, color) == 0, "TrackLight.color");
  @assert _Static_assert(offsetof(TrackLight, alpha) == 3, "TrackLight.alpha");
  @assert _Static_assert(offsetof(TrackLight, clear) == 4, "TrackLight.clear");
  @assert _Static_assert(offsetof(TrackLight, palette) == 8, "TrackLight.palette");
cdoc TrackLight . The light colour (color, alpha, then four zero bytes) is the colour table of the palette record
cdoc+ TrackLight that follows it: the venue sound blit of SELECT TRACK draws with that record as its palette (blit image), whose colors point back at color.
global track_light 0x803BA1E0 TrackLight
global track_light_ref 0x803BA1FC ptr
ptrglobal track_light_ref TrackLight
#   the venue models' buffers: per track (the heading is record 6) the display list cursor +8 and the vertex block +12 the draw code recolours; the blocks of the
#   copy the venue load makes (vertices, display list) and their sources in the overlay's data, per track
root track_venue_dl 0x803BAAE8 TrackVenueDl 7 fixed

global track_venue_blend 0x803BACCC f32
#   per venue: the camera height of its view, and the resource name of its model (the entry after the 19 venues is the heading's)
array track_venue_camera_y 0x803B7A20 f32 19 fixed
global track_venue_name 0x803B7738 ptr 20
ptrglobal track_venue_name u8
#   the venue models' buffers: per track (the heading is record 6) the model level the draw code takes (the texture and flags halfwords, the switch distance, the display list
#   and the vertex block, as the level of the loader's model record), the copy of the model's own level the set-up replaces, and the buffers as the game heap handed them out
#   (the display list is written at the aligned address, the first vertex words point at the unaligned one)
struct TrackVenueDl 16
  tex 0 u16
  flags 2 u16
  dist 4 f32
  dl 8 ptr GfxCmd
  verts 12 ptr VtxRec
global track_vertex_block 0x803BAC00 ptr
ptrglobal track_vertex_block u8
global track_dl_block 0x803BABE0 ptr
ptrglobal track_dl_block u8
global track_vertex_src 0x803BABE8 ptr 6
ptrglobal track_vertex_src u8
global track_dl_src 0x803BABC8 ptr 6
ptrglobal track_dl_src u8

# ---- lane L12 (input/prompt_box_update.c): the strings of the main segment's data the prompt box code formats and joins with: the format of the player title
# and the joiners between the two language strings of a message, per prompt mode (read-only data, a few bytes each)
array prompt_player_fmt 0x80121060 u8 16 fixed
array prompt_join_mode_1 0x80121070 u8 4 fixed
array prompt_join_mode_3 0x80121074 u8 4 fixed
array prompt_join_mode_4 0x80121078 u8 4 fixed
array prompt_join_mode_6 0x8012107C u8 4 fixed
array prompt_join_mode_9 0x80121080 u8 8 fixed
array prompt_join_mode_15 0x80121088 u8 4 fixed

# ---- lane L12 (battle/battle_scorch_place.c): the battle overlay's data the scorch mark is made from: the mark's four vertices (12 floats) and the colour words of
# the fade table (the mark's, then the four records after it)
array scorch_vertices 0x80394888 f32 12 fixed
array scorch_fade 0x803948B8 u32 5 fixed

#   the line-of-sight matrix of the human players in battle mode (race_frame_human_visibility): 4 x 4 bytes, row i column j
array los 0x801613C0 u8 16 fixed
#   rf_car_quad (rf_quad.c): the constants of the battle marker's placement on the screen (angle limits, wrap offsets and width factors) and the colour
#   bytes of the quads: the neutral colour (three bytes), the battle alpha table (12 bytes) and the quad's base colour word
global marker_depth 0x80123904 f32
global marker_height_ratio 0x80123908 f32
global marker_side_fraction 0x8012390C f32
global marker_left_far 0x80123910 f32
global marker_side_width 0x80123914 f32
global marker_left_limit 0x80123918 f32
global marker_left_wrap 0x8012391C f32
global marker_right_limit 0x80123920 f32
global marker_right_wrap 0x80123924 f32
global marker_centre_width 0x80123928 f32
global marker_right_far 0x8012392C f32
global marker_right_width 0x80123930 f32
global marker_edge_ref 0x80123934 f32
array quad_neutral_rgb 0x8011B568 u8 3 fixed
array quad_battle_alpha 0x8011B56C u8 12 fixed
global quad_base_colour 0x8011B578 u32

# ---- lane rest-L13 (race/sim_step.c, stunt_frame.c, race_init.c, race.c, race_load.c)
#   the AI car schedule of race_sim_step: rows of three halfwords (cars to step on each tick, -1 ends a row), 12 rows up to the next block (arr_80120EBC)
array ai_schedule 0x80120E74 s16 36 fixed
#   the times of a stunt trick record (race_stunt_frame): take-off, landing and the same for two-wheel driving, and the start of the combo clock
extend stunt_tricks
  air_start 52 f32
  air_end 56 f32
  two_wheel_start 60 f32
  two_wheel_end 64 f32
  combo_start 84 f32
#   the part tables a race reads for each car (race_init): row 0 is the default of each of the 13 cars (`defaults`), rows 1 to 4 (13 bytes each, from +13) are
#   the part a local player chose (`chosen`, row - 1 times 13 plus the car); the stride of the four tables is 0x44, the fifth is car_tex_index

#   the screen's words: the venue shown in the list, the carousel's size and the selection in it, the row cursor, the first row shown, the number of rows (the kind of each
#   is fe_ovl_track_select[n].row_kind), a byte the set-up clears while the list is not moving, the spin angle of the list, the camera of the list
global track_list_venue 0x803BA84E s16
global track_carousel_count 0x803BA852 s16
global track_carousel_index 0x803BA856 s16
global track_row_cursor 0x803BA85A s16
global track_row_top 0x803BA878 s16
global track_row_count 0x803BA898 s16
global track_list_moving 0x803BA910 s8
global track_spin_angle 0x803BA220 u16
global track_spin_fraction 0x803BA222 s16
array track_list_camera 0x803BAE10 f32 3 fixed
#   the screen objects exist (set after the 48 records are made); the resource handle of the track the venue model is built from (-1: none)
global track_objects_ready 0x803B7714 u32
global track_venue_resource 0x803B7CDC s32
#   which venues are offered (a byte a venue, 0 .. 18) and, per game mode (seven), which of the 21 rows are shown by default
array track_venue_offered 0x803B8314 s8 19 fixed
struct TrackRowDefaults 84
  row 0 s32[21]
root track_row_defaults 0x803B77D4 TrackRowDefaults 7 fixed
#   the colour word of the screen's scene nodes, the resource names of the row texts (nine, by row kind) and of the screen's pieces (FOG, BUTTON_TITLE, CURSOR, A1, B1)
global track_row_node_color 0x803B8394 u32
global track_row_names 0x803B6AF0 ptr 9
ptrglobal track_row_names u8
array track_screen_names 0x803B9260 u8 36 fixed
#   the colour of the track outline's vertices, the position of the venue objects (track, heading, stunt arena, battle arena: three floats each) and the screen's tuning
#   values (tilt and turn angles, positions of the arrow and button pieces, the outline's scale and its raise at the last segment)
array track_ribbon_colour 0x803B8354 u8 4 fixed
array track_race_pos 0x803B8358 f32 3 fixed
array track_heading_pos 0x803B8364 f32 3 fixed
array track_stunt_pos 0x803B8370 f32 3 fixed
array track_battle_pos 0x803B837C f32 3 fixed
array track_setup_values 0x803B930C f32 18 fixed
#   the descriptor table of the screen's blit group (17 descriptors of 36 bytes: NewMultiBlit's table)
root track_blit_descriptors 0x803B7A6C BlitDescriptor 17 fixed

# ---- lane L14 (save/pak_ghost_save.c): the note name of a ghost is "<profile note name><player + 1><suffix>" (sprintf of the format and one of two suffixes by the mode byte): ROM strings
array ghost_note_format 0x801211E4 u8 8 fixed
array ghost_note_suffix_mode_set 0x801211EC u8 4 fixed
array ghost_note_suffix_mode_clear 0x801211F0 u8 4 fixed
#   (rest5 L04) the extension of a ghost note file (pak_ghost_save hands it to the note open, which encodes 4 characters of it)
array ghost_note_ext 0x801211F4 u8 4 fixed
#   (rest5 L04) names of two placeholder tables only the pak files use: the per-port "scanned" flags of pak_note_scan (4 bytes of the 8) and the rumble pulse patterns (bit i = motor on in phase i, levels 0 to 9)
array pak_ports_scanned 0x80117434 s8 4 fixed
#   (rest5 integrate) the other four bytes of that table: the tire mark colour of car_skids_update (red, green, blue, alpha of a skid segment on terrain other than 0)
array skid_mark_rgba 0x80117438 s8 4 fixed
array rumble_patterns 0x8011ECEC u16 10 fixed

root car_select_blits 0x803B2AB8 BlitDescriptor 38 fixed
#   (also L05) the option rows of the car select reach 201 entries of the texture index table
count car_tex_index 201
#   (L15) the record names of the two arrow models of a player (two strings, 12 bytes apart)
#   (L15) the strings of the race HUD in the main image's data (format strings and texture names, 0x80120D9C..0x80120E67), addressed by their byte offset in the pool:
#   rev meter textures (2 players, 3 or more), the finish panel formats (stunt score, time trial name, time trial finish time, battle count, best lap and time, panel), the
#   coin count format, the radar and track map textures, the lap count formats (shadow, face) and the short segment message of the AI
array hud_text 0x80120D9C u8 204 fixed
#   (L15) the image record every blit without a texture shows (its address is the image handle of an empty blit)
global blit_empty_image 0x80110664 u32
# ---- L15, fe10_menudraw.c: the draw callbacks of the CHEATS, SELECT MODE and SELECT PLAYERS screens
#   (also L09) the menu value of the first cheat item
extend cheats
  tail_lock_value 0 s16
#   (also L04) a record of the front-end screens that show 3D rows: +0 the kind, +4 the scene node (-1: none), +8 the tilt angle, +12 the node's 3x3 matrix, +48 its position, +60 its alpha
struct ScreenRow 64
  kind  0 s32
  node  4 s32
  angle 8 f32
  mat  12 f32[9]
  pos  48 f32[3]
  alpha 60 u8
#   (L15) the SELECT PLAYERS screen: 22 rows a player from 0x803B470C (0..13 the option rows, 14 and 15 the two value rows, 16 the title, the rest the dialog)
#   (also L01) the SELECT MODE screen: 13 records of 64 bytes from 0x803B42F4 (seven modes, the selection bar at 7, the scenery text rows 8 to 12); a record is the string id (rows 0 to 6:
#   the index into mode_names), the scene object handle, the eased highlight level and a transform with position
struct ModeRecord 64
  string_id 0  u32
  handle    4  s32
  highlight 8  f32
  xf        12 Xform
root mode_records 0x803B42F4 ModeRecord 13 fixed
#   (L15) the SELECT MODE screen: the highlight window of a mode row (a row is not drawn between the first two values; the fade is halved between the next two; the shadow below the last),
#   the format strings of the player count line (one player, more)
array mode_select_window 0x803B9820 f32 5 fixed
array mode_select_text 0x803B8854 u8 16 fixed
#   (L15) the SELECT PLAYERS screen's layout records (24 bytes; entry (players - 1) * 4 + player): y and size of the player's panel and its x centre
struct PlayersLayout 24
  y      0  s32
  width  4  s32
  height 8  s32
  x      12 s32
root players_row_layouts 0x803B5D54 PlayersLayout 16 fixed
#   (L15) the highlight windows of the option rows of the panel and of the dialog panel (not drawn between the first two values, hidden fade below / shadow below the third), the format
#   strings (panel title, ghost / message dialog, player title of the two label kinds) and the three keys of the name entry (END, DEL and the third key, 4 bytes each)
array players_window 0x803B9848 f32 3 fixed
array players_dialog_window 0x803B986C f32 3 fixed
array players_text 0x803B899C u8 72 fixed
array players_name_keys 0x803B5EDC u8 12 fixed
#   (L15) the format of the CHEATS screen's fog line, the single character names of the four controller pads
array pad_name_text 0x80123840 u8 16 fixed
#   (L15) per player of the SELECT PLAYERS screen: the box of the panel, whether the pad is in use by another player, the profile the cursor is on (the root of the slot tree the rows list), the
#   name being typed (13 bytes), the cursor in the name keys, the sub-state (0 panel, 1 waiting, 2 empty, 3 name entry, 4 dialog), the 14 row-enabled flags, the selected row, the row-0 changed
#   flag, the pad of the player, the pad status, the car row, the dialog flags and the answer
struct UiBoxRef 4
  box 0 ptr arr_80116DE4_t
root players_boxes 0x803BAC08 UiBoxRef 4 fixed
struct ProfileCursor 4
  slot 0 ptr ProfileRef
root players_profile 0x803BAC80 ProfileCursor 4 fixed
array players_name_text 0x803BAC98 u8 52 fixed
array players_row_enabled 0x803BAD00 s8 56 fixed
array players_dialog_text 0x803BADD8 u8 52 fixed
#   (L15) the three blit descriptors of the audio options screen (36 bytes each): the full screen's one-element group, then the two-element group of the small screen (NewMultiBlit reads them)
root audio_options_blits 0x801105C0 BlitDescriptor 3 fixed
# ---- L15, game/ai: the AI's constants and per-car targets
#   the ROM float constants of the AI (ai_steer_target, ai_path_search, ai_path_nearest; the entry names are AI_* of game/ai/ai_route.h)
array ai_path_consts 0x80124408 f32 19 fixed
#   the target the AI steered to last step (ai_prev) and the base the point types 3 and 4 blend against (ai_base), one vector a car
struct AiVec3 12
  v 0 f32[3]
root ai_prev 0x80153F88 AiVec3 6 fixed
root ai_base 0x80154138 AiVec3 6 fixed

#   the players screen (frontend overlay data), what rest-L02 does not name:
#   the screen's blit descriptor (0x803B5D2C), the panel height for n players (the word 96 * (n - 1) after 0x803B5D5C), the table of the 12 texture-name pointers the rows are
#   made from (0x803B46DC) and the texture names of the panel's four fixed texts
root players_blit 0x803B5D2C BlitDesc 1 fixed
global row_names 0x803B46DC ptr 12
ptrglobal row_names u8
#   (the panel's title text, 16 bytes, is players_text[0x38])
struct PlayersNames 16
  cursor  0 u8[8]
  a_text  8 u8[4]
  b_text 12 u8[4]
root players_names 0x803B89E4 PlayersNames 1 fixed
#   the constants of the panel's fixed texts (frontend overlay rodata from 0x803B94BC: f32): the tilt, the x of the four button marks, the y for one player / for several, the
#   turn of the second mark, the pitch of the list for two players / for more
struct PlayersConsts 48
  tilt     0  f32
  a_x      4  f32
  y_many   8  f32
  y_one    16 f32
  turn     24 f32
  b_x      28 f32
  c_x      32 f32
  d_x      36 f32
  pitch_2  40 f32
  pitch_n  44 f32
root players_consts 0x803B94BC PlayersConsts 1 fixed
#   per pad (0 .. 3): the status (-4 no pad, -1 no pak, -2 / -3 pak error, else the number of listed profiles on the pad) and the busy word (the pak has too little room
#   for a note or no free note), per player: the pad whose profiles the cursor lists, the number of them the pad has, the selected profile, the 12-character name
#   being entered (13 bytes each) with its cursor key (0 .. 53 on the 6 x 9 grid, -1 END, -2 DEL, -3 SPACE) and length, the copy shown with the delete dialog, the
#   rows available (14 a player, before the sub-state hides some), the profile box handle, the rows that fit
array pad_status 0x803BAC20 s32 4 fixed
array pad_busy 0x803BAC68 u32 4 fixed
array player_pad 0x803BADBC s8 4 fixed
array pad_profiles 0x803BADC0 s8 4 fixed
struct ProfileSelection 4
  profile 0 ptr ProfileRef
struct NameBuffer 13
  c 0 u8[13]
array name_key 0x803BACD0 s16 4 fixed
array name_length 0x803BACD8 s16 4 fixed
array name_answer 0x803BADD0 s8 4 fixed
struct BoxSlot 4
  box 0 ptr arr_80116DE4_t
global rows_fit 0x803BACF4 u8
#   the screen: set up flag, the confirm request (1 all ready, 2 back), the screen's sound blit, the colour word every row's scene node is given
global players_setup 0x803B5ED0 u8
global players_confirm 0x803B5ED4 u32
global players_sound 0x803B5ED8 ptr
ptrglobal players_sound Blit
global players_style 0x803B5EE8 u32
#   the format strings the text screens print (ROM data; each user has its own copy): "CONTROLLER %d %s" (20 bytes), "%d" (4), the time formats "%01d:%02d.%03d" (16) and
#   the stunt screen's name for a drone (8)
array fmt_audio_box 0x8011F6B0 u8 20 fixed
array fmt_audio_title 0x8011F6C4 u8 20 fixed
array fmt_audio_sfx 0x8011F6D8 u8 4 fixed
array fmt_audio_music 0x8011F6DC u8 4 fixed
#   (the slide screen's second "%d" at 0x8011F6E4 is the first member of the audio title texts block unk_8011F6E4; both formats are the same string)
array fmt_slide_sfx 0x8011F6E0 u8 4 fixed
array fmt_options_box 0x80121004 u8 20 fixed
array fmt_options_title 0x80121018 u8 20 fixed
array fmt_results_pad 0x80120240 u8 20 fixed
array stunt_drone_name 0x80120344 u8 8 fixed
array fmt_stunt_score 0x8012034C u8 4 fixed
array fmt_stunt_best 0x80120350 u8 4 fixed
array fmt_time_race 0x8012060C u8 16 fixed
array fmt_time_best 0x8012061C u8 16 fixed

# ---- integration: the free list of the voice requests starts at its list header (0x80146138: the indirect and doubly-linked bytes, the count, then the head and tail words
# the voice code reads), so the address of the root is the header the list routines take
struct VoiceReqFreeList 16
  indirect 0 u8
  doubly   1 u8
  count    4 u32
  head     8 ptr heap_800A4CB8_1536
  tail     12 ptr heap_800A4CB8_1536
root voice_req_free_list 0x80146138 VoiceReqFreeList 1
global main_menu_blit 0x803B65B8 BlitDescriptor

# ---- rest2 lane L04 (frontend, save): the u32 words that hold the objects the results screen, the pause panel and the options menu create.
#   results_80146208.sound_handles / results_boxes / results_title_boxes / results_menu_boxes `handle`: the UI box record ui_box_create answers
#   (a 32-byte entry of the table at 0x80116DE4); pause_panel blit_*, options_menu.blit, players_hud_blit, snd_1148CC: the blit chain NewMultiBlit answers
ptrfield results_80146208_t 0 arr_80116DE4_t
ptrfield results_boxes_t 0 arr_80116DE4_t
ptrfield results_title_boxes_t 0 arr_80116DE4_t
ptrfield results_menu_boxes_t 0 arr_80116DE4_t
ptrfield pause_panel_t 0xB8 Blit
ptrfield pause_panel_t 0xBC Blit
ptrfield pause_panel_t 0xC0 Blit
ptrfield pause_panel_t 0xC4 Blit
ptrfield pause_panel_t 0xC8 Blit
ptrfield options_menu_t 0x8C Blit
ptrfield options_menu_t 0x98 arr_80116DE4_t
global players_hud_blit 0x801541A4 ptr
ptrglobal players_hud_blit Blit
global snd_1148CC 0x801148CC ptr
ptrglobal snd_1148CC Blit
#   the single-blit and five-blit descriptor tables NewMultiBlit reads (ROM data of the data segment): the pause panel's five (shared, kind 6, 8, 7 follow the
#   first), the pak message box's, the results screen's looping sound blit (ends where snd_1148CC starts)
root pause_blits 0x80117284 BlitDescriptor 5 fixed
root pak_box_blit 0x80116DBC BlitDescriptor 1 fixed
root results_blit 0x801148A8 BlitDescriptor 1 fixed
#   the two flag bytes the pause panel keeps after its descriptors (read by the race state machine, the pause confirm and the end-of-race message box):
#   a controller is present (+0xCC of the old block that began at 0x80117284), the menu flip (+0xD0)
global pause_pad_present 0x80117350 s8
global pause_menu_flip 0x80117354 s8
ptrfield pause_panel_t 0xCC arr_80116DE4_t
#   the title string of the results menu (ROM data, 12 bytes before fmt_time_race; results_screen_mode_set measures it for the title box)
array results_title_text 0x80120600 u8 12 fixed
#   the six language names the options screens print (pointers to ROM strings, 0x801164D0)
struct LanguageName 4
  text 0 ptr u8
root language_names 0x801164D0 LanguageName 6 fixed
#   the names the standings text prints (results_standings_text fills them, postrace_screen_draw draws them): five pointers to name strings
struct StandingsName 4
  name 0 ptr u8
root standings_names 0x80143FE0 StandingsName 5 fixed
#   the "%d" the post-race standings print a place with (ROM data; the three bytes the sessions read and the pad byte)
array fmt_place 0x80120674 u8 4 fixed
#   the table of 55 names the standings draw for rows without a record (pointers to ROM strings, 0x801147C8)
struct RandomName 4
  name 0 ptr u8
root random_names 0x801147C8 RandomName 55 fixed
#   the ghost the results screen saves: the header of the recording (set by the ghost pak screen), and the pages one ghost entry takes on a pak
global ghost_save_header 0x80140800 ptr
ptrglobal ghost_save_header GhostHeader
global ghost_entry_pages 0x803BA7EB u8
#   the cheat code screen's blit descriptor (overlay data at 0x803B3068; it ends where cs_init starts)
root cheats_blit 0x803B3068 BlitDescriptor 1 fixed
#   the five blits of a UI box record (words at +12 .. +28: the members part_vj_part and raw_10 of the generated block): the Blit chains ui_box_create makes
#   (L05) +2 and +6 are two 4-byte colour words the box's blits point at (ui_box_text_pair_set copies them in; `text_a` is the third blit's, `text_b` the others')
extend arr_80116DE4
  text_a 2 u8[4]
  text_b 6 u8[4]
  parts 12 ptr[5] Blit
# ---- rest2 L09: the constants the car physics phases C, D and G read (hand ports on the mirror before), named for what they set:
#   the rear tires'' z-force blend of the tuning record is CarTuning.rear_blend (+0x0), the slide correction of phase D is CarTuning.drift_gain (+0x24)
global phys_vel_zero_throttle 0x801243B4 f32
global phys_vel_zero_eps 0x801243B8 f32
global phys_angvel_damping 0x801243BC f32
global phys_yaw_gain_fast 0x801243C0 f32
global phys_angdrag_airborne 0x80114184 f32
global phys_angdrag_enabled 0x80114188 f32
global gravity_gear_scale 0x80114178 f32 3
# ---- L14 (rest round 2): ROM data strings of the profile / ghost note code (the note name the game writes, the ghost note's file-extension letter and the cheat profile name), compared with strncmp / strcmp
array pak_note_game_name 0x801211BC u8 12 fixed
array pak_ghost_ext_name 0x801211C8 u8 4 fixed
array profile_cheat_name 0x801211CC u8 16 fixed
# the request nodes of the voice request lists link to request nodes (+0 next, +4 prev)
ptrfield heap_800A4CB8_1536 0 heap_800A4CB8_1536
# ---- rest3 L03 (race_load_venue, race_load_ghosts): the records of the race load
#   the WHDR chunk of a venue's world resource: a count word, then 20-byte entries {+0 the offset of the entry's model node tree (race_load_venue adds the resource's address:
#   it becomes the address scene_boxes holds), +4 the name (16 bytes, compared with the venue name)}. The chunk is a block of the resource, so the entries are made at their addresses.
struct WorldHdrEntry 20
  first 0 u32
  name  4 u8[16]
struct WorldHdr 4
  count 0 s32
# rest6 L08: the loader record's world header chunk and the table of its entries (venue_whdr / venue_whdr_entries held the chunk's address as a word); the entries run on from the
#   first one (the count word is followed by `count` 20-byte entries), each made at its address when the venue loader reaches it
ptrglobal venue_whdr WorldHdr
global venue_whdr_entries 0x80149818 ptr
ptrglobal venue_whdr_entries WorldHdrEntry
#   the ghost race (mode 2) tables: four ghost players. Each has a profile record (48 bytes; the handle cell at 0x801409F0 is what the player's handle word names), a ghost header
#   (88 bytes) behind a handle cell (0x80142500) and a list entry (44 bytes) behind a list cell (0x80140AF8; ghost_binds names the cells).
#   the venue names (ROM text: TRACK1 .. OBSTACLE1, 19 NUL-terminated strings back to back; the table arr_8011A924 names each by its address, the first is the start of the text)
array venue_name_text 0x8012252C u8 124 fixed
root ghost_race_profile_refs 0x801409F0 ProfileRef 4 fixed
root ghost_race_profile_slots 0x80140A18 ProfileSlot 4 fixed
root ghost_race_entry_slots 0x80140AF8 PakEntrySlot 4 fixed
root ghost_race_entries 0x80140B28 PakEntry 4 fixed
root ghost_race_header_cells 0x80142500 GhostHandle 4 fixed
root ghost_race_headers 0x80142530 GhostHeader 4 fixed
# ---- rest3 L04: the frame's display-list start. frame_submit_and_poll_inputs copies the display-list cursor into the word 0x801497F4 once per frame (game_late_init sets
#   it to the first frame's list): the word is a pointer to the command the frame's list began at (the renderer reads the frame from it)
global frame_dl_start 0x801497F4 ptr
ptrglobal frame_dl_start GfxCmd
# ---- rest3 lane L06 (camera): the camera list (anim_object_start, camera_list_clear, camera_scene_dir_get) holds the camera objects
#   (AnimObj records of the level object pool) themselves
ptrfield camera_list_8013C300_t 0 AnimObj
# ---- rest4 lane L02 (boot spine): game_loop's menu loop sound blit: the descriptor NewMultiBlit reads (ROM data of the boot data segment, 36 bytes
#   after the text block's first words) and the blit it made (game_state_flags holds it while the sound plays)
root menu_loop_blit 0x801146C4 BlitDescriptor 1 fixed
global game_state_flags 0x801146E8 ptr
ptrglobal game_state_flags Blit
# ---- rest4 lane L08 (battle overlay, image B): the projectile, effect and pickup state of the battle mode
#   every pool of the overlay is a 24-byte header (the layout of host.h's HostPool: doubly +0, count +4, size +8, node memory +12, newest active node +16,
#   free head +20) and an array of nodes whose first word is the link (the free nodes are chained through it, the active ones run newest to oldest).
#   WeaponRec (0x68, pool 0x8039A520 over 24 records from 0x80399B60): the projectile a player fires. owner = the car index, hit_mask = the bit of every car the kind-7
#   ring has hit, kind = the weapon (0 to 8), flags = bit 0 shield hit / bit 1 mine landed / bits 4..6 the three frames after a hit / bit 7 car hit; life counts down,
#   age up; radius = the sweep radius; the matrix rows are the shot frame (row 2 = its direction); particle = the spark of kinds 2 / 4 / 6; fx_a / fx_b = the scene objects
struct WeaponRec 104
  link     0 ptr WeaponRec
  owner    4 s8
  hit_mask 5 s8
  kind     6 s8
  flags    7 s8
  life     8 f32
  age      12 f32
  radius   16 f32
  vel      20 f32[3]
  pos      32 f32[3]
  prev     44 f32[3]
  mat      56 f32[9]
  particle 92 ptr Particle
  fx_a     96 ptr FxNode
  fx_b     100 ptr FxNode
struct WeaponPool 24
  doubly  0  u8
  count   4  s32
  size    8  s32
  mem    12  ptr WeaponRec
  active 16  ptr WeaponRec
  free   20  ptr WeaponRec
root weapon_pool 0x8039A520 WeaponPool 1 fixed
root weapon_recs 0x80399B60 WeaponRec 24 fixed
#   FxNode (60 bytes, pool 0x80394F70 over 24 nodes from 0x8039AE98): a scene object of a weapon effect: its handle and the object's transform
struct FxNode 60
  link   0 ptr FxNode
  handle 4 s32
  xf     8 Xform
struct FxPool 24
  doubly  0  u8
  count   4  s32
  size    8  s32
  mem    12  ptr FxNode
  active 16  ptr FxNode
  free   20  ptr FxNode
root fx_pool 0x80394F70 FxPool 1 fixed
root fx_nodes 0x8039AE98 FxNode 24 fixed
#   Particle (64 bytes, pool 0x80395EE8 over 50 nodes from 0x80395F00): the spark a weapon leaves: flags (the type bit 1 / 2 / 4 / 8, 0x10 trail pending, 0x1000 free it,
#   0x2000 trail emitted), time to the trail, the position, the last trail position and the two end points of the trail quad
struct Particle 64
  link  0 ptr Particle
  flags 8 u32
  life  12 f32
  pos   16 f32[3]
  last  28 f32[3]
  quad_a 40 f32[3]
  quad_b 52 f32[3]
struct ParticlePool 24
  doubly  0  u8
  count   4  s32
  size    8  s32
  mem    12  ptr Particle
  active 16  ptr Particle
  free   20  ptr Particle
root particle_pool 0x80395EE8 ParticlePool 1 fixed
root particles 0x80395F00 Particle 50 fixed
#   TrailSeg (28 bytes, pool 0x80396B80 over 150 segments from 0x80396B98): one quad of a particle's smoke trail: its primitive handle, life, fade timer, colour (a word, red
#   in the high byte, alpha in the low byte) and owner
struct TrailSeg 28
  link   0 ptr TrailSeg
  prim   8 ptr PolyRecord
  life   12 f32
  fade   16 f32
  color  20 u32
  owner  24 ptr Particle
struct TrailPool 24
  doubly  0  u8
  count   4  s32
  size    8  s32
  mem    12  ptr TrailSeg
  active 16  ptr TrailSeg
  free   20  ptr TrailSeg
root trail_pool 0x80396B80 TrailPool 1 fixed
root trail_segs 0x80396B98 TrailSeg 150 fixed
#   DecalNode (8 bytes, pool 0x8039A5F8 over 24 nodes from 0x8039A538): the wall decal quad of a hit, its polygon record (+4 holds prim_alloc's result,
#   the record's address: ovl2 0x8038F058 sw $v0, 4($s0), tested by bnez $v0; battle_frame frees it with lw $a0, 4($s0) at 0x80390860)
struct DecalNode 8
  link 0 ptr DecalNode
  prim 4 ptr PolyRecord
struct DecalPool 24
  doubly  0  u8
  count   4  s32
  size    8  s32
  mem    12  ptr DecalNode
  active 16  ptr DecalNode
  free   20  ptr DecalNode
root decal_pool 0x8039A5F8 DecalPool 1 fixed
root decal_nodes 0x8039A538 DecalNode 24 fixed
#   Casing (72 bytes, pool 0x8039AE80 over 30 nodes from 0x8039A610): a shell casing the machine gun ejects: scene object handle, its transform, life, velocity
struct Casing 72
  link   0 ptr Casing
  handle 4 s32
  xf     8 Xform
  life   56 f32
  vel    60 f32[3]
struct CasingPool 24
  doubly  0  u8
  count   4  s32
  size    8  s32
  mem    12  ptr Casing
  active 16  ptr Casing
  free   20  ptr Casing
root casing_pool 0x8039AE80 CasingPool 1 fixed
root casings 0x8039A610 Casing 30 fixed
#   ShieldBubble (52 bytes a car, from 0x80394F90): the shield bubble object of a car (handle, -1 none) and its transform
struct ShieldBubble 52
  handle 0 s32
  xf     4 Xform
root shield_bubble 0x80394F90 ShieldBubble 4 fixed
#   the launch offset a weapon starts from, added to the car's mount point (battle_mount[weapon].pos[car type]): one vector a weapon kind from 0x80394B08
root weapon_offset 0x80394B08 MountVec 9 fixed
#   PickTab (0x80399AE0): the respawn manager of the battle pickups: the slot count, the current slot of the health / shield / armour pickup, their respawn timers
#   (-2: waiting for the pickup to be taken) and the slot array (heap block, 8 bytes a pickup object)
struct PickSlot 8
  obj      0 ptr LevelObject
  tag      4 s16
  eligible 6 s16
struct PickTab 20
  count         0  s8
  slot_health   1  s8
  slot_shield   2  s8
  slot_armour   3  s8
  timer_health  4  f32
  timer_armour  8  f32
  timer_shield  12 f32
  slots         16 ptr PickSlots
root pick_tab 0x80399AE0 PickTab 1 fixed
#   BombState (the record behind a dropped bomb's object, +108): the body and the two light handles, the blink timer, the two pulse-ring transforms (each an Xform
#   whose position is the light's), the ring timers, states (-1: idle), alphas and scales, the blink frame and a flag halfword
struct BombState 136 heap
  body    0   s32
  light   4   s32[2]
  blink   12  f32
  ring_xf 16  Xform[2]
  ring_timer 112 f32[2]
  ring_state 120 s8[2]
  ring_alpha 122 u8[2]
  ring_scale 124 f32[2]
  frame   132 s16
  unk_86  134 u16
#   the bombs a car has dropped (battle mode, 20 bytes a car from 0x80151528): up to three objects and their count at +16
struct BombSlots 20
  bomb  0  ptr[4] LevelObject
  count 16 s32
root bomb_slots 0x80151528 BombSlots 4 fixed
#   the pickup slot array (heap block of PickTab.slots): up to 16 slots of 8 bytes
struct PickSlots 128 heap
  slot 0 PickSlot[16]
#   the resource handles and sprite ids the battle mode registers when it starts (battle_init): the ten effect scene ids (bomb body = 5, bomb light = 6) from the names
#   WPR_CASEINGG1 .. WPR_SONCG1, the seven HUD effect scene ids (5 = the shield bubble), the five bomb cap sprites (four teams, then the neutral cap) and the five
#   shield ripple sprites, and the sprite of the wall decal
array fx_res 0x80399B18 u32 10 fixed
array hud_res 0x80399B40 u32 7 fixed
array team_frame 0x80399AF8 s16 5 fixed
array icon_frame 0x80399B08 s16 5 fixed
global wall_decal_sprite 0x80394F88 u16
# ---- rest4 lane L08, the battle HUD (image B)
#   HudIcon (52 bytes a viewport): a 3-D icon the battle HUD shows in a viewport (weapon icons from 0x80395C00, status icons from 0x80395CD0): the kind it shows (-1 / 8 /
#   0: none), the scene node handle (-1: none) and the node's transform, whose position is the point the icon is drawn at (CoinIcon, 52 bytes, is the team coin of the viewport)
struct HudIcon 52
  kind   0 s16
  handle 2 s16
  xf     4 Xform
root battle_weapon_icon 0x80395C00 HudIcon 4 fixed
root battle_status_icon 0x80395CD0 HudIcon 4 fixed
root battle_team_coin 0x80395DA0 CoinIcon 4 fixed
#   StuntIcon (72 bytes, ten a player from 0x803950C0, 720 bytes a player): a stunt icon flying in: kind (the trick, 11: free slot), scene node handle, transform, alpha,
#   the screen point it is at, the screen point it moves to (goal) and the one it started from (origin): pos = origin + (goal - origin) * (time / 0.5); time counts 0.5 down to 0
struct StuntIcon 72
  kind   0 s16
  handle 2 s16
  xf     4 Xform
  alpha  52 f32
  pos    56 s16[2]
  goal   60 s16[2]
  origin 64 s16[2]
  time   68 f32
struct StuntIconRing 720
  icon 0 StuntIcon[10]
root stunt_icon_ring 0x803950C0 StuntIconRing 3 fixed
#   the health bar of a player (24 bytes from 0x80395060, +20: the colour pair its bar is drawn with) and the colour pairs (bright and dark, red green blue) a player's bar takes
struct HealthColor 8
  bright 0x0 u8[4]
  dark 0x4 u8[4]
cdoc HealthColor . A player's health bar colours: the bright and the dark colour, each red, green, blue, alpha (the alphas are
cdoc+ HealthColor the overlay's data, 0xFF and 0); the two 4-byte colours the bar's texture is drawn with (primitive and environment colour, ui_palette_set mode 4).
root health_color 0x80394280 HealthColor 8 fixed
struct HealthBar 24 | native=32
  palette.name 0x0 u8[16] | at=0
  palette.first 0x10 u8 | at=16
  palette.last 0x11 u8 | at=17
  palette.spare 0x12 u16 | at=18
  palette.colors 0x14 ptr HealthColor | at=24
  @c NlPalette palette;
  @assert _Static_assert(sizeof(HealthBar) == 32, "HealthBar size");
  @assert _Static_assert(offsetof(HealthBar, palette.name) == 0, "HealthBar.palette.name");
  @assert _Static_assert(offsetof(HealthBar, palette.first) == 16, "HealthBar.palette.first");
  @assert _Static_assert(offsetof(HealthBar, palette.last) == 17, "HealthBar.palette.last");
  @assert _Static_assert(offsetof(HealthBar, palette.spare) == 18, "HealthBar.palette.spare");
  @assert _Static_assert(offsetof(HealthBar, palette.colors) == 24, "HealthBar.palette.colors");
cdoc HealthBar . A palette record (NlPalette): the health bar blit draws with it as its image (battle_healthbar), its colors
cdoc+ HealthBar the player's HealthColor (the record's other bytes are the overlay's zeroes).
root health_bar 0x80395060 HealthBar 4 fixed
#   the score events of the battle (four slots of 24 bytes from 0x80395E70, the slot to fill next at 0x80395ED0), the handle of the HUD script's sound (0x80395ED4) and the countdowns of the
#   four players' stunt bonus banners
count battle_ovl_hit_event 4
global hit_event_next 0x80395ED0 s8
global hud_loop_sound 0x80395ED4 ptr
ptrglobal hud_loop_sound Blit
array stunt_bonus_timer 0x80395ED8 s32 4 fixed
#   screen positions of the HUD for 1 to 4 viewports (a row each; the player's own point inside the row): scores, health bars, the stunt box and the stunt text of a player
root battle_score_pos 0x803940D0 HudAnchorRow 4 fixed
root battle_health_pos 0x80394150 HudAnchorRow 4 fixed
root stunt_box_pos 0x80393F50 HudAnchorRow 4 fixed
root stunt_text_pos 0x80393FD0 HudAnchorRow 4 fixed
#   16-byte rows of four (x, y) halfword pairs: where the ammo counter and the weapon icon go (0x803941D0) and the status icon (0x80394210), by viewport count
struct PosRow16 16
  x 0 s16[4:4]
  y 2 s16[4:4]
root ammo_pos 0x803941D0 PosRow16 4 fixed
root status_icon_pos 0x80394210 PosRow16 4 fixed
#   the bit of each viewport in the view mask of a scene node (scene_node_show / hide)
array view_mask 0x80393B74 u32 4 fixed
#   (rest4 L08, HUD) the markers of a weapon HUD: BattleLock (kind 1, 268 bytes a player from 0x80399120): five marker scene nodes with their transforms (a Xform each from +20),
#   the flash flag at +260 and the flash timer at +264; BattleHud (kind 0, 328 bytes a player from 0x80399550): the same five markers, the centre marker (+260: node, +264: its transform),
#   the ring step (+312: -1 idle) and frame (+313, into icon_frame), the flash flag (+314), the pulse scale (+316) and the timers at +320 and +324
#   the scripts of the HUD (NewMultiBlit tables: ten blits of the battle HUD from 0x80393DE8, seventeen of the stunt HUD from 0x80393B84) and the two four-byte words each player's stunt box
#   is made with (0x80394250, 8 bytes a player)
root battle_hud_blits 0x80393DE8 BlitDescriptor 10 fixed
root stunt_hud_blits 0x80393B84 BlitDescriptor 17 fixed
struct BoxWords 8
  first  0 u8[4]
  second 4 u8[4]
root stunt_box_words 0x80394250 BoxWords 4 fixed
# ---- rest4 lane L13 (frontend, part 1): words that hold the address of an object the code in game/frontend makes and frees itself
#   the SELECT TRACK screen's blit and the two venue sound blits; the adjust view's two message boxes
ptrfield fe_ovl_t 0x1FC0 Blit
ptrfield fe_ovl_t 0x2578 Blit
ptrfield fe_ovl_t 0x257C Blit
ptrfield unk_8011AD60_t 0 arr_80116DE4_t
ptrfield unk_8011AD60_t 4 arr_80116DE4_t
ptrfield audio_options_t 0x18E arr_80116DE4_t

# ---- rest4 lane L14 (frontend, part 2)
#   the options screen's row texture names (the nine strings the table at 0x801164E8 points to are looked up as resource names by options_menu_setup), and the three texture
#   names of its cursor and button badges (ROM data of the game segment, upper-case names padded with zero bytes to a word)
global options_row_names 0x801164E8 ptr 9
ptrglobal options_row_names u8
array options_tex_cursor 0x8012102C u8 8 fixed
array options_tex_b1 0x80121034 u8 4 fixed
array options_tex_button_title 0x80121038 u8 16 fixed
#   the two blit descriptors the options screen builds its blit chain from (36 bytes each at 0x80116D4C and 0x80116D70: the slide-list screen's and the page's), which follow
#   the 14 row-enable words of options_menu_rows (the table ends at the first descriptor)
count options_menu_rows 14
root options_list_blit 0x80116D4C BlitDescriptor 1 fixed
root options_page_blit 0x80116D70 BlitDescriptor 1 fixed
#   the format of a profile slot's default name (ROM data of the game segment, padded to three words), read by profile_slots_init
array fmt_player_slot 0x801211B0 u8 12 fixed
# ---- rest4 lane L15 (audio and MusyX, part 1): address words that hold the address of a record the converted code reads as a typed pointer.
#   results_menu_80114728.handle: the blit chain of the results menu (race/finish_state_alt.c stores it, audio/results_menu_close.c releases it)
#   arr_80042230[i].descriptors: the FX descriptor array of a sound group (dataInsertFX stores it, dataGetFX searches it)
#   arr_800385A8[i].records: the sample directory records of a sound group (dataInsertSDir stores it, dataGetSample searches it)
ptrfield results_menu_80114728_t 4 Blit
ptrfield arr_80042230_t 4 FxDescriptor
ptrfield arr_800385A8_t 0 SampleRecord
#   snd_priority_tree_80143F60.root: the root node of the sound priority tree (audio/sound_frame_update.c builds it with tree_insert and walks it)
ptrfield snd_priority_tree_80143F60_t 0 heap_800992AC_960
#   the head and tail of the 3D-sound listener lists (snd_listener_list: the live listeners, snd_listener_free_list: the free ones): the listener nodes
#   themselves (audio/snd_listener_add.c, audio/snd_listeners_free.c, audio/sound_emitters_spatialize.c, hud/snd_listener_voice_pools_init.c)
ptrfield snd_listener_list_t 8 heap_800C84FC_320
ptrfield snd_listener_list_t 12 heap_800C84FC_320
ptrfield snd_listener_free_list_t 8 heap_800C84FC_320
ptrfield snd_listener_free_list_t 12 heap_800C84FC_320
# ---- rest4 lane L16 (audio part 2): the video options title box (video_options_title_box_set) is the UI box record itself
ptrfield video_options_t 460 arr_80116DE4_t
#   the two bytes after the last cell of a checkpoint section (gate_table_load copies the whole 80-byte section from the track blob)
extend checkpoints
  tail_bytes 74 u8[2]
# ---- rest4 lane L21 (attract_state_run.c, race_hud_and_hint_update.c): the blit lists of the attract screen and the race HUD are BlitDesc tables of the data segment
#   (NewMultiBlit takes BlitDescriptor tables); no access table has them as records.
#   attract_blit_desc: the one descriptor of the attract element (0x80114128, scheduled with the 30 tick start)
#   race_hud_blits: the race HUD lists back to back from 0x80114C58: the standard list (89 entries), the main list at 0x801158DC (8), the two-player (1) and the three-player (1); race_hud_debug_blit is the debug list at 0x80115A44 (its 36 bytes run over the first four slots of speedo_pos, which no code reads: the speedo anchors start at entry 4)
root attract_blit_desc 0x80114128 BlitDescriptor 1 fixed
root race_hud_blits 0x80114C58 BlitDescriptor 99 fixed
root race_hud_debug_blit 0x80115A44 BlitDescriptor 1 fixed
# ---- rest4 integration: the two frame task records of the display list (ROM 0x80156BE0, 128 bytes each; reply_kind is the kind 2 of the message a finished frame task posts) are scheduler tasks: the record the game fills is the one the scheduler runs
root taskrec 0x80156BE0 OSScTask 2 fixed
# ---- rest4 integration: the last audio task the scheduler started (bs_exec stores it, audio_thread_main waits while it is still the RSP's task)
global cur_aud 0x8002AFA0 ptr
ptrglobal cur_aud OSScTask
# ---- rest4 integration: the SI event queue word of a port record's OSPfs (pak_pfs_load / pak_pfs_store copy it to and from an OSPfs)
ptrfield PakState 16 ext:OSMesgQueue
# (rest5 L09) names of the front end screens' own words (every user is a file of the front end lane)
array port_name_index 0x801148D4 s32 4 fixed
#   (rest6 L12: what a player's name entry writes into rank_ids: the profile handle, or a name-table row / none as a pointer-only value, see game/native/rank_id.h)
struct NameEntrySource 4
  owner 0 ptr
root name_entry_source 0x801424F0 NameEntrySource 4 fixed
array name_cursor 0x80144C40 s16 4 fixed
global options_row_model_word 0x80116DAC s32
global options_arrow_tilt 0x80124238 f32
global options_arrow_y 0x8012423C f32
global options_arrow_left_x 0x80124240 f32
global options_arrow_right_x 0x80124244 f32
global music_volume_fade_time 0x80124600 f32
global slide_dim_hi 0x80124828 f32
global slide_dim_lo 0x8012482C f32
global slide_hidden_hi 0x80124830 f32
global slide_hidden_lo 0x80124834 f32
global slide_select_angle 0x80124838 f32
global options_row_scroll_speed 0x80152740 f32
global records_dialog_width 0x803B8AD0 s16
global records_dialog_height 0x803B8AD2 s16
global records_slide_select_phase 0x803B98AC f32
global records_slide_hidden_max 0x803B98B0 f32
global records_slide_hidden_min 0x803B98B4 f32
global records_page_hidden_min 0x803B9980 f32
global records_page_hidden_max 0x803B9984 f32
global records_page_select_phase 0x803B9988 f32
global track_arrow_selected 0x803BA908 u8
global records_last_time 0x803BA90C f32
global entry_names_guard 0x80143A4F u8


# ---- rest round 5, lane L12 (game/audio/race_countdown_numbers_draw.c): the polygon record of the countdown number of each player (0: none)
global countdown_polys 0x80154368 ptr 10
ptrglobal countdown_polys PolyRecord

# ---- rest5 lane L13 (audio part, game/audio/snd_*.c, voice_*.c, sound_*.c): the sound node lists, the entity lists and the queued command arrays are typed
#   SndNodeList: the header of a sound node list (the game's list record: indirect +0, doubly +1, count +4, head +8, tail +12) whose elements are the sound nodes
#   (heap_800992AC_5440, linked through their first two words). The three lists are the free list (0x80143FF8), the playing list (0x80144020: the model's
#   generated block started at its doubly byte, one byte too late for the address a node's owner word holds) and the waiting list (0x80144C50, whose head
#   was the separate word `list2`). A node's owner word names the list it is on: a SndNodeList pointer.
struct SndNodeList 16
  indirect 0  u8
  doubly   1  u8
  count    4  u32
  head     8  ptr heap_800992AC_5440
  tail     12 ptr heap_800992AC_5440
global snd_free_list 0x80143FF8 SndNodeList
global snd_playing_list 0x80144020 SndNodeList
global snd_wait_list 0x80144C50 SndNodeList
ptrfield heap_800992AC_5440 8 SndNodeList
#   the voice entity lists (voice_entity_free_list, voice_entity_active_list): head and tail are voice entities, whose prev link is a pointer too
ptrfield voice_entity_free_list_t 8 heap_800C84FC_2816
ptrfield voice_entity_free_list_t 12 heap_800C84FC_2816
ptrfield voice_entity_active_list_t 8 heap_800C84FC_2816
ptrfield voice_entity_active_list_t 12 heap_800C84FC_2816
ptrfield heap_800C84FC_2816 4 heap_800C84FC_2816
#   the two arrays of queued commands of one frame (snd_voice_rank_apply fills them, sound_frame_update sends them): command blocks of the pool arr_80142DD8
struct SndCmdQueue 512
  slots 0 ptr[128] SndCmdSlot
global snd_stop_queue 0x80143CF0 SndCmdQueue
global snd_start_queue 0x80143AE8 SndCmdQueue
#   text.page_tex: the four glyph page textures of the current font (text_font_tables_refresh sets them to the elements of the font's texture slot, arr_80151AE8[tex_slot].first)
ptrfield text_t 160 NlTexture


# ---- rest5 lane L16 (hud and track)
# The box of the INSERT RUMBLE PAK prompt of each player (hud_rumble_insert_prompt): four pointers into the box table arr_80116DE4 from 0x80154350;
# the fifth word (0x80154360) is the cached finish-screen banner box (hud_finish_panel_anim). A box pointer one past the table means that no
# group was free (ui_box_create returns the last group then; the finish screen stores the position after the table).
struct RumbleBoxSlot 4
  box 0 ptr arr_80116DE4_t
root rumble_box 0x80154350 RumbleBoxSlot 5 fixed
# The resource names of the two coin icon models (hud_coin_icons_draw): two pointers to name strings in the program data (the words were u32 addresses).
struct CoinIconName 4
  name 0 ptr
root coin_icon_names 0x801161BC CoinIconName 2 fixed

# ---- rest5 lane L18 (objects, physics): the blit lists the frame quads and the video options screen make their multi-blits from (NewMultiBlit takes BlitDescriptor
#   tables: two descriptors per list) are ROM data tables of the data segment; frame_quad_blits is the list 0x801141D4 (the default frame) and the list 0x8011421C
#   (the frame of HUD flag 128) back to back, video_options_blits the full panel list 0x8011ACA0 and the small one 0x8011ACE8. The multi-blit handles the two
#   screens keep are Blit pointers (frame_quad_blit, video_options.multiblit).
root frame_quad_blits 0x801141D4 BlitDescriptor 4 fixed
root video_options_blits 0x8011ACA0 BlitDescriptor 4 fixed
ptrfield video_options_t 408 Blit

# ---- rest5 lane L19 (physics and cars): the two blit chains of the race HUD (race_hud_and_hint_update creates them, race_hud_release removes them) are the Blit records themselves
ptrfield race_hud_t 0 Blit
ptrfield race_hud_t 8 Blit

# ---- rest5 lane L22 (save/race_hud_release.c, physics/race_hud_and_hint_update.c, save/scene_node_create_owned.c, frontend/fe10_carsetup.c)
#   race_hud.blit_main / blit_standard (0x80154198 / 0x801541A0): the first blit of the main HUD list and of the standard list, the blits race_hud_release removes
ptrfield race_hud_t 0 Blit
ptrfield race_hud_t 8 Blit
#   the table of transforms the scene nodes of the front end's car models are made with (scene_node_create_owned reads entry (row / 13) * 12 + column, fe_car_setup fills it):
#   4 rows of 12 pointers from 0x803B9AA0 (the state map holds column 0 of each row as arr_803B9AA0 and columns 1 to 11 inside unk_803B9A8E)
struct XformOwnerRow 48
  xf 0 ptr[12] Xform
root xform_owner 0x803B9AA0 XformOwnerRow 4 fixed

# ---- rest6 lane L04 (boot spine)
# libultra osTvType, the boot info word of the power-on: 0 PAL, 1 NTSC, 2 MPAL
global osTvType 0x80000300 u32
# the type word of each controller status record (bsp_pad_read stores the last query type here; the generated block was the u16 array unk_80149440 at stride 4)
extend cont_status
  type 0 u16
# the frame counter of the game thread (bsp_game_loop: one pass of the game loop counted)
global game_frames 0x80142AFC u32
# the video options of gfx_frame_begin: the RDP texture filter (G_MDSFT_TEXTFILT: 0 bilerp, 1 average, 2 point), the RGB dither (G_MDSFT_RGBDITHER: 0 off, 1 bayer, 2 magic square, 3 noise),
# the VI dither filter (osViSetSpecialFeatures: 0 off, 1 on) and the VI divot filter (nonzero on)
global video_tex_filter 0x8015F738 s32
global video_rgb_dither 0x80161380 s32
global video_dither_filter 0x80161398 s32
global video_divot 0x801613A4 s32
# the VI mode record the viewport picked (viewport_setup: its entry of vi_mode_table; boot_vi.c builds the custom mode from it)
extend gViewportStruct
  mode 0 ptr OSViMode
# ---- rest6 L05: the per-port word of the ghost save screen (0x80146198, four words): the entry slot (PakEntrySlot) the port ghost record bound
#   (ghost_record_match sets it to the link record, ghost_save_draw reads the entry through it); 0 while the port has none
struct PakPortSlot 4
  slot 0 ptr PakEntrySlot
root pak_port_slots 0x80146198 PakPortSlot 4 fixed
# ---- rest6 lane L09 (member family `sound`): the pools and list words of the sound engine are typed pointers
#   snd_sources.table (0x80110244): the table of 68-byte sound source nodes; snd_priority_tree.nodes (0x80110248): the 12-byte nodes of the priority tree;
#   events.pool: the pool of six event nodes; voice_req.pool: the pool of voice request nodes (the free list takes them from it)
ptrfield snd_sources_t 0 heap_800992AC_5440
ptrfield snd_priority_tree_t 0 heap_800992AC_960
ptrfield events_t 0 heap_800992AC_384
ptrfield voice_req_t 0 heap_800A4CB8_1536
#   EventList: the header of the two event node lists (the free list 0x80149808 and the active list 0x80149860: indirect +0, doubly +1, count +4, head +8, tail +12;
#   the state map held them as the byte pair, the count, the head and the tail word apart) whose elements are the event nodes (heap_800992AC_384, linked through
#   their first two words), so the game's list routines work on them
struct EventList 16
  indirect 0  u8
  doubly   1  u8
  count    4  u32
  head     8  ptr heap_800992AC_384
  tail     12 ptr heap_800992AC_384
global event_free_list 0x80149808 EventList
global event_list 0x80149860 EventList

# ---- rest6 lane L09 (hw cache, PI request list, audio start-up, music): the globals of the sample and codebook caches, the PI request list and the audio
#   configuration under their names (they were the state map's placeholder names)
#   the PI request list the sound hardware layer fills (12-byte requests, PiRequest) and its running count; dcache_hint_counter is the running 12-byte step
#   the original's data-cache write-back hints were called with
global pi_requests 0x8003802C ptr
ptrglobal pi_requests PiRequest
global pi_request_count 0x80038028 u16
global dcache_hint_counter 0x80038038 u32
#   the ADPCM codebook cache (hw_codebook_cache_init / hw_codebook_fetch / hw_codebook_cache_free): the node array, the 256-byte buffer area (an address word:
#   the mixer's commands name the buffers by address), the data-cache handle of the original, the active list head and the free list head
global codebook_nodes 0x80038338 ptr
ptrglobal codebook_nodes heap_8010FC80_1920
global codebook_buffers 0x8003833C u32
global codebook_cache_handle 0x80038340 u32
global codebook_active 0x80038344 ptr
ptrglobal codebook_active heap_8010FC80_1920
global codebook_free 0x80038348 ptr
ptrglobal codebook_free heap_8010FC80_1920
#   the sample cache (hw_sample_cache_init / resolve / take_line): the 1536-byte buffer area (an address word), the line array, the line list's least recently used end, the most recently used end and the free lines
global sample_cache_buffers 0x8003834C u32
global sample_cache_lines 0x80038350 ptr
ptrglobal sample_cache_lines heap_8010FC80_6144
global sample_cache_oldest 0x80038354 ptr
ptrglobal sample_cache_oldest heap_8010FC80_6144
global sample_cache_newest 0x80038358 ptr
ptrglobal sample_cache_newest heap_8010FC80_6144
global sample_cache_free 0x8003835C ptr
ptrglobal sample_cache_free heap_8010FC80_6144
#   the PI list that runs the requests (dma_list_start / dma_list_next / dma_thread_main): the active byte, the request count, the index of the next request
#   and the request array
struct PiList 16
  active   0 s8
  count    2 u16
  next     4 u16
  requests 8 ptr PiRequest
global pi_list 0x80153F10 PiList
#   the request record of the DMA list (pi_io_message, libultra OSIoMesg): its last word is the cartridge handle (piHandle), which osPiStartDma clears
extend unk_80161438
  pi_handle 20 u32
#   hw_dma_init: bytes of the request work area, the sample cache lines per voice by mode, and the three scale constants it multiplies the slot counts by
#   (and the two hw_voices_alloc scales the sfd block counts)
global dma_work_size 0x800382AC u32
array sample_cache_lines_per_voice 0x8002C5D0 u16 6 fixed
global dma_scale_50hz 0x8002D8C0 f32
global dma_scale_25hz 0x8002D8C4 f32
global dma_size_scale 0x8002D8C8 f32
global sfd_scale_50hz 0x8002D8B8 f32
global sfd_scale_25hz 0x8002D8BC f32
#   AudioConfiguration (0x8004F810, hw_init_common): the mixer's frequency, mode and sample size, and the 19 bytes of the text the engine copies in
struct AudioConfiguration 284
  frequency   0   u32
  mode        4   u8
  sample_bits 5   u8
  text        262 s8[19]
global audio_configuration 0x8004F810 AudioConfiguration
#   hw_init_common copies audio_text into the configuration while audio_text_probe (the 20 bytes before it) reads nonzero
array audio_text_probe 0x8002D890 s8 20 fixed
array audio_text 0x8002D8A4 s8 20 fixed
#   music_start / audio_init: 1 when the audio was started with mode 0 (no music), and the resource data word of the song that is playing
global music_disabled 0x80151960 u8
global music_song_data 0x80151ADC u32
#   music_start / music_stop: the song that is playing and the resource slot of its data (the word 0x68 bytes on)
struct MusicState 108
  current_song  0   s32
  resource_slot 104 s32
global music_state 0x80151A6C MusicState
#   the cartridge offset the sample bank starts at (audio_init stores it), and the data words of the sound group list (resource 6) and the sample
#   records (resource 8) that audio_init and music_start hand to sndPushGroup
global sample_bank_rom_offset 0x801525FC u32
global audio_groups_data 0x80152464 u32
global audio_records_data 0x80152690 u32
#   the voice handle counter (voice_request_start gives every voice a new handle from it) and the flag word voices_shutdown waits on
struct VoiceHandleState 8
  handle_counter 0 u32
  stop_pending   4 s32
global voice_handle_state 0x80110288 VoiceHandleState
#   the sound priority tree (sound_frame_update, tree_insert): the comparator (a callback id word), the node count and the root node
struct SndPriorityTree 12
  cmp   0 fn SndPriorityCmpFn
  count 4 s32
  root  8 ptr heap_800992AC_960
global priority_tree 0x80143F58 SndPriorityTree
#   MusyX voice priority links (voiceInit / voiceSetPriority / voiceRemovePriority / voiceAllocate): a voice's neighbours on the list of its priority level
#   and whether it is on one
struct VoicePriorityLink 4
  previous 0 u8
  next     1 u8
  active   2 u16
root voice_priority_links 0x800504C8 VoicePriorityLink 32 fixed
#   the synth's global variables 16..31 (synth_var_get / synth_var_set / synth_mcmd_send_flag; the voice's own are VoiceState.variables) and the per-track volume
#   scale seqStartPlay sets to 127 and synth_voices_update applies
array synth_global_variables 0x8004BE98 s16 16 fixed
array track_volume_scale 0x8004F2B8 u8 64 fixed
# ---- rest6 L12: string tables of the front end screens (pointers to ROM strings) held as pointers
#   the song names of the audio options screen (the song index selects an entry)
global song_name_strings 0x80110030 ptr 131
ptrglobal song_name_strings u8
#   the track name strings (one pointer per track, 0x8011A8D8)
global track_name_strings 0x8011A8D8 ptr 19
ptrglobal track_name_strings u8
#   the sound listener of a player record (+68): the listener node snd_listener_add made, or -1 (the pointer-only value of native/none.h) when the player has none
ptrfield PlayerRec 68 heap_800C84FC_320
# ---- rest6 L14: the macro program counters of a voice (VoiceState) point at the command bytes of the loaded sound group
ptrfield VoiceState 0 u8
ptrfield VoiceState 4 u8
ptrfield VoiceState 8 u8
ptrfield VoiceState 12 u8
ptrfield VoiceState 28 u8
ptrfield VoiceState 32 u8
ptrfield arr_8003E228_t 0 u8

# (lane model-d) byte roots of the data sections: strings and byte tables that pointer words of the sections name (load_data_section resolves a word
#   into a byte root at any offset). timerlist (0x8002C3F0, the word that names __osBaseTimer) is kernel state: kernel_image writes it, the model holds no root.
#   debug_spawn_entries: the 12 section lists debug_spawn_list_addr names (s16 sections, 8 bytes each from 0x80117370, the 11th at +0xC of its slot;
#   an s16 array so the decoder swaps each entry: track_point_list_advance reads them as s16). The first list
#   (0x80117370, track 0) follows arena_last_placed's four floats (0x80117360, one per human slot): the root starts there, so the trace's growth of
#   arena_last_placed over the list's touched bytes stops at 4 and the decoder gives list 0 its own bytes (was: arena_last_placed[4..5], attract spawn at section 0)
array debug_spawn_entries 0x80117370 s16 52
#   venue_static_lists: the two lists venue_static_state names (0x80118DB8, 0x80118DC4)
array venue_static_lists 0x80118DB8 u8 36
#   venue_palettes: the three palettes of 26 RGBA colour words venue_ptr_table[0..18] name (0x8011AE58, 0x8011AEC0, 0x8011AF28); word 0 is the default car colour
array venue_palettes 0x8011AE58 u32 78
#   random_names_chars: the name strings random_names / results_menu_state name
array random_names_chars 0x8012041C u8 481
#   hint_texts_chars: the strings hint_texts / results_menu_state name
array hint_texts_chars 0x8012071C u8 677
#   race_hud_blits_chars: the image names race_hud_blits / results_menu_state name
array race_hud_blits_chars 0x801209C4 u8 982
#   tex_anim_row_names: the texture names of tex_anim_rows (first run)
array tex_anim_row_names 0x80122248 u8 182
#   tex_anim_row_names_2: the texture names of tex_anim_rows (second run)
array tex_anim_row_names_2 0x80122314 u8 66
#   tex_anim_row_names_3: the texture names of tex_anim_rows (third run)
array tex_anim_row_names_3 0x80122364 u8 114
#   track_name_strings_chars: the strings track_name_strings names ("TRACK 1" ..)
array track_name_strings_chars 0x80122470 u8 185
#   stunt_hud_blits_chars: the image names stunt_hud_blits names (battle-HUD overlay)
array stunt_hud_blits_chars 0x80394968 u8 182
#   battle_hud_blits_chars: the image names battle_hud_blits names (battle-HUD overlay)
array battle_hud_blits_chars 0x80394A20 u8 94
#   row_names_chars: the strings row_names names (front-end overlay)
array row_names_chars 0x803B890C u8 141
#   records_row_names_chars: the strings records_row_names / fe_ovl name (front-end overlay)
array records_row_names_chars 0x803B8A24 u8 165
#   after_title_blits_chars: the image names after_title_blits / fe_ovl name (front-end overlay)
array after_title_blits_chars 0x803B8D44 u8 30

# ==== gen-reconcile (merge-6): the model the lanes wrote into the generated files by hand, as spec lines. Presentation lines (cdoc, place, text,
#      rootattr, rgroup, bssclear, ...) are described at load_presentation in gen_native.py; member and struct attributes at spec_member / struct_attrs.
#   the late record types (struct ids after every generated one, in this order)
struct FixedCamRecord 16 | late
  flag     0 s8 | src=init_camera_on_track | w=1
  position 4 f32[3] | src=init_camera_on_track | w=1
cdoc FixedCamRecord . One record of a track's fixed-camera table (fixed_cam_records): the camera kind (nonzero: fix_camera_in_space
cdoc+ FixedCamRecord mode 1) and the camera position; a table ends at the record whose y is fixed_cam_table_end_y.
struct HandleSlotArray 1024 | late
  slot 0 ptr[256] | src=heap_handle_alloc
  @c HandleSlot slot[256];
cdoc HandleSlotArray . The slot array of a heap handle table (heap_init, heap_handle_alloc): a heap block of tag 1 holding
cdoc+ HandleSlotArray `count` handle slots, at most 256 (the first table: Heap.tbl_count, 50 in the game; a later one: Heap.max_handles, 10). A slot holds the payload of the block it
cdoc+ HandleSlotArray names (0: free); a handle is a pointer to its slot. A table is made over the bytes allocated for it (n64_obj_new_bytes), so a record holds its count
cdoc+ HandleSlotArray slots. The member row is a pointer array (one word per slot); the native element is the slot record HandleSlot, whose one member is that pointer.
struct AudioVoiceBlock 3328 heap | late
  voice 0 AudioState[32:104] | src=L2 voice block
  @assert _Static_assert(sizeof(AudioVoiceBlock) == 32 * sizeof(AudioState), "AudioVoiceBlock size");
  @assert _Static_assert(offsetof(AudioVoiceBlock, voice[1].active) == sizeof(AudioState), "AudioVoiceBlock.voice[1].active");
cdoc= AudioVoiceBlock 32 voices (the AudioState records the MusyX hardware layer allocates, 104 bytes apart): the heap block hw_voices_alloc takes for
cdoc+ AudioVoiceBlock hw.voice_count voices, made with n64_obj_new_bytes so that only voice[0 .. count) are the record's (the block lands where the heap puts it: 0x801A8540 with
cdoc+ AudioVoiceBlock 32 voices, 0x801A7F20 with the 8 voices of a console without the Expansion Pak)
place AudioVoiceBlock after AudioState
struct InflateWindow 4096 | late
  bytes    0 bytes[4096] | src=lane-model | w=
  @assert _Static_assert(sizeof(InflateWindow) == 4096, "InflateWindow size");
  @assert _Static_assert(offsetof(InflateWindow, bytes) == 0, "InflateWindow.bytes");
cdoc InflateWindow . The decoders' two 4 KB input windows (boot .bss 0x80084A50 and 0x80085A50: inflate_io_wait, static 0x80004A10, DMAs
cdoc+ InflateWindow into 0x80084A50 when gLzssToggle is not 1, else into 0x80085A50, and returns the other); inflate_window[0] is also the boot inflate's
cdoc+ InflateWindow window. The RSP later leaves the RDP output size in the first 8 bytes of window 0 (taskrec.rdp_size: frame_task_submit.c keeps that record).
place InflateWindow after OSScSize
text h before /* OSScTask: 136 bytes native, 128 bytes N64, heap allocation of 128 bytes */
#   their asserts where the lanes put them
text c after _Static_assert(sizeof(FixedCamRecord) == 16, "FixedCamRecord size"); ;;_Static_assert(sizeof(AudioVoiceBlock) == 32 * sizeof(AudioState), "AudioVoiceBlock size");
text c after _Static_assert(sizeof(AudioVoiceBlock) == 32 * sizeof(AudioState), "AudioVoiceBlock size"); ;;_Static_assert(offsetof(AudioVoiceBlock, voice[1].active) == sizeof(AudioState), "AudioVoiceBlock.voice[1].active");
text c before _Static_assert(sizeof(OSScSize) == 8, "OSScSize size"); ;;_Static_assert(sizeof(InflateWindow) == 4096, "InflateWindow size");
text c after _Static_assert(sizeof(InflateWindow) == 4096, "InflateWindow size"); ;;_Static_assert(offsetof(InflateWindow, bytes) == 0, "InflateWindow.bytes");
#   function-pointer members of generated blocks
memberattr ObjectModel callback | fn=ObjectHitFn
memberattr ObjectModel animation | fn=EffectNodeFn
memberattr pak_error_hook_t error_callback | fn=PakErrorFn
memberattr track_state_block_t frame_callback_0 | fn=FrameFn
memberattr frame_callbacks_1_9_t slots | fn=FrameFn
#   the audio task record of the scheduler (audio_task_submit fills it, the scheduler queues it): the 88 bytes of an OSScTask the original uses.
#   types.h declares the block as an OSScTask (alias), so the native layout is OSScTask's
structattr gc_aud_sctask_t | alias=OSScTask ;;   /* the audio task record of the scheduler (audio_task_submit): an OSScTask */
  @assert _Static_assert(sizeof(gc_aud_sctask_t) == sizeof(OSScTask), "gc_aud_sctask_t size");
extend gc_aud_sctask
  next            0x00 ptr OSScTask | src=audio sched
  state           0x04 u32 | src=audio sched
  flags           0x08 u32 | src=audio sched
  framebuffer     0x0C ptr | src=audio sched
  task_type       0x10 u32 | src=audio sched
  task_flags      0x14 u32 | src=audio sched
  ucode_boot      0x18 u32 | src=audio sched
  ucode_boot_size 0x1C u32 | src=audio sched
  ucode           0x20 u32 | src=audio sched
  ucode_size      0x24 u32 | src=audio sched
  ucode_data      0x28 u32 | src=audio sched
  ucode_data_size 0x2C u32 | src=audio sched
  dram_stack      0x30 u32 | src=audio sched
  dram_stack_size 0x34 u32 | src=audio sched
  rdp_buffer      0x38 u32 | src=audio sched
  rdp_size        0x3C ptr OSScSize | src=audio sched
  data_ptr        0x40 u32 | src=audio sched
  data_size       0x44 u32 | src=audio sched
  yield_data_ptr  0x48 u32 | src=audio sched
  yield_data_size 0x4C u32 | src=audio sched
  reply_queue     0x50 ptr | src=audio sched
  reply_msg       0x54 ptr | src=audio sched
#   the frame callback table: the nine slots, 36 bytes (0x801551EC .. 0x8015520F); no code reads the bytes after it up to the task record gc_aud_sctask
#   (0x80155238)
keepstruct unk_801551EC 36
structattr frame_callbacks_1_9_t | span=36
#   pointer retypes, names and table columns of members the lanes changed in the generated files
memberattr Car TIRERWR_0_y | src=prune_keep | w=1
memberattr Car TIRERWR_1_x | src=prune_keep | w=1
memberattr Car TIRERWR_1_z | src=prune_keep | w=1
memberattr Car TIRERWR_2_y | src=prune_keep | w=1
memberattr Car TIRERWR_3_x | src=prune_keep | w=1
memberattr Car BODYRWR_0_y | src=prune_keep | w=1
memberattr Car BODYRWR_1_x | src=prune_keep | w=1
memberattr Car BODYRWR_1_z | src=prune_keep | w=1
memberattr Car wheel_cell_0 | ptr=const:u8
memberattr Car wheel_cell_1 | ptr=const:u8
memberattr Car wheel_cell_2 | ptr=const:u8
memberattr Car wheel_cell_3 | ptr=const:u8
memberattr Car wings_held | src=decomp struct field Model.wings_held (port generator comment)
memberattr Car reset_pressed | src=decomp struct field Model.reset_pressed (port generator comment)
memberattr CodebookNode buffer | ptr=u8
memberattr OSScTask framebuffer | ptr=u16
memberattr OSScTask commands | ptr=c:FrameDl
memberattr OSScTask next_framebuffer | ptr=u16
memberattr PiRequest dst | ptr=
memberattr ResSlot p0C | name=data | ptr=
memberattr ResSlot w10 | name=fixup_data | ptr=
memberattr SampleCacheLine buffer | ptr=u8
memberattr TexAnimRow data | ptr=const:
memberattr TexItem resource | ptr=NlTexture ;;   /* the texture entry the item names: a record of its bank (TextureBank.first), whose image pointer tex_anim_update sets */
memberattr TexItem output | ctype=TexFrame ;;   /* the frame the item shows: its texture's image (flipbook-image texture) or its display list's set-image word (tex_frame.h) */
memberattr ai_buffers_t ptr | ptr=s16
memberattr audio_and_road_data_t audio_resources | ptr=const:u8
memberattr fx_group_table_t descriptors | ptr=u8
memberattr g_segs_t table_addr | ptr=const:u8
memberattr gfx_frame_t mtx_cursor | ptr=c:GuMtx
memberattr gfx_t dl_buffer | ptr=GfxCmd
memberattr heap_t default_heap | ptr=Heap
memberattr hw_t cmd_cursor | ptr=AudioCmd
memberattr hw_t cmd_cursor_aligned | ptr=AudioCmd
memberattr hw_t voice_slots | ptr=AudioVoiceBlock | ctype=AudioState *
memberattr hw_t voice_block | ptr=AudioVoiceBlock | ctype=AudioState *
memberattr hw_t sfd_buffer0 | ptr=AudioBlock
memberattr hw_t sfd_buffer1 | ptr=AudioBlock
memberattr hw_t work_buffer | ptr=u8
memberattr hw_t delay_buffer | ptr=u8
memberattr level_t placement_keys | ptr=u32
memberattr paint_colors_t _pad_0x2 | name=b | kind=u8 | src= | w=2
memberattr pi_io_message_t dram_addr | ptr=
memberattr pi_io_message_t mq | name=ret_queue | kind=ptr | ptr=c:OSMesgQueue ;;   /* the queue the completion message goes to (OSIoMesg hdr.retQueue) */
memberattr sample_dir_table_t records | ptr=u8
memberattr scene_misc_state_t frame_buffer_0 | ptr=u16
memberattr taskrec_t framebuffer | ptr=u16
memberattr taskrec_t commands | ptr=c:FrameDl
memberattr taskrec_t next_framebuffer | ptr=u16
memberattr tex_anim_table_t row | ptr=TexAnimRow
memberattr tex_flipbook_table_t sequence | ptr=TexSequence
#   members the lanes added to generated blocks
addmember Car rpm_align 0x7D2 s16 | src=race_init clears the record (access trace: no reader) | w=1 ;;   /* the halfword after rpm (MODELDAT: rpm is followed by a word): race_init clears it with the record, nothing reads or writes it after */
delmember drone_route_cursor_t _pad_0x0
delmember drone_route_cursor_t _pad_0xC
addmember drone_route_cursor_t beep_countdown 0x0 s32 | src=access trace | w=3
addmember drone_route_cursor_t track_map_texture_size 0xC s32 | src=access trace | w=3
delmember grid_ofs_t _pad_0x4
addmember grid_ofs_t y 0x4 f32 | src=respawn: the original copies f32[3] per row (cp3 0x801210E8 + row * 12) | w=1
addmember grid_ofs_t z 0x8 f32 | src=respawn: the original copies f32[3] per row (cp3 0x801210E8 + row * 12) | w=1
memberattr gViewportOffsetXExtra_t word1 | alt=OSViMode * mode ;;   /* element 3: the mode in force (a VI mode of vi_mode_state.custom[]) as .mode; element 5: the overlay ROM offsets */
#   the hardware layer's OSTask (hw_task_submit writes it: 0x800382F8 .. 0x8003832F), after the last members in the native struct
memberattr hw_t last_built_index | at=176
memberattr hw_t frame_callback_drain | at=178
addmember hw_t task_type 0x2F0 u32 | src=audio sched | w=6 | at=180
addmember hw_t task_flags 0x2F4 u32 | src=audio sched | w=6 | at=184
addmember hw_t task_ucode_boot 0x2F8 u32 | src=audio sched | w=6 | at=188
addmember hw_t task_ucode_boot_size 0x2FC u32 | src=audio sched | w=6 | at=192
addmember hw_t task_ucode 0x300 u32 | src=audio sched | w=6 | at=196
addmember hw_t task_ucode_size 0x304 u32 | src=audio sched | w=6 | at=200
addmember hw_t task_ucode_data 0x308 u32 | src=audio sched | w=6 | at=204
addmember hw_t task_ucode_data_size 0x30C u32 | src=audio sched | w=6 | at=208
addmember hw_t task_dram_stack 0x310 u32 | src=audio sched | w=6 | at=212
addmember hw_t task_dram_stack_size 0x314 u32 | src=audio sched | w=6 | at=216
addmember hw_t task_output_buff 0x318 u32 | src=audio sched | w=6 | at=220
addmember hw_t task_output_buff_size 0x31C u32 | src=audio sched | w=6 | at=224
addmember hw_t task_data_ptr 0x320 ptr const:AudioBlock | src=audio sched | w=6 | at=232
addmember hw_t task_data_size 0x324 u32 | src=audio sched | w=6 | at=240
addmember hw_t task_yield_data_ptr 0x328 u32 | src=audio sched | w=6 | at=244
addmember hw_t task_yield_data_size 0x32C u32 | src=audio sched | w=6 | at=248
memberattr Blit user_word | alt=UiBox * box ;;   /* a timer (AnimateFlag), or the box of the first blit of a UiBox (ui_box_create) */
#   the twelve 64-byte records of the audio page (rows 8..11 at 0x801104B4..0x801105B4: the selector is record 8), bca5e8568
rootattr audio_options_row_data | count=12
rootattr audio_options_hi | drop
delmember audio_options_t rows_8_node
delmember audio_options_t selector_angle
delmember audio_options_t selector_mat
delmember audio_options_t selector_x
delmember audio_options_t selector_y
delmember audio_options_t selector_z
delmember audio_options_t rows_9_node
delmember audio_options_t rows_9_pos_pos
delmember audio_options_t rows_10_pos_pos
delmember audio_options_t rows_11_node
delmember audio_options_t rows_11_pos_pos
delmember audio_options_hi_t _pad_0x4C
delmember audio_options_hi_t _pad_0x8C
delmember audio_options_hi_t _pad_0xCC
addmember audio_options_hi_t rows_9_mat_rest 0x4C f32[8] | src=access trace | w=0
addmember audio_options_hi_t rows_10_mat_rest 0x8C f32[8] | src=access trace | w=0
addmember audio_options_hi_t rows_11_mat_rest 0xCC f32[8] | src=access trace | w=0
#   battle_state.fog: 27 venue light colours (19 + the 8 of the venue light cheat), over the three single-byte roots of the first cheat colour
memberattr battle_state_t fog | count=27
rootattr state_fog_red | drop
rootattr state_fog_green | drop
rootattr state_fog_blue | drop
#   __osContPifRam 0x80037AA0..0x80037ADF: the 64-byte PIF block, eight 8-byte channel frames (__OSContRequesFormat / __OSContReadFormat; the PIF status
#   byte is the block's last). The sessions' accesses at 0x80037AB0.. are frame 2's bytes, not a queue: libultra's __osPiAccessQueue is 0x80037C78 (slots
#   0x80037C70), made by __osPiCreateAccessQueue 0x8000DBC0, a platform object of hw.c (s_pi_access_queue)
rootattr pifram | count=8
rootattr pi_access_queue_record | drop=type
#   roots the lanes added, retyped, resized or removed in the generated files (applied to the final model; the untyped runs give up their bytes)
rootattr pending_fb | ptr=u16
rootattr timerlist | drop
addroot rdp_init_dl 0x8002E4A0 GfxCmd 17 | src=lane-model | w= | late=6
addroot rsp_init_dl 0x8002E528 GfxCmd 7 | src=lane-model | w= | late=7
rootattr inend | ptr=u8
rootattr dcache_hint_counter | ptr=PiRequest
rootattr hw_ai_thread_stack | ptr=u8
rootattr codebook_buffers | ptr=u8
rootattr sample_cache_buffers | ptr=u8
rootattr sample_search_result | ptr=const:u8
rootattr sample_frequency_addr | ptr=const:u8
rootattr layer_found_entry | ptr=const:u8
addroot inflate_window 0x80084A50 InflateWindow 2 | src=lane-model | w= | late=5
rootattr cheat_frame_scale_table | count=4
addroot fixed_cam_records 0x801106D0 FixedCamRecord 30 | w=
rootattr track_fixed_cam_table | ptr=FixedCamRecord | tsv_target=FixedCamRecord
rootattr car_tune_idx | count=65 ;;      /* option 6 (the second paint colour): 13 defaults, then 13 a player */
rootattr car_paint_green | drop
rootattr car_variant_idx | count=65 ;;   /* option 7 (the third paint colour): 13 defaults, then 13 a player */
rootattr car_paint_blue | drop
rootattr tune_table | count=3
rootattr c_identity | struct=Xform ;;   /* the identity transform (3x3 identity, position 0) the original shares: an owner of scene nodes */
rootattr const_f32_0 | drop
rootattr const_f32_1 | drop
rootattr default_view_up_x | drop
rootattr default_view_up_y | drop
rootattr default_view_up_z | drop
rootattr default_view_target | drop
rootattr default_view_pos | drop
addroot frame_swap_parity 0x801161CC u32 1 | src=frame_event_dispatch 0x800EE5DC | w=1 ;;   /* frame_event_dispatch: bit 0 toggles at every frame-done message (type 2) */
rootattr venue_palettes | w= ;;   /* 0x8011AE58 .. 0x8011AF90: three palettes of 26 colour words (RGBA) that venue_ptr_table[0..18] name per track; word 0 is the default car colour */
rootattr debug_spawn_entries | w= ;;   /* the 12 section lists debug_spawn_list_addr names (s16 entries, 8 bytes each, the first after arena_last_placed, the 11th at +0xC of its slot) */
rootattr debug_spawn_list_addr | ptr=const:s16
addroot venue_static_spin 0x80118D70 AngleVec 6 | w=
rootattr venue_static_lists | w= ;;   /* the two lists venue_static_state names (0x80118DB8, 0x80118DC4) */
addroot tex_flipbook_items_lo 0x80118EE8 TexItem 31 | src=lane-model | w= | late=1
rootattr static_flipbook_frames | src=lane-model | w= | count=10 | struct=TexItem
addroot tex_flipbook_items_hi 0x801190D4 TexItem 40 | src=lane-model | w= | late=2
addroot tex_sequences 0x801192B4 TexSequence 210 | src=lane-model | w= | late=3
rootattr tex_flipbook_table | src=lane-model | count=19
addroot tex_anim_rows 0x8011A368 TexAnimRow 62 | src=lane-model | w= | late=4 ;;   /* 0x8011A368 .. 0x8011A840: the rows of the 19 lists, up to the last list's null row at 0x8011A82C */
rootattr tex_anim_table | src=lane-model | count=19
rootattr venue_ptr_table | ptr=const:
rootattr cb_frame | fn=AudioFrameFn
addroot snd_service_hooks 0x8011EAAC u32 8 | w=1
rootattr ui_word_table | ptr=u8
rootattr song_table | count=16
addroot song_name_text 0x8011F0B0 u8 100 | w=1000000 | macro=TEXT_ROOT
addroot sound_name_text 0x8011F114 u8 1208 | w=1 | macro=TEXT_ROOT
rootattr car_shadow_stretch | count=14
addroot car_model_name_text 0x8011F9F4 u8 104 | w=1000000 | macro=TEXT_ROOT
addroot car_name_text 0x8011FA5C u8 120 | w=1000000 | macro=TEXT_ROOT
rootattr remap | count=19
addroot board_texture_name_text 0x8011FB20 u8 1824 | w=1000000 | macro=TEXT_ROOT
rootattr clock_beep_sound_on | drop
rootattr countdown_texture_names | w=1000000 | macro=TEXT_ROOT | count=20 | kind=u8
addroot background_texture_name_text 0x801202A8 u8 79 | w=1000000 | macro=TEXT_ROOT
rootattr force_scale_by_difficulty | src=lane-model | w= | count=4
addroot fmt_results_drone 0x8012031C u8 8 | src=lane-model | w= | late=8
addroot fmt_results_time 0x80120324 u8 16 | src=lane-model | w= | late=9
addroot fmt_results_best_lap 0x80120334 u8 16 | src=lane-model | w= | late=10
addroot fmt_lap_table_finish 0x80120360 u8 16 | w=1000000
addroot fmt_lap_table_best 0x80120370 u8 16 | w=1000000
addroot fmt_lap_table_lap 0x80120380 u8 16 | w=1000000
addroot fmt_kills_count 0x8012039C u8 4 | w=1000000
addroot fmt_kills_score 0x801203A0 u8 4 | w=1000000
rootattr random_names_chars | w= ;;   /* the name strings random_names / results_menu_state name */
addroot fmt_unlock_circuits 0x8012062C u8 8 | w=1000000
addroot fmt_unlock_trans 0x80120634 u8 8 | w=1000000
addroot fmt_unlock_engines 0x8012063C u8 8 | w=1000000
addroot fmt_unlock_tires 0x80120644 u8 8 | w=1000000
addroot fmt_unlock_frames 0x8012064C u8 8 | w=1000000
addroot fmt_ghost_saved_time 0x80120654 u8 16 | w=1000000
addroot fmt_ghost_entry_time 0x80120664 u8 16 | w=1000000
rootattr hint_texts_chars | w= ;;   /* the strings hint_texts / results_menu_state name */
rootattr race_hud_blits_chars | w= ;;   /* the image names race_hud_blits / results_menu_state name */
rootattr surface_curves | count=4
addroot language_name_text 0x80120F5C u8 60 | w=1000000 | macro=TEXT_ROOT
addroot options_row_text 0x80120F98 u8 108 | w=1000000 | macro=TEXT_ROOT
rootattr debris_accel | count=3
addroot ellipsis_text 0x80121DE8 u8 4 | w=1000000 | macro=TEXT_ROOT
addroot flipbook_item_text 0x80121DEC u8 400 | w=1000000 | macro=TEXT_ROOT
addroot flipbook_frame_text 0x80121F7C u8 692 | w=1000000 | macro=TEXT_ROOT
rootattr tex_anim_row_names | w= ;;   /* the texture names of tex_anim_rows (first run) */
rootattr tex_anim_row_names_2 | w= ;;   /* the texture names of tex_anim_rows (second run) */
rootattr tex_anim_row_names_3 | w= ;;   /* the texture names of tex_anim_rows (third run) */
rootattr track_name_strings_chars | w= ;;   /* the strings track_name_strings names ("TRACK 1" ..) */
rootattr paint_colors | count=32
addroot venue_object_name_text 0x80122740 u8 2844 | w=1000000 | macro=TEXT_ROOT
rootattr g_grid_base | ptr=const:u8
rootattr car_model_slot_ready | count=52 ;;      /* the ready flags of the 52 car ids (0x8013FE90 .. 0x8013FEC3) */
rootattr profile_slot_records | ptr=PakEntry | tsv_target=PakEntry | w= ;;  /* the pak entry records of profile_slots_init (0x8013FEC4) */
rootattr language_id | w=1
rootattr scene_boxes | ptr=ModelNode
rootattr music_song_data | ptr=const:u8
rootattr g_polylists | ptr=const:u8
rootattr audio_groups_data | ptr=const:u8
rootattr g_vidx | ptr=const:u8
rootattr audio_records_data | ptr=const:u8
addroot dma_list_done 0x80153F1C ptr 1 | ptr=c:OSMesgQueue | w=1000000 | macro=PTR_ROOT
rootattr track_blob | ptr=u8
rootattr frame_buffer_1 | ptr=u16
rootattr fx_descriptors_0 | drop
rootattr fx_descriptors_1 | drop
rootattr fx_descriptors_2 | drop
rootattr sample_records | drop
rootattr voice_slots_view | drop
rootattr stunt_hud_blits_chars | w= | count=182 ;;   /* the image names stunt_hud_blits names (battle-HUD overlay) */
rootattr battle_hud_blits_chars | w= | count=94 ;;   /* the image names battle_hud_blits names (battle-HUD overlay) */
rootattr stunt_icon_ring | count=4
rootattr track_venue_name | ptr=u8 | count=20
rootattr track_venue_blit_owner | ptr=const:u8
rootattr track_arrow_blit_name | ptr=const:u8
rootattr car_select_text | count=668
rootattr cir_text | base=0x803B8668 | count=384
rootattr version_format | count=12
addroot mode_name_strings 0x803B87F4 u8 96 | w=1000000 | macro=TEXT_ROOT
rootattr row_names_chars | w= | count=141 ;;   /* the strings row_names names (front-end overlay) */
rootattr records_row_names_chars | w= | count=165 ;;   /* the strings records_row_names / fe_ovl name (front-end overlay) */
rootattr records_totals_row_tex_lo | count=8
addroot menu_row_strings 0x803B8C78 u8 96 | w=1000000 | macro=TEXT_ROOT
rootattr after_title_blits_chars | w= | count=30 ;;   /* the image names after_title_blits / fe_ovl name (front-end overlay) */
#   untyped runs the lanes removed (no home in the model any more: the platform's scheduler words, the removed audio voice / codebook / sample
#   cache roots whose records are heap objects now, the text bytes between the format strings) and gave back
rawdrop 0x8002E928 0x8002E92C
rawdrop 0x8002E960 0x8002E964
rawdrop 0x8002E998 0x8002E99C
rawdrop 0x80120390 0x8012039C
rawdrop 0x801A8540 0x801A9240
rawdrop 0x801ADB00 0x801AE280
rawdrop 0x802142E0 0x80215AF8
rawgap 0x8017A640 28
#   presentation of types.h: the headers the model's types come from, the C types the members name, comments of the lanes
hinclude "native/index_union.h"
hinclude "native/tex_frame.h"
hinclude "native/loaders/nl_objs.h" ;;   /* NlPalette: palette records of the state (TrackLight, CarModelSlot) */
htypedef struct FrameDl FrameDl; ;;   /* a frame block of the 3D display list (native/gfx3d.h) */
htypedef struct GuMtx GuMtx; ;;       /* a fixed-point matrix (native/gu_types.h) */
cdoc PickSlots ; battle_pickup_setup allocates pick_tab.count * 8 bytes and makes it with n64_obj_new_bytes, so the record holds count slots
memberattr RankIds id | ctype=IndexUnion | flag=MEMBER_INDEX ;;     /* an owner record (a profile handle, a ghost node) or a name-table row (rank_id.h) */
memberattr NameEntrySource owner | ctype=IndexUnion | flag=MEMBER_INDEX ;;      /* the profile the name comes from, or the name-table row (rank_id.h) */
memberattr SeqData option_word | padname=optional08
rgroup byte_roots after pak_entries | roots=debug_spawn_entries,venue_static_lists,random_names_chars,hint_texts_chars,race_hud_blits_chars,tex_anim_row_names,tex_anim_row_names_2,tex_anim_row_names_3,track_name_strings_chars,stunt_hud_blits_chars,battle_hud_blits_chars,row_names_chars,records_row_names_chars,after_title_blits_chars ;;/* strings and byte tables of the data sections that pointer words of the sections name (byte roots, data_section.c resolves a word into them) */
text h after extern s16 language_id; ;;extern CarModelSlot car_model_slots[52];
cinclude <string.h>
cinclude "native/heap.h" ;;   /* heap_arena_clear: the bss clears zero the bytes of the overlay region block too */
#   native_layout.c: the overlays' bss clears (overlay loader)
bssclear overlay_a_bss_clear 0x803B9A50 0x803BAE20 ;;/* overlay A (frontend): the bss of the overlay, [0x803B9A50, 0x803BAE20): every root and untyped run of the model inside it and the bytes the overlay region block holds there zeroed, as the overlay loader's bzero of the bss does */
bssclear overlay_b_bss_clear 0x80394F70 0x8039B440 ;;/* overlay B (race): the bss of the overlay, [0x80394F70, 0x8039B440): every root and untyped run of the model inside it and the bytes the overlay region block holds there zeroed, as the overlay loader's bzero of the bss does */
ctail
#   native_model.md: the note of lane S2B-M on the raw runs that left the model
mdtext
mdtext ;;## Untyped runs no native code reads (lane S2B-M)
mdtext ;;- 1965 of the 2577 raw runs (214937 bytes) left the model: no native function reads them on any path of the live memory view over 26 of the 27 sessions (tools/native/raw_unused.tsv: one row per area, the method and the evidence); gen_native.py makes no raw run over those ranges. Raw runs left: 612 (2705388 bytes of bytes_store), each with its measured native readers in tools/native/raw_readers.tsv.
#   (multiview, 2b00c492d / f80e726e7) AnimScene.cur names the AnimCtl or, before anim_path_reset, the file's object id; the loader records the model
#   names over heap payloads (heap_records_attach: road tables, font metrics), whose C structs are the loaders'
memberattr AnimScene cur | ctype=IndexUnion | flag=MEMBER_INDEX ;;   /* the AnimCtl the path code runs (owner), or before anim_path_reset names one the file's object id (index) / -1 */
text c after #include "native/layout.h" ;;#include "native/loaders/nl_formats.h"   /* the loader records the model names over heap payloads: NlRoutePt8, NlFontGlyph, NlFontMetrics */
struct NlRoutePt8 8 | late | extern
  x     0 s16
  y     2 s16
  z     4 s16
  speed 6 u8
  type  7 u8
struct NlFontGlyph 12 | late | extern
  image 0 u32
  code  4 bytes[8]
struct NlFontMetrics 16 | late | extern
  hdr   0 bytes[16]
#   NlModelLevel / NlModel (nl_objs.h): an OBHD record of a model bank, 88 bytes (name, format word, radius, level count, four 16-byte levels: texture, flags,
#   switch distance, display list, vertices). A level's list or vertex word that names no place is the word (a token: the unused levels' words)
struct NlModelLevel 16 | late | extern
  tex    0 u16
  flags  2 u16
  dist   4 f32
  dl     8 ptr u8
  vtx   12 ptr u8
struct NlModel 88 | late | extern
  name    0 bytes[12]
  fmt    12 u32
  radius 16 f32
  spare  20 u16
  nlevels 22 s16
  level  24 NlModelLevel[4:16]
#   NlPalette (nl_objs.h): the PLHD record of a palette bank, 24 bytes (name, first and last entry, the colours pointer)
struct NlPalette 24 | late | extern
  name    0 bytes[16]
  first  16 u8
  last   17 u8
  spare  18 u16
  colors 20 ptr u8
#   NlTexture (nl_objs.h): the TXHD directory entry of a texture bank, 36 bytes (name, size, format, palette index, image or display-list pointer, flags)
struct NlTexture 36 | late | extern
  name     0 bytes[16]
  width   16 u16
  height  18 u16
  siz     20 u8
  fmt     21 u8
  palette 22 s16
  image   24 ptr u8
  flags   28 u32
  spare   32 u32

# ---- lane w6-arrays: the extents of the record arrays the game allocates (`arraycount TYPE BASE COUNT[*MUL][+ADD]`, layout_array_counts in native_layout.c).
# The records of TYPE start at the pointer BASE and number COUNT: the count member the allocating code keeps (or the number it allocates), times MUL, plus
# ADD. COUNT `block`: no member keeps the count, the records fill the heap block BASE names (its header's size). `ROOT[]` is every element of a global
# array (a COUNT without `[]`: one member for every element). The importer of a recorded image (tools/native/harness/n64_ser.c) takes a record array's
# length from these rows, from the block header of the heap block that holds it, or reports that it has none.
arraycount SndNode snd_sources.table snd_sources.capacity ;;   /* boot_gfx: the sound sources */
arraycount SndPriorityNode snd_priority_tree.nodes snd_sources.capacity ;;   /* boot_gfx: one priority node per source */
arraycount EventNode events.pool 6 ;;   /* boot_gfx: EVENT_COUNT event nodes */
arraycount VoiceSlot snd_voices.table snd_voice_slot_count.count ;;   /* voices_init */
arraycount VoiceReq voice_req.pool snd_voice_slot_count.count*3 ;;   /* voices_init: three requests per voice */
arraycount ListenerNode snd_buffers.listener snd_buffers.listener_count ;;   /* snd_listener_voice_pools_init */
arraycount VoiceEntity snd_buffers.voice_manager snd_buffers.voice_manager_count ;;   /* snd_listener_voice_pools_init */
arraycount PiRequest pi_requests hw.dma_slot_count*2 ;;   /* hw_dma_init: the request list */
arraycount PiRequest pi_list.requests pi_list.count ;;   /* dma_list_start: the running DMA list's requests */
arraycount CodebookNode codebook_nodes hw.dma_slot_count ;;   /* hw_dma_init -> hw_codebook_cache_init */
arraycount AudioBlock hw.sfd_buffer0 hw.sfd_block_count ;;   /* hw_voices_alloc */
arraycount AudioBlock hw.sfd_buffer1 hw.sfd_block_count
arraycount ObjNode obj_pool.mem obj_pool.count ;;   /* level_object_pools_init: the battle pool's nodes */
arraycount ObjNode obj_pool_nodes 15 ;;   /* level_object_pools_init: SMALL_POOL_NODES nodes in the 120-byte block */
arraycount NlTexture texture_tabs[].first texture_tabs[].count ;;   /* the loader's TXHD records of a texture bank */
arraycount NlPalette palette_tabs[].pal palette_tabs[].count ;;   /* the PLHD records of a palette bank */
arraycount NlModel model_tabs[].ptr model_tabs[].count ;;   /* the OBHD records of a model bank */
arraycount SampleCacheLine sample_cache_lines block ;;   /* hw_sample_cache_init: sample_cache_lines_per_voice[mode] * voices records (hw_dma_init), a product no member keeps */
arraycount PakEntry profile_slot_records block ;;   /* profile_slots_init: (expansion_pak ? 12 : 1) * 3 records, a count no member keeps */
arraycount VtxRec track_venue_dl[].verts fe_ovl.track_select_vertex_rows*4+4 ;;   /* fe10_tracksetup.c: heap_block(rows * 64 + 0x40) of 16-byte vertices */
arraycount GfxCmd track_venue_dl[].dl fe_ovl.track_select_vertex_rows*5+7 ;;   /* fe10_tracksetup.c: heap_block(rows * 40 + 0x38) of 8-byte commands */

# ---- The online version's 16 seats (plans/online.md "Getting to 16 players", plans/online-seats16.md). `rootattr NAME | seats=16` grows the native
# array to 16 elements; the original's elements keep their N64 home (the layout row keeps the original's count), elements from that count on are
# host-only seats with no N64 home, so the memory image, the serializer and G-ram see the original's tables unchanged.
#   per car (6 in the original: the race's six cars)
rootattr cars | seats=16
rootattr game_car | seats=16
rootattr ai_steer | seats=16
rootattr ai_brake | seats=16
rootattr ai_gas | seats=16
rootattr ai_prev | seats=16
rootattr ai_base | seats=16
rootattr carflags | seats=16
rootattr car_specs | seats=16
rootattr crash_trail_points | seats=16
rootattr car_effect_recs | seats=16
rootattr car_particle_pools | seats=16
rootattr car_sound_sets | seats=16
rootattr car_wheel_layers | seats=16
rootattr finish_cam | seats=16
rootattr place_points | seats=16
rootattr gShadowTextureId | seats=16
rootattr finished | seats=16
#   per car (8 in the original)
rootattr ai_list | seats=16
rootattr car_sound_skip_next | seats=16
rootattr car_appearance_applied | seats=16
rootattr battle_stats | seats=16
rootattr battle_ovl_hud_marker_state | seats=16
rootattr battle_mount | seats=16
rootattr hud_coin_icon | seats=16
rootattr controls_changed | seats=16
#   the car slot table (14 in the original)
rootattr slots | seats=16
#   per controller port (4 in the original): the pad layer, a pad per seat
rootattr pads | seats=16
rootattr pad_cur | seats=16
rootattr pad_calib | seats=16
rootattr pad_sticks | seats=16
rootattr pad_repeat_ts | seats=16
rootattr prev | seats=16
rootattr latch | seats=16
rootattr pad_edge_now | seats=16
rootattr stickb | seats=16
rootattr stick_dpad | seats=16
#   per player (4 in the original)
rootattr players | seats=16
rootattr lap_index | seats=16
rootattr best_lap | seats=16
rootattr lap_times | seats=16
rootattr finish_order | seats=16
rootattr stunt_stats | seats=16
rootattr stunt_scores | seats=16
rootattr stunt_tricks | seats=16
rootattr bomb_slots | seats=16
rootattr team_kills | seats=16
rootattr team_table | seats=16
#   the race's car lists (7 and 8 in the original): the human list and the round-robin list
rootattr local_player_list | seats=16
rootattr rr_list | seats=16
#   the results order (12 in the original, 6 used)
rootattr results_order_slots | seats=16
#   per car: the sound-ready flags (8 in the original) and the four skid marks of a car (24 = 6 x 4 in the original)
rootattr sfx_ready | seats=16
rootattr skid_marks | seats=64
#   the results' tie flags per human (8 in the original)
rootattr tied_with_winner | seats=16
#   per car: the checkpoint crossing state (6 in the original) and the lap-time popups and splits (4 in the original, by car slot of a human)
rootattr prev_pos | seats=16
rootattr prev_dot | seats=16
rootattr laptime_timer | seats=16
rootattr split_time | seats=16
rootattr split_last | seats=16
# ---- pools that hold per-car records, grown for 16 cars (the original's records keep their N64 home; the rest are host-only)
#   the transform pool (150 in the original)
rootattr xform_pool | seats=400
#   the scene nodes (600 in the original; render/scene_native.h): the simulation's part (1024) and the view's of an online match (64), each with its
#   discard record. Measured peaks (tools/rollback/dl_peak.c, 16 cars, every venue, 1-4 views, HQ off/on): 601 simulation nodes, 17 view nodes
rootattr models | seats=1088
rootattr crash_fx_alpha | seats=16
#   battle, per player (4 in the original): the last placement time, the lock-on state, the HUD record of a player
rootattr arena_last_placed | seats=16
rootattr battle_lock | seats=16
rootattr battle_hud | seats=16
#   per human car (4 in the original; impact_points 5 a car): the impact, scrape, horn and bog sound state
rootattr layers | seats=16
rootattr impact_snd_handle | seats=16
rootattr impact_scrape_timers | seats=16
rootattr impact_scrape_state | seats=16
rootattr impact_points | seats=80
rootattr impact_kind_time | seats=16
rootattr impact_hit_time | seats=16
rootattr horn_handle | seats=16
rootattr bog_sound_handle | seats=16
rootattr horn_last_time | seats=16
#   battle (race_seats.h): the line of sight of every car from the 4 local views (4 x 4 in the original: los[4 * car + view]) and the score matrix
#   (4 x 4; a larger match indexes it 16 x 16, battle_score_cell)
rootattr los | seats=64
rootattr score_grid | seats=256
#   battle pools (24 in the original): projectiles and their effect objects, for 16 players' weapons (battle_init: 96 in a larger match)
rootattr weapon_recs | seats=96
rootattr fx_nodes | seats=96
