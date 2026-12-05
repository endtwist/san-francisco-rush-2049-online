/*
 * boot_players — the players screen (front-end state 0x20).
 *
 * Overlay (image A) functions, hand-ported from the ROM in boot reach order: pad status per frame (fe_players_pad_status), the rows
 * (fe_players_row_flags), the sub-state switch (fe_players_set_substate), a player's 3D entry
 * (fe_players_entry_init), car-taken tests, the choose handler for sub-state 0
 * (fe_players_choose), leaving the screen (fe_players_leave), set-up
 * (fe_players_setup), the state handler (fe_players_screen), the name entry
 * (fe_players_name_entry, sub-state 3) and the car choice (fe_players_car_select, sub-state 4).
 *
 * Native: the screen's data is the model's. players[] holds the pad edge words (edge: A 1, B 2, start 4; repeat: left 0x1000,
 * right 0x2000, up 0x400, down 0x800), the player's profile (handle_48) and the pad (port); players_panels[p] the 22 rows of
 * player p's panel (kind = the index into row_names, the scene node handle, the eased highlight, matrix and position);
 * panel_built, panel_snap and player_substate (0 choose, 1 chosen, 2 release the car, 3 name entry, 4 car choice, 5 / 6
 * options) are per player. players_row_enabled (14 a player) are the rows a player's cursor may rest on, rows_enabled the rows
 * shown; cursor_row the cursor, confirmed the "armed" byte of the chosen car, player_pad the pad whose profiles the cursor
 * lists, pad_profiles how many it has, players_profile the profile under the cursor. pad_status / pad_busy are per pad
 * (-4 no pad, -1 no pak, -2 / -3 pak error, else the listed profiles on the pad; busy: not enough room for a note).
 * The profiles listed are the nodes of the list ghost_refs_a (first / last): a profile (ProfileRef) is linked to the next
 * one by slot->link and to the previous by slot->prev, its pad is slot->note->note->port, its name slot->name; the four
 * default profiles are default_car[]. players_name_text is the name being typed, name_key its cursor (0..53 on the 6 x 9 grid,
 * -1 END, -2 DEL, -3 SPACE), name_length its length; players_dialog_text the copy under the delete dialog (name_pending, name_answer,
 * dialog_open). players_layout is the list layout, players_row_layouts[(n - 1) * 4].height the panel's height for n players, row_names / players_names
 * / players_consts the ROM texture names and layout constants, players_blit the screen's sound, players_setup /
 * players_confirm (1 all ready, 2 back) / players_sound / players_style the screen flags; player_board_active is the player's profile lock (set
 * once the profile is loaded), player_board_built the results screen's per-player state word, fov_and_search_clock.fov the field of view.
 * Frame slots are locals.
 * The text, scene node, matrix, texture and blit callees are called directly with typed pointers (the row's Xform, the NlTexture
 * of a name, the row-name strings, the profile note with the name).
 *
 * ROM: 0x80394834  fe_players_pad_status
 * ROM: 0x80394564  fe_players_row_flags
 * ROM: 0x80394B00  fe_players_set_substate
 * ROM: 0x80397AD8  fe_players_entry_init
 * ROM: 0x80396FA0  fe_players_choose
 * ROM: 0x803949CC  fe_players_leave
 * ROM: 0x80397FFC  fe_players_setup
 * ROM: 0x8039842C  fe_players_screen
 * ROM: 0x803968C0  fe_players_name_entry
 * ROM: 0x80395E8C  fe_players_car_select
 * ROM: 0x80395E24  fe_players_car_taken
 * ROM: 0x80396F44  fe_players_other_in_name
 * ROM: 0x80396EE8  fe_players_other_in_car
 */
#include <string.h>
#include "native/types.h"
#include "native/array_bounds.h"

/* the callees (native, typed) */
s8 pp_pak_enabled_get(s32 port);
s8 pp_pak_state_byte5_get(s32 port);
s8 pp_pak_state_byte6_get(s32 port);
u32 pp_pak_free_pages(s32 port);
s32 pp_pak_bytes_to_pages(s32 bytes);
s32 pp_pak_free_notes_count(s32 port);
s8 pp_pak_present_get(s32 port);
void pp_player_mode_set(s32 player, s32 value);
void pp_player_record_activate(u32 player, s32 force);
void pp_menu_input_sound_play(s32 input);
void menu_input_sound_updown(s32 input);
void menu_input_sound_leftright(s32 input);
s32 pp_profile_load(ProfileRef *h);
void pp_profile_options_sync(ProfileRef *handle);
void pp_profile_load_or_init(ProfileRef *h);
void pp_pak_file_active_set(PakNoteHandle *handle, s32 active);
void pp_pak_note_image_release(ProfileRef *ref);
s32 pp_sign_extend_call(s32 id, Xform *object, s32 index, u32 flags);   /* math/sign_extend_call.c: scene_node_create with the index sign-extended */
s32 pp_res_record_find_by_name(const u8 *name, s8 first, s8 last, s8 complain);
void *pp_MBOX_FindTexture_Err(const char *name, s16 *out, s8 lo, s8 hi, s32 err);
void pp_scene_node_tex_set(s16 node_index, NlTexture *tex, s32 word);
void scene_node_color_set(s16 index, const u32 *color);
void scene_node_hide(s32 node, s32 mode, u32 views);
void scene_node_show(s32 node, s32 mode, u32 views);
void scene_node_free(s16 index, s32 free_children, s32 free_siblings);
void scene_node_release_one(s16 index);
void mat3_scale(const f32 (*src)[3], f32 (*dst)[3], f32 scale);
void mat3_tilt_x(f32 angle, f32 (*uv)[3]);
void mat3_turn_z(f32 angle, f32 (*uv)[3]);
void pp_view_records_reset_all(void);
void pp_view_frame_quads_create(void);
void view_frame_quads_free(void);
void pp_visual_objects_update(s32 action);
void ui_box_release(UiBox *box);
UiBox *pp_ui_box_create(s32 x1, s32 y1, s32 x2, s32 y2, s32 style, s32 anim, s32 anim_id, s32 own);
Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDesc *mblit, s16 nblits);   /* BlitDesc is the layout of the callee's MultiBlit */
void RemoveBlit(Blit *blit);
s32 pp_font_size_set(s32 sel);
s16 pp_text_line_height(void);
s32 split_views_setup_2p_full_width(s32 count);
void viewport_fullscreen_set(void);
void pp_scene_reset(void);
void controller_and_player_input_clear(void);
void pp_set_next_game_state(s32 state);
u8 *pp_text_strcpy(u8 *destination, const u8 *source);
u8 pp_FilterBadChars(u8 *name);
ProfileRef *profile_note_create(s32 port, const u8 *name);   /* frontend/fe10_ptpak.c: the profile node (or NULL) */
void fe_players_draw(u32 player);                 /* frontend/fe10_plydraw.c */
void fe_mainui_frame(void);                       /* frontend/fe10_mainui.c */
void unl_recompute(void);                         /* modes/unl_recompute.c: builds the owner views from players[].profile */

#define PLAYERS_MAX 4
#define ROWS 14                  /* rows a player's panel lists */
#define PANEL_ROWS 22            /* scene rows of a player's panel */
#define ROW_CARS_FIRST 3         /* rows 3 .. 10 list the cars of the pad */
#define ROW_CARS_END 11
#define ROW_NAME 11
#define ROW_CAR_CHOICE 12
#define ROW_OPTIONS 13
/* rows of a panel that hold the fixed texts */
#define ROW_TITLE 16
#define ROW_CURSOR 17
#define ROW_A 18
#define ROW_A_ALT 19
#define ROW_B 20
#define ROW_B_ALT 21
#define SUB_CHOOSE 0
#define SUB_CHOSEN 1
#define SUB_RELEASE 2
#define SUB_NAME 3
#define SUB_CAR 4
#define KEY_END (-1)
#define KEY_DEL (-2)
#define KEY_SPACE (-3)
#define NAME_MAX 12

/* the ROM's identity (the matrix of c_identity, original's 0x8011418C: every row starts from it; the ROM copies its 36 bytes) */
#define IDENTITY_M_BYTES (9 * sizeof(f32))

typedef f32 (*Mat3)[3];
static Mat3 mat_of(ResultsRow *row) { return (Mat3)row->mat; }
static void matrix_identity(ResultsRow *row) { memcpy(row->mat, c_identity[0].m, IDENTITY_M_BYTES); }
/* the row's transform: its matrix and the position that follows it (+12 .. +60 of the record) are one Xform, the owner the row's scene node follows */
static Xform *row_xform(ResultsRow *row) { return (Xform *)(void *)row->mat; }

/* ---- the profile list ---- */
static ProfileRef *profile_next(const ProfileRef *n) { return n->slot->link; }
static ProfileRef *profile_prev(const ProfileRef *n) { return n->slot->left; }
static ProfileRef *profile_step(const ProfileRef *n, int back) { return back ? profile_prev(n) : profile_next(n); }
/* the pad of a profile: the port of its pak note */
static u8 profile_pad(const ProfileRef *n) { return n->slot->note->note->port; }
static ProfileRef *list_first(void) { return ghost_refs_a.first; }
static ProfileRef *list_last(void) { return ghost_refs_a.last; }
static ProfileRef *default_profile(s32 p) { return &ARRAY_AT(default_car, p); }
static ProfileRef *car_of(s32 p) { return ARRAY_AT(players, p).profile; }
static void car_set(s32 p, ProfileRef *car) { ARRAY_AT(players, p).profile = car; }

/* row-flag tables: the 14 flags of player p */
static s8 *avail_of(s32 p) { return &ARRAY_AT(players_row_enabled, p * ROWS); }
static s8 *shown_of(s32 p) { return &ARRAY_AT(rows_enabled, p * ROWS); }

/* the string-table column of every text lookup: (s8)(language byte - 1) */
static s8 last_bank(void) { return (s8)(lang.language - 1); }

/* every human player's pad, every player's modes */
static void player_modes(s32 i, s32 on)
{
    if (!(i < 2)) pp_player_mode_set(i, on);
}

/* the unlock recompute of the players' profile chains (unl_recompute builds their views) */
static void unlocks_recompute(void)
{
    unl_recompute();
}

void fe_players_row_flags(s32 p);
void fe_players_set_substate(s32 p, s32 k);
void fe_players_pad_status(void);
void fe_players_entry_init(s32 p);
s32 fe_players_car_taken(const ProfileRef *obj, s32 p);
s32 fe_players_other_in_name(s32 p);
s32 fe_players_other_in_car(s32 p);
void fe_players_choose(s32 p);
void fe_players_leave(void);
void fe_players_setup(void);
void fe_players_name_entry(s32 p);
void fe_players_car_select(s32 p);
void fe_mainui_close(void);   /* frontend/fe10_mainui.c: the boards and their sound closed */

/* ROM: 0x80394834 (per-pad status, every frame): for pad k = 0..3 the pad status: -4 no pad, -1 no pak (pak_enabled_get),
 * -2 / -3 pak error; else the number of listed profiles whose pad is k (coming from an error status, every player on
 * pad k gets its snap flag). The pad's "busy" word: 0 without a pad / with an error, else 1 when the pak has less room
 * than a note takes (0x810 bytes) or no free note. */
void fe_players_pad_status(void)
{
    s32 k;

    for (k = 0; k != PLAYERS_MAX; k++) {
        ProfileRef *node;
        u32 a, b;

        pad_busy[k] = 0;
        if (pads[k].connected == 0) { pad_status[k] = -4; continue; }
        if (pp_pak_enabled_get(k) == 0) { pad_status[k] = -1; continue; }
        if (pp_pak_state_byte5_get(k) != 0) { pad_status[k] = -2; continue; }
        if (pp_pak_state_byte6_get(k) != 0) { pad_status[k] = -3; continue; }
        if (pad_status[k] < 0) {
            s32 i;

            for (i = 0; i < num_humans; i++)
                if (k == ARRAY_AT(player_pad, i)) ARRAY_AT(panel_snap, i) = 1;
        }
        pad_status[k] = 0;
        for (node = list_first(); node != NULL; node = profile_next(node))
            if (k == profile_pad(node)) pad_status[k] = pad_status[k] + 1;
        a = pp_pak_free_pages(k);
        b = (u32)pp_pak_bytes_to_pages(0x810);
        if (a < b) { pad_busy[k] = 1; continue; }
        pad_busy[k] = pp_pak_free_notes_count(k) == 0;
    }
}

/* ROM: 0x80394564 (p = player, -1 = every player): the row flags of player p. Pad q = player_pad[p]; its status low byte ->
 * pad_profiles[p] (s). players_row_enabled A: 1, 1, 0, eight "row j < s", s >= 0 && pad not busy, s > 0, 0; sub-state 4 clears
 * A[0], A[1], A[11], A[12]. rows_enabled B: A[0], sub-state 4 ? 1 : A[1] != 0, s < 1 || (busy && sub-state != 4),
 * A[3..13]. rows_visible[p] = the number of nonzero B bytes. */
void fe_players_row_flags(s32 p)
{
    s32 lo = p, hi = p;
    s32 i;

    if (p == -1) { hi = num_humans - 1; lo = 0; }
    if (hi < lo) return;
    for (i = lo; i <= hi; i++) {
        s8 *a = avail_of(i);
        s8 *b = shown_of(i);
        s32 q = ARRAY_AT(player_pad, i);
        u32 sub = ARRAY_AT(player_substate, i);
        s32 s, j;
        u32 v;
        int four;

        a[0] = 1;
        ARRAY_AT(pad_profiles, i) = (s8)ARRAY_AT(pad_status, q);
        a[1] = 1;
        a[2] = 0;
        s = ARRAY_AT(pad_profiles, i);
        for (j = 0; j < 8; j++) a[3 + j] = j < s;
        v = s >= 0;
        if (v) v = ARRAY_AT(pad_busy, q) == 0;
        a[0xB] = (s8)v;
        a[0xC] = 0 < s;
        a[0xD] = 0;
        four = sub == SUB_CAR;
        if (four) { a[0] = 0; a[1] = 0; a[0xB] = 0; a[0xC] = 0; }
        b[0] = a[0];
        b[1] = four ? 1 : a[1] != 0;
        v = s < 1;
        if (!v) {
            v = ARRAY_AT(pad_busy, q) != 0;
            if (v) v = sub != SUB_CAR;
        }
        b[2] = (s8)v;
        for (j = 3; j < ROWS; j++) b[j] = a[j];
        ARRAY_AT(rows_visible, i) = 0;
        for (j = 0; j < ROWS; j++)
            if (b[j] != 0) ARRAY_AT(rows_visible, i) = (s8)(ARRAY_AT(rows_visible, i) + 1);
    }
}

/* ROM: 0x80394B00 (player p, new sub-state k): k 0: the player's profile is looked up in the list and cleared; not listed (or
 * without a note): the selection = the default profile, the pad = the player's port (unless the sub-state is 3 / 4),
 * cursor rows 3..10 -> 0; listed: selection = the profile, pad = its pad, cursor rows 3..10 -> 3 + the number of earlier
 * listed profiles on the same pad (at most 10); the "confirmed" byte = 0. k 3: the name buffer, key and length cleared,
 * profile 0. k 4: car row 1, name pending / answer / dialog 0, profile 0. Then sub-state = k, snap flag 1, the row flags. */
/* NEW (online, boot_online.c front_end_start_is_a): the row player p's cursor is on while it chooses (sub-state 0), else -1 */
s32 fe_players_choosing_row(s32 p)
{
    return ARRAY_AT(player_substate, p) == SUB_CHOOSE ? ARRAY_AT(cursor_row, p) : -1;
}

void fe_players_set_substate(s32 p, s32 k)
{
    if (k == 0) {
        ProfileRef *head = list_first(), *o = head;
        s32 r;

        ARRAY_AT(players_profile, p).slot = NULL;
        if (head != NULL) {
            ProfileRef *car = car_of(p);

            while (o != car) {
                o = profile_next(o);
                if (o == NULL) break;
            }
        }
        car_set(p, NULL);
        if (o == NULL || o->slot->note == NULL) {
            u32 st = ARRAY_AT(player_substate, p);

            ARRAY_AT(players_profile, p).slot = default_profile(p);
            if (st != SUB_NAME && st != SUB_CAR) ARRAY_AT(player_pad, p) = (s8)ARRAY_AT(players, p).port;
            r = ARRAY_AT(cursor_row, p);
            if (r >= ROW_CARS_FIRST && r < ROW_CARS_END) ARRAY_AT(cursor_row, p) = 0;
        } else {
            ProfileRef *v;

            ARRAY_AT(players_profile, p).slot = o;
            ARRAY_AT(player_pad, p) = (s8)profile_pad(o);
            r = ARRAY_AT(cursor_row, p);
            if (r >= ROW_CARS_FIRST && r < ROW_CARS_END) {
                ARRAY_AT(cursor_row, p) = ROW_CARS_FIRST;
                for (v = head; v != NULL && v != o; v = profile_next(v))
                    if (profile_pad(v) == profile_pad(o)) {
                        r = ARRAY_AT(cursor_row, p);
                        if (r < 10) ARRAY_AT(cursor_row, p) = r + 1;
                    }
            }
        }
        ARRAY_AT(confirmed, p) = 0;
    } else if (k == SUB_NAME) {
        memset(&ARRAY_AT(players_name_text, p * 13), 0, 13);
        ARRAY_AT(name_key, p) = 0;
        ARRAY_AT(name_length, p) = 0;
        car_set(p, NULL);
    } else if (k == SUB_CAR) {
        ARRAY_AT(car_row, p) = 1;
        ARRAY_AT(name_pending, p) = 0;
        ARRAY_AT(name_answer, p) = 0;
        ARRAY_AT(dialog_open, p) = 0;
        car_set(p, NULL);
    }
    ARRAY_AT(player_substate, p) = (u32)k;
    ARRAY_AT(panel_snap, p) = 1;
    fe_players_row_flags(p);
}

/* binds the texture named `name` (looked up in the loaded banks) to the scene object of `row` */
static void bind_text(const ResultsRow *row, const u8 *name)
{
    s16 id;
    void *entry = pp_MBOX_FindTexture_Err((const char *)name, &id, 0, last_bank(), 1);

    pp_scene_node_tex_set((s16)row->handle, (NlTexture *)entry, -1);
}

/* ROM: 0x80397AD8 (player p's 3D entry): the 22 rows of p's panel whose handle is -1 get an identity matrix, their string
 * object (the texture named row_names[kind], then its scene object, with flag 0x42000 for kinds 0 1 2 7 8 9 else 0), the
 * style word, hidden and shown on layer 1 << p. Then the fixed parts: the texts of players_names bound to rows 16, 17, 18,
 * 20, matrices tilted by players_consts.tilt (a turn on row 19, scale 0.5 on rows 18 and 20) and the positions (row 16: 0,
 * 105 or 115, 200; rows 18..21: the x of the constants, y y_one for one player else y_many, z 100); the update flags of
 * p = 1; the view records reset. */
void fe_players_entry_init(s32 p)
{
    u32 style = players_style;
    PlayersPanel *panel;
    s32 r;
    f32 y;
    const f32 z = 100.0f;

    p = (s8)p;
    panel = &ARRAY_AT(players_panels, p);
    for (r = 0; r != PANEL_ROWS; r++) {
        ResultsRow *row = &panel->rows[r];
        u32 lay, id, fl;
        s32 str, h;

        if (row->handle != -1) continue;
        lay = 1u << (p & 31);
        matrix_identity(row);
        str = pp_res_record_find_by_name(ARRAY_AT(row_names, row->kind), 0, last_bank(), 1);
        id = (u32)row->kind;
        fl = id == 0 || id == 1 || id == 2 || id == 7 || id == 8 || id == 9 ? 0x42000u : 0u;
        h = pp_sign_extend_call(str, row_xform(row), -1, fl);
        row->handle = h;
        scene_node_color_set((s16)h, &style);
        scene_node_hide(row->handle, 1, 0xF);
        scene_node_show(row->handle, 0, lay);
    }
    y = num_humans < 2 ? players_consts.y_one : players_consts.y_many;
    {
        ResultsRow *title = &panel->rows[ROW_TITLE];
        ResultsRow *cursor = &panel->rows[ROW_CURSOR];
        ResultsRow *a = &panel->rows[ROW_A];
        ResultsRow *a_alt = &panel->rows[ROW_A_ALT];
        ResultsRow *b = &panel->rows[ROW_B];
        ResultsRow *b_alt = &panel->rows[ROW_B_ALT];
        const f32 ang = players_consts.tilt;

        bind_text(title, &players_text[0x38]);
        matrix_identity(title);
        mat3_tilt_x(ang, mat_of(title));
        title->pos[0] = 0.0f;
        title->pos[1] = num_humans < 2 ? 115.0f : 105.0f;
        title->pos[2] = 200.0f;
        bind_text(cursor, players_names.cursor);
        bind_text(a, players_names.a_text);
        matrix_identity(a);
        mat3_tilt_x(ang, mat_of(a));
        a->pos[0] = players_consts.a_x;
        a->pos[1] = y;
        a->pos[2] = z;
        mat3_scale(mat_of(a), mat_of(a), 0.5f);
        matrix_identity(a_alt);
        mat3_tilt_x(ang, mat_of(a_alt));
        mat3_turn_z(players_consts.turn, mat_of(a_alt));
        a_alt->pos[0] = players_consts.b_x;
        a_alt->pos[1] = y;
        a_alt->pos[2] = z;
        bind_text(b, players_names.b_text);
        matrix_identity(b);
        mat3_tilt_x(ang, mat_of(b));
        b->pos[0] = players_consts.c_x;
        b->pos[1] = y;
        b->pos[2] = z;
        mat3_scale(mat_of(b), mat_of(b), 0.5f);
        matrix_identity(b_alt);
        mat3_tilt_x(ang, mat_of(b_alt));
        b_alt->pos[0] = players_consts.d_x;
        b_alt->pos[1] = y;
        b_alt->pos[2] = z;
    }
    ARRAY_AT(panel_built, p) = 1;
    ARRAY_AT(panel_snap, p) = 1;
    pp_view_records_reset_all();
}

/* ROM: 0x80395E24 (profile, player p): 1 when the profile is set and another player's profile is it */
s32 fe_players_car_taken(const ProfileRef *obj, s32 p)
{
    s32 v = 0, q;

    if (obj == NULL) return 0;
    for (q = 0; q < num_humans; q = (s8)(q + 1))
        if (q != p && obj == car_of(q)) v = 1;
    return v;
}

/* ROM: 0x80396F44 / 0x80396EE8 (player p): 1 when another player is in sub-state 3 / 4 */
static s32 other_in(s32 p, u32 st)
{
    s32 v = 0, q;

    for (q = 0; q < num_humans; q = (s8)(q + 1))
        if (q != p && ARRAY_AT(player_substate, q) == st) v = 1;
    return v;
}
s32 fe_players_other_in_name(s32 p) { return other_in(p, SUB_NAME); }
s32 fe_players_other_in_car(s32 p) { return other_in(p, SUB_CAR); }

/* the profile-list walks of the cursor: from the selection *sel along the links (back: previous, else next) to the next
 * profile whose pad is `pad`; the selection follows every step (NULL at the end). Returns the profile or NULL. */
static ProfileRef *walk_from(ProfileRef **sel, int back, s32 pad)
{
    ProfileRef *v1 = *sel;

    if (v1 == NULL) return NULL;
    for (;;) {
        ProfileRef *m = profile_step(v1, back);

        *sel = m;
        if (m == NULL) return NULL;
        v1 = m;
        if ((s32)profile_pad(m) == pad) return m;
    }
}

/* from the list end `v` along the links */
static void walk_list(ProfileRef **sel, ProfileRef *v, int back, s32 pad)
{
    *sel = v;
    if (v == NULL) return;
    if ((s32)profile_pad(v) == pad) return;
    for (;;) {
        ProfileRef *m = profile_step(v, back);

        *sel = m;
        if (m == NULL) return;
        v = m;
        if ((s32)profile_pad(m) == pad) return;
    }
}

/* the cursor row may stay: its profile not taken by another player, row 11 only while nobody else is in sub-state 3, row
 * 12 while nobody is in 4 */
static int row_accept(s32 p)
{
    if (fe_players_car_taken(ARRAY_AT(players_profile, p).slot, p) == 1) return 0;
    if (ARRAY_AT(cursor_row, p) == ROW_NAME && fe_players_other_in_name(p) == 1) return 0;
    if (ARRAY_AT(cursor_row, p) != ROW_CAR_CHOICE) return 1;
    return fe_players_other_in_car(p) != 1;
}

/* one cursor step (dir -1 up, +1 down): rows 0..13 wrap; a car row (3..10) takes the next profile of the player's pad
 * along the list (from the selection, else from the list end), others clear the selection; returns the row's available
 * flag */
static s32 cursor_step(s32 p, s32 dir)
{
    ProfileRef **sel = &ARRAY_AT(players_profile, p).slot;
    s8 *avail = avail_of(p);
    s32 pad = ARRAY_AT(player_pad, p);
    s32 r = ARRAY_AT(cursor_row, p) + dir;

    ARRAY_AT(cursor_row, p) = r;
    if (dir < 0 && r < 0) { r = 13; ARRAY_AT(cursor_row, p) = 13; }
    if (dir > 0 && r >= ROWS) { ARRAY_AT(cursor_row, p) = 0; r = 0; }
    if (r >= ROW_CARS_FIRST && r < ROW_CARS_END) {
        s32 a1 = avail[r];

        if (a1 == 0) { *sel = NULL; return avail[r]; }
        if (dir < 0) { if (walk_from(sel, 1, pad) == NULL) walk_list(sel, list_last(), 1, pad); }
        else         { if (walk_from(sel, 0, pad) == NULL) walk_list(sel, list_first(), 0, pad); }
        return a1;
    }
    *sel = NULL;
    return avail[r];
}

/* ROM: 0x80396FA0 (sub-state 0: the player chooses a car / an option). Rows: 0 default car, 1 pad, 2 -, 3..10 the profiles of
 * the player's pad (the selection walks the profile list), 11 / 12 / 13 the three options. A row that is disabled or no
 * longer acceptable moves the cursor up first (the "confirmed" byte cleared each step). Input edge: bit 0 (A) takes the
 * row's profile (else the default one) -> sub-state 1; bit 1: a car row / row 0 with the confirmed byte 1 loads the
 * profile (profile_load, locked, pak file active) -> sub-state 2, else 1; rows 11 / 12 / 13 -> sub-states 3 / 4 (car row
 * 0) / 6; bit 2 -> back (confirm request 2). Repeat: 0x2000 / 0x1000 on rows 0 / 3..10 toggle the confirmed byte, on row
 * 1 step the pad (0..3, wrapping) with the row flags redone; 0x400 / 0x800 move the cursor (rows 3 / 10 first step through
 * the profiles). */
void fe_players_choose(s32 p)
{
    ProfileRef **sel = &ARRAY_AT(players_profile, p).slot;
    s8 *avail = avail_of(p);
    PlayerRec *pl = &ARRAY_AT(players, p);
    int search = avail[ARRAY_AT(cursor_row, p)] == 0 || !row_accept(p);
    u32 in;
    u32 ev;

    while (search) {
        ARRAY_AT(confirmed, p) = 0;
        if (cursor_step(p, -1) == 0) continue;
        search = !row_accept(p);
    }
    in = pl->edge;
    if (in & 1) {
        s32 r;

        pp_menu_input_sound_play((s32)in);
        r = ARRAY_AT(cursor_row, p);
        car_set(p, r >= ROW_CARS_FIRST && r < ROW_CARS_END ? *sel : default_profile(p));
        fe_players_row_flags(-1);
        fe_players_set_substate(p, SUB_CHOSEN);
    } else if (in & 2) {
        s32 r;

        pp_menu_input_sound_play((s32)in);
        r = ARRAY_AT(cursor_row, p);
        if (r >= ROW_CARS_FIRST && r < ROW_CARS_END) {
            car_set(p, *sel);
            fe_players_row_flags(-1);
            if (ARRAY_AT(confirmed, p) != 1) fe_players_set_substate(p, SUB_CHOSEN);
            else if (pp_profile_load(car_of(p)) != 0) {
                ARRAY_AT(player_board_active, p) = 1;
                pp_pak_file_active_set(car_of(p)->slot->note, 1);
                fe_players_set_substate(p, SUB_RELEASE);
            }
        } else if ((u32)r < ROWS) {
            switch (r) {
            case 0:
                car_set(p, default_profile(p));
                fe_players_row_flags(-1);
                if (ARRAY_AT(confirmed, p) != 1) fe_players_set_substate(p, SUB_CHOSEN);
                else {
                    ARRAY_AT(player_board_active, p) = 1;
                    pp_pak_file_active_set(car_of(p)->slot->note, 1);
                    fe_players_set_substate(p, SUB_RELEASE);
                }
                break;
            case ROW_NAME: fe_players_set_substate(p, SUB_NAME); break;
            case ROW_CAR_CHOICE: ARRAY_AT(car_row, p) = 0; fe_players_set_substate(p, SUB_CAR); break;
            case ROW_OPTIONS: fe_players_set_substate(p, 6); break;
            default: break;
            }
        }
    } else if (in & 4) {
        pp_menu_input_sound_play((s32)in);
        players_confirm = 2;
    }
    ev = pl->repeat;
    if (ev & 0x3000) {
        s32 r = ARRAY_AT(cursor_row, p);

        if (r == 0 || (r >= ROW_CARS_FIRST && r < ROW_CARS_END)) {
            ARRAY_AT(confirmed, p) = ARRAY_AT(confirmed, p) == 0;
        } else {
            if (r != 1) return;
            if (ev & 0x2000) {
                ARRAY_AT(player_pad, p) = (s8)(ARRAY_AT(player_pad, p) + 1);
                if (ARRAY_AT(player_pad, p) >= 4) ARRAY_AT(player_pad, p) = 0;
            } else {
                ARRAY_AT(player_pad, p) = (s8)(ARRAY_AT(player_pad, p) - 1);
                if (ARRAY_AT(player_pad, p) < 0) ARRAY_AT(player_pad, p) = 3;
            }
            fe_players_row_flags(p);
            ARRAY_AT(panel_snap, p) = 1;
        }
        menu_input_sound_leftright((s32)pl->edge);
        return;
    }
    if (ev & 0x400) {
        menu_input_sound_updown((s32)pl->edge);
        ARRAY_AT(confirmed, p) = 0;
        for (;;) {
            if (ARRAY_AT(cursor_row, p) == 3 && avail[3] != 0 && walk_from(sel, 1, ARRAY_AT(player_pad, p)) != NULL) return;
            if (cursor_step(p, -1) == 0) continue;
            if (row_accept(p)) return;
        }
    }
    if (ev & 0x800) {
        menu_input_sound_updown((s32)pl->edge);
        ARRAY_AT(confirmed, p) = 0;
        for (;;) {
            if (ARRAY_AT(cursor_row, p) == 10 && avail[10] != 0 && walk_from(sel, 0, ARRAY_AT(player_pad, p)) != NULL) return;
            if (cursor_step(p, 1) == 0) continue;
            if (row_accept(p)) return;
        }
    }
}

/* ROM: 0x803949CC (leaving the players screen): per player the 22 rows of its panel release their scene object
 * (scene_node_release_one ((s16) h), then -1), the panel is not built, the profile box is released (then 0); the board
 * and slots are released (fe_mainui_close); the screen's sound is stopped; the frame quads freed; the field of view 90.0,
 * layout count 1; fullscreen viewport, scene reset; not set up. */
void fe_players_leave(void)
{
    s32 i, r;

    for (i = 0; i < num_humans; i++) {
        s32 p = (s8)i;
        PlayersPanel *panel = &ARRAY_AT(players_panels, p);
        UiBox *box;

        for (r = 0; r != PANEL_ROWS; r++) {
            ResultsRow *row = &panel->rows[r];

            if (row->handle == -1) continue;
            scene_node_release_one((s16)row->handle);
            row->handle = -1;
        }
        ARRAY_AT(panel_built, p) = 0;
        box = ARRAY_AT(players_boxes, i).box;
        if (box != NULL) {
            ui_box_release(box);
            ARRAY_AT(players_boxes, i).box = NULL;
        }
    }
    fe_mainui_close();
    if (players_sound != NULL) {
        RemoveBlit(players_sound);
        players_sound = NULL;
    }
    view_frame_quads_free();
    fov_and_search_clock.fov = 90.0f;
    nplayers = 1;
    viewport_fullscreen_set();
    pp_scene_reset();
    players_setup = 0;
}

/* ROM: 0x80397FFC (players screen set-up, while players_setup == 0): every player's profile deactivated (pak file active 0);
 * the pad status; per player: team slot = i, port = i, cursor row 3, its entry (fe_players_set_substate (i, 0)), the rows that
 * fit: (players_row_layouts[(n - 1) * 4].height for n players - line height in font 0xB (n >= 2) / 0xD) / line height in font 0xC / 0xA -> rows_fit,
 * then fe_players_entry_init (i); the row flags; the list layout for n players (nplayers = n, 3 counts as 4: unit 1, scale 1
 * for one player, players_consts.pitch_2 / pitch_n else, pitch 40, x 0, top 100 / 69, bottom -120, depth 300, distance
 * 225); the split views; the frame quads; a profile box per player (ui_box_create (-20, 0, -10, 10, 0xC0, 0, 0, 0)); the
 * screen's sound; confirm request 0; input cleared; set up. */
void fe_players_setup(void)
{
    s32 i;
    s16 c;

    for (i = 0; i < num_humans; i++) {
        ProfileRef *obj = car_of(i);

        if (obj != NULL) pp_pak_file_active_set(obj->slot->note, 0);
    }
    fe_players_pad_status();
    for (i = 0; i < num_humans; i++) {
        s32 n, h, lh;

        ARRAY_AT(team_table, i) = (s8)i;
        ARRAY_AT(players, i).port = (u8)i;
        ARRAY_AT(cursor_row, i) = 3;
        fe_players_set_substate(i, 0);
        n = num_humans;
        h = ARRAY_AT(players_row_layouts, (n - 1) * 4).height;
        pp_font_size_set(n < 2 ? 0xD : 0xB);
        h -= pp_text_line_height();
        pp_font_size_set(num_humans < 2 ? 0xA : 0xC);
        lh = pp_text_line_height();
        rows_fit = (u8)pp_div_s32(h, lh);
        fe_players_entry_init(i);
    }
    fe_players_row_flags(-1);
    nplayers = num_humans;
    c = nplayers;
    if (c == 3) { nplayers = 4; c = nplayers; }
    players_layout.unit = 1.0f;
    if (c == 1) {
        players_layout.scale = 1.0f;
        players_layout.pitch = 40.0f;
        players_layout.x0 = 0.0f;
        players_layout.top = 100.0f;
    } else {
        players_layout.scale = c == 2 ? players_consts.pitch_2 : players_consts.pitch_n;
        players_layout.pitch = 40.0f;
        players_layout.x0 = 0.0f;
        players_layout.top = 69.0f;
    }
    players_layout.bottom = -120.0f;
    players_layout.depth = 300.0f;
    players_layout.dist = 225.0f;
    split_views_setup_2p_full_width((s32)c);
    pp_view_frame_quads_create();
    for (i = 0; i < num_humans; i++)
        ARRAY_AT(players_boxes, i).box = pp_ui_box_create(-20, 0, -10, 10, 0xC0, 0, 0, 0);
    players_sound = pp_NewMultiBlit(0, 0, &players_blit, 1);
    players_confirm = 0;
    controller_and_player_input_clear();
    players_setup = 1;
}

/* ROM: 0x8039842C (players screen, front-end state 0x20). Entry check while the "entered" flag != 1: if the state was entered
 * from itself the flag is set; else every player's profile must be its default one or in the profile list (else: flag
 * set, run the screen); when all are, the players go straight on (player_mode_set (i, 1) for i >= 2,
 * player_record_activate (i, 1); the rest of the 4 slots off), then the unlock recompute and state 0x40 (SELECT MODE). The
 * screen: set up once; per player the sub-state handler (0: input; 1: profile check / refresh; 2: release the car (unless
 * locked); 3: name entry; 4: car choice; 5 / 6: refresh on input & 7), then its draw; the board frame; all players in
 * sub-state 1 -> confirm request 1. Link flag: leave to state 4. Confirm 1: release the profiles not owned by a player
 * (pak_note_image_release), activate each player's car (profile_load, options sync, pak file active, modes); all active ->
 * SELECT MODE (0x40), else every player back to sub-state 3. Confirm 2: back to the main menu (0x10), cars dropped. Then
 * the pad status and the row flags. */
void fe_players_screen(void)
{
    s32 n, i;

    if (gstate_latch != 1) {
        u32 e = gstate_latch;
        int run = 0;

        if (gstate == e) {
            gstate_latch = 1;
            run = 1;
        } else {
            i = 0;
            if (num_humans > 0) {
                do {
                    ProfileRef *obj = car_of(i);

                    if (default_profile(i) != obj) {
                        ProfileRef *v = list_first();

                        if (v != NULL)
                            while (v != obj) {
                                v = profile_next(v);
                                if (v == NULL) break;
                            }
                        if (v == NULL) {
                            gstate_latch = 1;
                            run = 1;
                            break;
                        }
                    }
                    player_modes(i, 1);
                    pp_player_record_activate((u32)i, 1);
                    i++;
                } while (i < num_humans);
            }
            if (!run) {
                for (; i < PLAYERS_MAX; i++) player_modes(i, 0);
                unlocks_recompute();
                pp_set_next_game_state(0x40);
                return;
            }
        }
    }
    if (players_setup == 0) fe_players_setup();
    n = num_humans;
    if (n > 0) {
        for (i = 0; i < num_humans; i++) {
            PlayerRec *pl = &ARRAY_AT(players, i);

            switch (ARRAY_AT(player_substate, i)) {
            case SUB_CHOOSE:
                fe_players_choose(i);
                break;
            case SUB_CHOSEN: {
                ProfileRef *obj = car_of(i);
                int refresh;

                if (obj == NULL) refresh = 1;
                else {
                    PakNoteHandle *v1 = obj->slot->note;

                    if (v1 != NULL && pp_pak_present_get(v1->note->port) != 0)
                        refresh = 1;
                    else
                        refresh = (pl->edge & 4) != 0;
                }
                if (refresh) {
                    u32 a0 = pl->edge;

                    if (a0 & 4) pp_menu_input_sound_play((s32)a0);
                    fe_players_row_flags(-1);
                    fe_players_set_substate(i, 0);
                }
                break;
            }
            case SUB_RELEASE:
                if (ARRAY_AT(player_board_active, i) != 0) break;
                pp_visual_objects_update(1);
                pp_pak_file_active_set(car_of(i)->slot->note, 0);
                pp_pak_note_image_release(car_of(i));
                fe_players_row_flags(-1);
                fe_players_set_substate(i, 0);
                fe_players_draw((u32)i);
                break;
            case SUB_NAME:
                fe_players_name_entry(i);
                break;
            case SUB_CAR:
                fe_players_car_select(i);
                break;
            case 5:
            case 6: {
                u32 a0 = pl->edge;

                if (a0 & 7) {
                    pp_menu_input_sound_play((s32)a0);
                    fe_players_set_substate(i, 0);
                }
                break;
            }
            default:
                break;
            }
            fe_players_draw((u32)i);
        }
    }
    fe_mainui_frame();
    n = num_humans;
    {
        s32 all = 1;

        for (i = 0; i < n; i++)
            if (ARRAY_AT(player_substate, i) != SUB_CHOSEN) all = 0;
        if (all == 1) players_confirm = 1;
    }
    if (abort_flag != 0) {
        fe_players_leave();
        pp_set_next_game_state(4);
    } else if (players_confirm != 0) {
        u32 req = players_confirm;

        if (req == 1) {
            ProfileRef *o;
            s32 k;

            /* release every listed profile no player owns */
            for (o = list_first(); o != NULL; o = profile_next(o)) {
                for (k = 0; k < n; k++)
                    if (o == car_of(k)) break;
                if (!(k < n)) {
                    pp_pak_note_image_release(o);
                    n = num_humans;
                }
            }
            k = 0;
            if (n > 0) {
                do {
                    if (pp_profile_load(car_of(k)) == 0) {
                        n = num_humans;
                        break;
                    }
                    pp_profile_options_sync(car_of(k));
                    pp_pak_file_active_set(car_of(k)->slot->note, 1);
                    player_modes(k, 1);
                    pp_player_record_activate((u32)k, 1);
                    n = num_humans;
                    k++;
                } while (k < n);
            }
            if (k < n) {
                /* a car could not be activated: every player's cursor row = 3 */
                for (i = 0; i < num_humans; i++) {
                    ARRAY_AT(cursor_row, i) = 3;
                    fe_players_set_substate(i, 0);
                }
            } else {
                for (; k < PLAYERS_MAX; k++) player_modes(k, 0);
                unlocks_recompute();
                fe_players_leave();
                pp_set_next_game_state(0x40);
            }
        } else if (req == 2) {
            fe_players_leave();
            pp_set_next_game_state(0x10);
            n = num_humans;
            for (i = 0; i < n; i++) car_set(i, NULL);
        }
        players_confirm = 0;
    }
    fe_players_pad_status();
    fe_players_row_flags(-1);
}

/* a name character, the byte before the buffer (an empty name) reading as no space */
static u8 name_char(s32 p, s32 index) { return index >= 0 ? ARRAY_AT(players_name_text, p * 13 + index) : 0; }

/* ROM: 0x803968C0 (sub-state 3, the name entry). Pad c = player_pad[p]: status < 0 or the pad busy: back to the entry
 * (fe_players_set_substate (p, 0)), and the input below still runs. The cursor name_key[p] on a 6 x 9 key grid (0..53) or the keys
 * -1 (END), -2 (DEL), -3 (SPACE); the player's repeat word, first match only: 0x400 up (sound) -1 -> 52, -2 -> 49, -3 -> 46,
 * < 3 -> -3, < 6 -> -2, < 9 -> -1, else -9; 0x800 down -1 -> 7, -2 -> 4, -3 -> 1, < 45 -> +9, < 48 -> -3, < 51 -> -2, else -1;
 * 0x1000 left -1 -> -2, -2 -> -3, -3 -> -1, % 9 == 0 -> +8, else -1; 0x2000 right -1 -> -3, -2 -> -1, -3 -> -2, % 9 == 8 ->
 * -8, else +1. The edge word: & 3 (sound; & 1 first moves the cursor to END): DEL removes the last of the name_length[p]
 * characters of the name; END strips trailing spaces, filters the name, an empty name goes back to the entry, else
 * profile_note_create (pad, name) makes the player's profile: none -> pad status, row flags, the entry; else the player's
 * profile = it, row flags, cursor row 3, selection = it, every other player on the same pad with a cursor in rows 3..10
 * back to row 1 with no selection; then the same three calls. A key (fewer than 12 characters): SPACE (not at the start)
 * or the key's glyph appended, the name terminated; at 12 the cursor goes to END. Else & 4 (sound): DEL, or the entry when
 * the name is empty. */
void fe_players_name_entry(s32 p)
{
    PlayerRec *pl = &ARRAY_AT(players, p);
    s32 c = ARRAY_AT(player_pad, p);
    s16 *cur = &ARRAY_AT(name_key, p);
    s16 *len = &ARRAY_AT(name_length, p);
    u8 *name = &ARRAY_AT(players_name_text, p * 13);
    u32 e, b;
    s32 v, n;

    if (ARRAY_AT(pad_status, c) < 0 || ARRAY_AT(pad_busy, c) != 0) fe_players_set_substate(p, 0);
    e = pl->repeat;
    if (e & 0x400) {
        menu_input_sound_updown((s32)e);
        v = *cur;
        *cur = (s16)(v == KEY_END ? 0x34 : v == KEY_DEL ? 0x31 : v == KEY_SPACE ? 0x2E : v < 3 ? KEY_SPACE : v < 6 ? KEY_DEL : v < 9 ? KEY_END : v - 9);
    } else if (e & 0x800) {
        menu_input_sound_updown((s32)e);
        v = *cur;
        *cur = (s16)(v == KEY_END ? 7 : v == KEY_DEL ? 4 : v == KEY_SPACE ? 1 : v < 0x2D ? v + 9 : v < 0x30 ? KEY_SPACE : v < 0x33 ? KEY_DEL : KEY_END);
    } else if (e & 0x1000) {
        menu_input_sound_leftright((s32)e);
        v = *cur;
        *cur = (s16)(v == KEY_END ? KEY_DEL : v == KEY_DEL ? KEY_SPACE : v == KEY_SPACE ? KEY_END : v % 9 == 0 ? v + 8 : v - 1);
    } else if (e & 0x2000) {
        menu_input_sound_leftright((s32)e);
        v = *cur;
        *cur = (s16)(v == KEY_END ? KEY_SPACE : v == KEY_DEL ? KEY_END : v == KEY_SPACE ? KEY_DEL : v % 9 == 8 ? v - 8 : v + 1);
    }
    b = pl->edge;
    if (b & 3) {
        pp_menu_input_sound_play((s32)b);
        if (pl->edge & 1) *cur = KEY_END;
        v = *cur;
        if (v == KEY_DEL) {
            n = *len;
            if (n <= 0) return;
            *len = (s16)(n - 1);
            name[*len] = 0;
            return;
        }
        if (v == KEY_END) {
            n = *len;
            if (name_char(p, n - 1) == 0x20) {
                u32 t;

                do {
                    *len = (s16)(n - 1);
                    n = *len;
                    t = name_char(p, n - 1);
                    name[n] = 0;
                } while (t == 0x20);
            }
            pp_FilterBadChars(name);
            if (name[0] != 0) {
                ProfileRef *obj = profile_note_create((s32)ARRAY_AT(player_pad, p), name);

                if (obj != NULL) {
                    s32 q;

                    car_set(p, obj);
                    fe_players_row_flags(-1);
                    ARRAY_AT(cursor_row, p) = 3;
                    ARRAY_AT(players_profile, p).slot = obj;
                    for (q = 0; q < num_humans; q++) {
                        s32 sq;

                        if (q == p) continue;
                        if (ARRAY_AT(player_pad, q) != ARRAY_AT(player_pad, p)) continue;
                        sq = ARRAY_AT(cursor_row, q);
                        if (sq < 3 || !(sq < 0xB)) continue;
                        ARRAY_AT(cursor_row, q) = 1;
                        ARRAY_AT(players_profile, q).slot = NULL;
                    }
                }
                fe_players_pad_status();
                fe_players_row_flags(-1);
            }
            fe_players_set_substate(p, 0);
            return;
        }
        n = *len;
        if (!(n < NAME_MAX)) return;
        if (v == KEY_SPACE) {
            if (n <= 0) return;
            name[n] = 0x20;
        } else {
            name[n] = name_entry_charset.charset[v];
        }
        *len = (s16)(n + 1);
        n = *len;
        name[n] = 0;
        if (n == NAME_MAX) *cur = KEY_END;
        return;
    }
    if (b & 4) {
        pp_menu_input_sound_play((s32)b);
        n = *len;
        if (n > 0) {
            *len = (s16)(n - 1);
            name[*len] = 0;
            return;
        }
        fe_players_set_substate(p, 0);
    }
}

/* walk from profile t along the links: *sel = each visited one; stop at NULL or at one of pad `pad` (returned) */
static ProfileRef *car_walk(ProfileRef **sel, ProfileRef *t, int back, s32 pad)
{
    for (;;) {
        *sel = t;
        if (t == NULL) return NULL;
        if ((s32)profile_pad(t) == pad) return t;
        t = profile_step(t, back);
    }
}

/* one step of a row search (the row already moved): car rows take the pad's profile after / before the current one or the
 * list's first / last of the pad; others clear it; returns the row's available flag */
static s32 car_row_object(s32 p, int back)
{
    ProfileRef **sel = &ARRAY_AT(players_profile, p).slot;
    s8 *avail = avail_of(p);
    s32 pad = ARRAY_AT(player_pad, p);
    s32 r = ARRAY_AT(car_row, p);
    ProfileRef *v1;

    if (r < 3 || !(r < 0xB) || avail[r] == 0) {
        *sel = NULL;
        return avail[r];
    }
    v1 = *sel;
    if (v1 != NULL) v1 = car_walk(sel, profile_step(v1, back), back, pad);
    if (v1 == NULL) car_walk(sel, back ? list_last() : list_first(), back, pad);
    return avail[r];
}

/* the players other than p on p's pad with a cursor in rows 3..10 go back to row 1 with no selection */
static void pad_mates_reset(s32 p)
{
    s32 q;

    for (q = 0; q < num_humans; q++) {
        s32 sq;

        if (q == p) continue;
        if (ARRAY_AT(player_pad, q) != ARRAY_AT(player_pad, p)) continue;
        sq = ARRAY_AT(cursor_row, q);
        if (sq < 3 || !(sq < 0xB)) continue;
        ARRAY_AT(cursor_row, q) = 1;
        ARRAY_AT(players_profile, q).slot = NULL;
    }
}

/* ROM: 0x80395E8C (sub-state 4, the car choice of the player's pad). Pad c = player_pad[p] (status <= 0: back to the entry); row r
 * = car_row[p] (0..13; rows 3..10 are the pad's profiles, the others fixed entries), the enable bytes players_row_enabled, the
 * chosen profile players_profile[p], the snap flag panel_snap[p], name_pending / name_answer / dialog_open (a name
 * pending / its YES / NO answer, a dialog open) and the name copy players_dialog_text. The profiles are the list ghost_refs_a
 * (first / last).
 * Entry: when the row is disabled or its profile is taken by another player the row steps forward (wrapping at 14) to
 * the next enabled, free one; for car rows the profile is the pad's next one after the current (else the list's first of
 * the pad), other rows clear it; every step sets the snap flag; back at the starting row: the entry.
 * Buttons (the edge word): & 1 or & 4 (sound): dialog open -> closed and the entry; name pending -> cleared with its
 * answer; else the entry. & 2 (sound): dialog -> as above; name pending: answer YES -> profile_load_or_init (profile), and
 * when the profile is no longer in the list every other player of the pad with a cursor in rows 3..10 goes back to row 1
 * (no selection), the selection 0, the pad status, the row flags, row 0 and the dialog flag set; answer NO -> sound (4);
 * either way pending and answer cleared. No name pending on a car row: the profile's name copied to players_dialog_text, pending
 * set, answer NO. Repeat: 0x2000 / 0x1000 (not with the dialog open): pending -> the answer toggles (sound); on row 1 the
 * pad +1 / -1 (wrapping 0..3), the row flags, sound. 0x400 / 0x800 (neither flag): sound, then the row steps back / forward
 * to the next enabled free row: on row 3 (up) / 10 (down) the pad's previous / next profile is tried first (found: stay);
 * car rows take the pad's previous / next profile or the list's last / first one of the pad. */
void fe_players_car_select(s32 p)
{
    PlayerRec *pl = &ARRAY_AT(players, p);
    s8 *avail = avail_of(p);
    ProfileRef **sel = &ARRAY_AT(players_profile, p).slot;
    s8 *row = &ARRAY_AT(car_row, p);
    s8 *pad = &ARRAY_AT(player_pad, p);
    s32 r0 = *row;
    u32 b, e;

    if (!(ARRAY_AT(pad_status, *pad) > 0)) { fe_players_set_substate(p, 0); return; }
    if (avail[r0] == 0 || fe_players_car_taken(*sel, p) == 1) {
        for (;;) {
            s32 r, a1;

            *row = (s8)(*row + 1);
            if (!(*row < 0xE)) *row = 0;
            if (r0 == *row) { fe_players_set_substate(p, 0); return; }
            r = *row;
            if (r < 3 || !(r < 0xB) || avail[r] == 0) {
                a1 = avail[r];
                ARRAY_AT(panel_snap, p) = 1;
                *sel = NULL;
            } else {
                ProfileRef *v1;

                a1 = avail[r];
                v1 = *sel;
                if (v1 != NULL) v1 = car_walk(sel, profile_next(v1), 0, *pad);
                if (v1 == NULL) car_walk(sel, list_first(), 0, *pad);
                ARRAY_AT(panel_snap, p) = 1;
            }
            if (a1 == 0) continue;
            if (fe_players_car_taken(*sel, p) != 1) break;
        }
    }
    b = pl->edge;
    if (b & 1 || (!(b & 2) && (b & 4))) {
        pp_menu_input_sound_play((s32)b);
        if (ARRAY_AT(dialog_open, p) == 1) {
            ARRAY_AT(dialog_open, p) = 0;
            fe_players_set_substate(p, 0);
        } else if (ARRAY_AT(name_pending, p) == 1) {
            ARRAY_AT(name_pending, p) = 0;
            ARRAY_AT(name_answer, p) = 0;
        } else {
            fe_players_set_substate(p, 0);
        }
    } else if (b & 2) {
        if (ARRAY_AT(dialog_open, p) == 1) {
            pp_menu_input_sound_play((s32)b);
            ARRAY_AT(dialog_open, p) = 0;
            fe_players_set_substate(p, 0);
        } else if (ARRAY_AT(name_pending, p) == 1) {
            if (ARRAY_AT(name_answer, p) == 1) {
                ProfileRef *v;

                pp_menu_input_sound_play((s32)b);
                pp_profile_load_or_init(*sel);
                v = list_first();
                while (v != NULL && v != *sel) v = profile_next(v);
                if (v == NULL) {
                    pad_mates_reset(p);
                    *sel = NULL;
                    fe_players_pad_status();
                    fe_players_row_flags(-1);
                    *row = 0;
                    ARRAY_AT(dialog_open, p) = 1;
                }
            } else {
                pp_menu_input_sound_play(4);
            }
            ARRAY_AT(name_pending, p) = 0;
            ARRAY_AT(name_answer, p) = 0;
        } else {
            s32 r = *row;

            if (!(r < 3) && r < 0xB) {
                pp_menu_input_sound_play((s32)b);
                pp_text_strcpy(&ARRAY_AT(players_dialog_text, p * 13), (*sel)->slot->name);
                ARRAY_AT(name_pending, p) = 1;
                ARRAY_AT(name_answer, p) = 0;
            }
        }
    }
    e = pl->repeat;
    if (e & 0x3000) {
        if (ARRAY_AT(dialog_open, p) == 1) return;
        if (ARRAY_AT(name_pending, p) == 1) {
            menu_input_sound_leftright((s32)pl->edge);
            ARRAY_AT(name_answer, p) = ARRAY_AT(name_answer, p) == 0;
            return;
        }
        if (*row != 1) return;
        if (e & 0x2000) {
            *pad = (s8)(*pad + 1);
            if (!(*pad < 4)) *pad = 0;
        } else {
            *pad = (s8)(*pad - 1);
            if (*pad < 0) *pad = 3;
        }
        fe_players_row_flags(p);
        menu_input_sound_leftright((s32)pl->edge);
        return;
    }
    if (!(e & 0xC00)) return;
    if (ARRAY_AT(dialog_open, p) == 1 || ARRAY_AT(name_pending, p) == 1) return;
    menu_input_sound_updown((s32)pl->edge);
    {
        const int up = (e & 0x400) != 0;
        const s32 edge = up ? 3 : 0xA;

        for (;;) {
            s32 r = *row;

            if (r == edge && avail[r] != 0) {
                ProfileRef *v1 = *sel;

                if (v1 != NULL && car_walk(sel, profile_step(v1, up), up, *pad) != NULL) return;
            }
            if (up) {
                *row = (s8)(r - 1);
                if (*row < 0) *row = 0xD;
            } else {
                *row = (s8)(r + 1);
                if (!(*row < 0xE)) *row = 0;
            }
            if (car_row_object(p, up) == 0) continue;
            if (fe_players_car_taken(*sel, p) != 1) return;
        }
    }
}
