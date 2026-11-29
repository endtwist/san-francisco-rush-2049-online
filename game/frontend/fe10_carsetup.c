/*
 * fe10_carsetup — set-up of the car-select screen.
 *
 * fe_car_setup runs from the screen handler while the set-up flag (car_select_open) is 0. It starts with the ghost-list helper and requests the screen's resources (resource ids 0x3E, then 0x50 and 0x3D in
 * attract mode, otherwise a venue-dependent set), builds each player's records, option lists and models and the UI element boxes, and sets the cursors and default values from the player count (num_humans)
 * and the language byte (lang).
 *
 * ROM: 0x803A0FD8 (3796 bytes)  fe_car_setup
 *
 * Native: a player's screen state is the car_select_* arrays (cursor row, top row, input armed, confirmed, part sound, the car and its list index, the 13-car list with its count, the list entries with
 * their highlight / heading / offset / car), the option tables are car_trans / car_engine / car_tire / car_frame / car_colour (13 defaults, then the current option of each car for each player in `current`),
 * car_param_idx, car_tex_index, car_tune_idx, car_variant_idx and the wheel scale tables (the same 13 + 52 layout), the two arrow models of a player are car_select_arrow_nodes with the scene nodes the
 * transforms of car_name_boards carry. The profile of a player is players[p].profile. The screen's 38 blits are car_select_blits (NewMultiBlit's descriptors); the 48 transforms it allocates are kept
 * as handles in the table of transform owners (owner_table_set). The callees take typed pointers (their own ports); the player of fe_car_rows_setup is its argument.
 *
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "native/profile_view.h"
#include "native/bits.h"

/* callee ports: the native functions of their files, called directly */
Xform *pp_xform_alloc(void);
void init_state_begin(void);   /* modes/init_state_begin.c: init_state_begin with the current player's profile */
void viewport_fullscreen_set(void);
s32 split_views_setup_2p_full_width(s32 count);
void pp_car_slots_shuffle_load(s32 force);
void car_model_tables_init(s32 for_game);
void pp_view_frame_quads_create(void);
UiBox *pp_ui_box_create(s32 x1, s32 y1, s32 x2, s32 y2, s32 style, s32 anim, s32 anim_id, s32 own);
void mat3_copy(const f32 *src, f32 *dst);
s32 bsp_resource_request(u32 id, u32 reload, u32 async, u32 kind, void *arena);   /* boot/boot_spine.c */
s32 pp_res_record_find_by_name(const u8 *name, s8 first, s8 last, s8 complain);
s32 pp_sign_extend_call(s32 id, Xform *object, s32 index, u32 flags);
void scene_node_hide(s32 node, s32 mode, u32 views);
void scene_node_show(s32 node, s32 mode, u32 views);
Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);
void pp_view_records_reset_all(void);
void pp_view_records_update(void);
void controller_and_player_input_clear(void);
s8 pp_profile_car_part_get(const ProfileRef *handle, u8 car, u8 option);
void pp_profile_car_part_set(ProfileRef *obj, u8 index, u8 field, s8 value);
u8 pp_profile_car_get(const ProfileOwner *owner);
void pp_profile_car_set(ProfileRef *handle, u8 value);
u8 pp_profile_colour_get(const ProfileOwner *owner);
s8 pp_unl_car_unlocked(s32 row, s32 col);
s8 pp_unl_trans_unlocked(s32 row, s32 column);
s8 pp_unl_engine_unlocked(s32 row, s32 column);
s8 pp_unl_tire_unlocked(s32 row, s32 column);
s8 pp_unl_frame_unlocked(s32 row, s32 col);
/* the other functions of the car-select overlay (fe10_carfns1.c) */
void fe_car_ghosts(void);
void fe_car_stat_factors(s32 p);
void fe_car_rows_build(s32 p);
void fe_car_rows_setup(s32 player);

#define CAR_SELECT_FOV 90.0f    /* the horizontal field of view of the car-select view (degrees) */
#define CARS 13                 /* the cars of a player's list; an option table holds 13 defaults, then 13 entries a player */
#define OPTION_CURRENT 13       /* the chosen values follow the 13 defaults */
#define OPTION_MODEL_ROW 136    /* the model-type option's table inside car_tex_index */
#define OPTION_SOUND_ROW 68     /* the sound option's table inside car_tex_index */
#define LIST_ENTRY_STRIDE 13    /* car_select_entries: 13 entries a player */
#define ARROW_NAME_SIZE 12      /* the arrow model record names of car_select_arrow_names are 12 bytes apart */
#define BOXES 4
#define XFORMS 48
#define BLITS 38

/* the unit matrix every transform of the screen starts from */
static const f32 identity_matrix[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };

/* the car and the colour of the current mode block of the player's profile, read through the profile chain the handle leads to
 * (ProfileRef -> ProfileSlot -> ProfileData -> ProfileBlock, profile_view_of) */
static u8 profile_car(const PlayerRec *rec)
{
    ProfileView view;

    return pp_profile_car_get(profile_view_of(&view, rec->profile));
}

static u8 profile_colour(const PlayerRec *rec)
{
    ProfileView view;

    return pp_profile_colour_get(profile_view_of(&view, rec->profile));
}

static ProfileRef *profile_ref(const PlayerRec *rec)
{
    return (ProfileRef *)rec->profile;
}

/* the saved option `option` of car c in the profile of the player */
static s8 profile_option(const PlayerRec *rec, s32 c, s32 option)
{
    return pp_profile_car_part_get(rec->profile, (u8)(c & 0xFF), (u8)option);
}

/* the option byte at *slot, while the unlock test (player, value) says 0: value - 1, at -1 -> 0 and stop */
static void unlock_fix(s8 (*unlocked)(s32 row, s32 column), s32 p, s8 *slot)
{
    s32 v;

    if (unlocked(p, (s32)*slot) != 0)
        return;
    for (;;) {
        *slot = (s8)(*slot - 1);
        v = *slot;
        if (v < 0) {
            *slot = 0;
            return;
        }
        if (unlocked(p, v) != 0)
            return;
    }
}

/* entry `index` of the table of transforms the models are placed with (4 rows of 12: xform_owner; scene_node_create_owned reads it) */
static void owner_table_set(s32 index, Xform *xf)
{
    xform_owner[array_index(index, XFORMS, __LINE__) / 12].xf[index % 12] = xf;
}

static u32 req(u32 id)
{
    return (u32)bsp_resource_request(id, 0, 0, 0, NULL);
}

/* the parts of every car (rows 2 .. 14 of the car-select tables, 13 entries per player at 13 + 13p + car) from player p's profile, each part
 * stepped down to an unlocked one (and written back to the profile); the start of fe_car_setup's per-player set-up. The online match start
 * (game/boot/boot_match.c) calls it for its local players. */
void fe_car_parts_from_profile(s32 p)
{
    PlayerRec *rec = &ARRAY_AT(players, p);
    s8 *trans = &car_trans.current[CARS * p];
    s8 *engine = &car_engine.current[CARS * p];
    s8 *tire = &car_tire.current[CARS * p];
    s8 *frame = &car_frame.current[CARS * p];
    s8 *param = &car_param_idx.v[OPTION_CURRENT + CARS * p];
    s8 *model_row = &car_tex_index[OPTION_MODEL_ROW + OPTION_CURRENT + CARS * p];
    s8 *tune = &car_tune_idx[OPTION_CURRENT + CARS * p];
    s8 *variant = &car_variant_idx[OPTION_CURRENT + CARS * p];
    s8 *part8 = &car_tex_index[OPTION_CURRENT + CARS * p];
    s8 *sound_row = &car_tex_index[OPTION_SOUND_ROW + OPTION_CURRENT + CARS * p];
    f32 *wheel_front = &wheel_scale_front[OPTION_CURRENT + CARS * p];
    f32 *wheel_rear = &wheel_scale_rear[OPTION_CURRENT + CARS * p];
    s32 c;

    for (c = 0; c < CARS; c++) {
        trans[c] = (s8)profile_option(rec, c, 0);
        engine[c] = (s8)profile_option(rec, c, 1);
        unlock_fix(pp_unl_engine_unlocked, p, &engine[c]);
        pp_profile_car_part_set(profile_ref(rec), (u8)(c & 0xFF), 1, engine[c]);
        tire[c] = (s8)profile_option(rec, c, 2);
        unlock_fix(pp_unl_tire_unlocked, p, &tire[c]);
        pp_profile_car_part_set(profile_ref(rec), (u8)(c & 0xFF), 2, tire[c]);
        frame[c] = (s8)profile_option(rec, c, 3);
        unlock_fix(pp_unl_frame_unlocked, p, &frame[c]);
        pp_profile_car_part_set(profile_ref(rec), (u8)(c & 0xFF), 3, frame[c]);
        param[c] = (s8)profile_option(rec, c, 4);
        if (game_mode != 4 && param[c] >= 2)
            param[c] = 1;
        model_row[c] = (s8)profile_option(rec, c, 5);
        tune[c] = (s8)profile_option(rec, c, 6);
        variant[c] = (s8)profile_option(rec, c, 7);
        part8[c] = (s8)profile_option(rec, c, 8);
        sound_row[c] = (s8)profile_option(rec, c, 9);
        wheel_front[c] = (f32)(s32)profile_option(rec, c, 10) / 100.0f + 0.75f;
        wheel_rear[c] = (f32)(s32)profile_option(rec, c, 11) / 100.0f + 0.75f;
        if (cheat_tire_scaling == 0) {
            wheel_front[c] = wheel_scale_front[c];
            wheel_rear[c] = wheel_scale_rear[c];
        }
    }
}

/* player p's gearbox (PlayerRec.active, the byte the native names call the colour: race_init reads it as the transmission) from the profile,
 * stepped down to an unlocked one (6 in battle), into every car's row of car_colour */
void fe_car_gearbox_from_profile(s32 p)
{
    PlayerRec *rec = &ARRAY_AT(players, p);
    s32 c;

    if (game_mode == 6) {
        rec->active = 6;
    } else {
        u32 colour = profile_colour(rec);

        rec->active = (u8)colour;
        if (pp_unl_trans_unlocked(p, (s32)(colour & 0xFFu)) == 0) {
            for (;;) {
                u32 t = (u32)rec->active - 2u;

                rec->active = (u8)t;
                /* (a value & 0xFF is never negative: the ROM's +2 fix-up arm is dead code) */
                if (pp_unl_trans_unlocked(p, (s32)(t & 0xFFu)) != 0)
                    break;
            }
        }
    }
    for (c = 0; c < CARS; c++)
        car_colour.current[CARS * p + c] = (s8)rec->active;
}

void fe_car_setup(void)
{
    s32 n;
    s32 p;
    s32 i;

    fe_car_ghosts();
    req(0x3E);
    if (expansion_pak != 0) {
        req(0x50);
        req(0x3D);
    } else if (track_index >= 6) {
        req(0x50);
    } else {
        req(0x51);
    }

    n = num_humans;
    car_all_confirmed = 0;
    if (n > 0) {
        p = 0;
        do {
            ARRAY_AT(car_row_cursor, p) = 0;
            ARRAY_AT(car_input_armed, p) = 1;
            ARRAY_AT(car_select_top_row, p) = 1;
            ARRAY_AT(car_confirmed, p) = 0;
            ARRAY_AT(car_part_sound, p) = -1;
            fe_car_stat_factors(p);
            n = num_humans;
            p++;
        } while (p < n);
    }
    if (n > 0) {
        /* the car-order list of each player: the 13 cars of car_select_order */
        p = 0;
        do {
            s32 j;

            ARRAY_AT(car_count, p) = 0;
            for (j = 0; j != CARS; j++) {
                s32 v = ARRAY_AT(car_count, p);

                ARRAY_AT(car_list, CARS * p + v) = car_select_order[j];
                ARRAY_AT(car_count, p) = (s16)(v + 1);
            }
            p++;
        } while (p < n);
    }
    for (i = 0; i < XFORMS; i++)
        owner_table_set(i, pp_xform_alloc());
    init_state_begin();
    padkind[0] = 0;
    padkind_1 = 0;
    padkind_2 = 0;
    padkind_3 = 0;
    /* the full-screen field of view: one store to the word the decompiler spelled game_car[6].nav_seg_len (fov_and_search_clock), no car's word */
    fov_and_search_clock.fov_bits = f32_to_bits(CAR_SELECT_FOV);
    viewport_fullscreen_set();
    nplayers = num_humans;
    if (nplayers == 3)
        nplayers = 4;
    if (game_mode == 2) {
        car_extra_slots = 3;
        nplayers = 4;
        if (expansion_pak == 0) {
            car_extra_slots = 1;
            nplayers = 2;
        }
    }
    split_views_setup_2p_full_width((s32)nplayers);
    {
        /* the camera values: one view / more views */
        const f32 *view = nplayers == 1 ? &car_select_view_params[0] : &car_select_view_params[3];

        car_select_view_scale = 1.0f;
        car_select_row_layout[0] = view[0];
        car_select_row_layout[1] = 40.0f;
        car_select_row_layout[2] = 0.0f;
        car_select_row_layout[3] = view[1];
        car_select_row_layout[4] = view[2];
        car_select_row_layout[5] = 15.0f;
        car_select_row_layout[6] = 11.25f;
    }
    pp_car_slots_shuffle_load(1);
    car_model_tables_init(1);
    pp_view_frame_quads_create();
    for (i = 0; i < BOXES; i++)
        car_boxes[i].box = pp_ui_box_create(-20, 0, -10, 10, 0xC0, 0, 0, 0);

    if (num_humans > 0) {
        p = 0;
        do {
            PlayerRec *rec = &ARRAY_AT(players, p);
            NameBoard *board = &ARRAY_AT(car_name_boards, p);
            s32 handle;
            f32 heading;

            mat3_copy(identity_matrix, board->board[0].m);
            mat3_copy(identity_matrix, board->board[1].m);
            /* the two arrow models: pp_sign_extend_call is scene_node_create with a 16-bit index */
            handle = pp_res_record_find_by_name(&car_select_text[0x1E4], 0, (s8)(lang.language - 1), 1);
            handle = pp_sign_extend_call(handle, &board->board[0], -1, 0x40000u);
            ARRAY_AT(car_select_arrow_nodes, p).node[0] = handle;
            handle = pp_res_record_find_by_name(&car_select_text[0x1E4 + ARROW_NAME_SIZE], 0, (s8)(lang.language - 1), 1);
            handle = pp_sign_extend_call(handle, &board->board[1], -1, 0);
            ARRAY_AT(car_select_arrow_nodes, p).node[1] = handle;
            scene_node_hide(ARRAY_AT(car_select_arrow_nodes, p).node[0], 1, 15);
            scene_node_hide(ARRAY_AT(car_select_arrow_nodes, p).node[1], 1, 15);
            if (game_mode == 2) {
                scene_node_show(ARRAY_AT(car_select_arrow_nodes, p).node[0], 0, 15);
                scene_node_show(ARRAY_AT(car_select_arrow_nodes, p).node[1], 0, 15);
            } else {
                u32 mask = 1u << ((u32)p & 31);

                scene_node_show(ARRAY_AT(car_select_arrow_nodes, p).node[0], 0, mask);
                scene_node_show(ARRAY_AT(car_select_arrow_nodes, p).node[1], 0, mask);
            }
            board->board[0].pos_y = 2.0f;
            board->board[1].pos_y = 2.0f;
            board->board[0].pos_z = 15.0f;
            board->board[1].pos_z = 15.0f;
            board->board[0].pos_x = 0.0f;
            board->board[1].pos_x = 0.0f;
            fe_car_rows_setup(p);
            heading = car_select_entry_heading;
            fe_car_parts_from_profile(p);
            /* the player's car: stepped down (0 -> 12) until it is unlocked */
            ARRAY_AT(car_choice, p) = (s8)profile_car(rec);
            if (pp_unl_car_unlocked(p, (s32)ARRAY_AT(car_choice, p)) == 0) {
                do {
                    s32 v = ARRAY_AT(car_choice, p);

                    if (v != 0)
                        ARRAY_AT(car_choice, p) = (s8)(v - 1);
                    else
                        ARRAY_AT(car_choice, p) = 12;
                } while (pp_unl_car_unlocked(p, (s32)ARRAY_AT(car_choice, p)) == 0);
            }
            /* its index in the car-order list */
            {
                s32 index;
                s32 count;

                ARRAY_AT(car_list_pos, p) = 0;
                index = ARRAY_AT(car_list_pos, p);
                count = ARRAY_AT(car_count, p);
                if (index < count) {
                    s32 car = ARRAY_AT(car_choice, p);

                    while (car != ARRAY_AT(car_list, CARS * p + index)) {
                        ARRAY_AT(car_list_pos, p) = (s8)(index + 1);
                        index = ARRAY_AT(car_list_pos, p);
                        if (index >= count)
                            break;
                    }
                }
                if (index >= count) {
                    ARRAY_AT(car_list_pos, p) = (s8)(p + 1);
                    ARRAY_AT(car_choice, p) = ARRAY_AT(car_list, CARS * p + (s32)ARRAY_AT(car_list_pos, p));
                    pp_profile_car_set(profile_ref(rec), (u8)ARRAY_AT(car_choice, p));
                }
            }
            ARRAY_AT(car_select_slot_car, p) = -1;
            fe_car_rows_build(p);
            {
                s32 count = ARRAY_AT(car_count, p);

                if (count > 0) {
                    s32 distance = -ARRAY_AT(car_list_pos, p);
                    s32 k = 0;

                    do {
                        s32 wrapped;

                        CarSelectEntry *entry = &ARRAY_AT(car_select_entries, LIST_ENTRY_STRIDE * p + k);

                        entry->offset = (s8)distance;
                        wrapped = entry->offset;
                        k++;
                        if (wrapped < 0)
                            entry->offset = (s8)(wrapped + count);
                        distance++;
                        entry->car = (s8)(ARRAY_AT(car_list, CARS * p + k - 1) + CARS * p);
                        entry->heading = heading;
                    } while (k < count);
                }
            }
            fe_car_gearbox_from_profile(p);
            p++;
        } while (p < num_humans);
    }
    car_select_blit = pp_NewMultiBlit(0, 0, &car_select_blits[0], BLITS);
    pp_view_records_reset_all();
    pp_view_records_update();
    controller_and_player_input_clear();
    car_select_open = 1;
}
