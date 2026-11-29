/*
 * fe10_ptcir — the CIRCUIT select screen.
 *
 * fe_cir_screen is the per-frame handler; fe_cir_setup, fe_cir_models, fe_cir_layout and fe_cir_build create the 12 model records (cir_models, 0x40 bytes each) and lay out the circuits; fe_cir_row_ok tells whether
 * a circuit is offered; fe_cir_code_input handles the cheat-code matcher for the screen; fe_cir_leave closes it; unl_circuit_progress opens the next circuit when a circuit is won; the fe_cir_*_text functions
 * format the screen's text lines. fe_cir_draw is the blit draw callback (also defined in fe10_ptcird.c).
 *
 * ROM: 0x8039A448 (140 bytes)  fe_cir_row_ok
 * ROM: 0x8039A4D4 (2864 bytes)  fe_cir_models
 * ROM: 0x8039B00C (276 bytes)  fe_cir_leave
 * ROM: 0x8039B560 (936 bytes)  fe_cir_build
 * ROM: 0x8039BB80 (712 bytes)  fe_cir_layout
 * ROM: 0x8039BE48 (760 bytes)  fe_cir_setup
 * ROM: 0x8039C140 (1984 bytes)  fe_cir_screen
 * ROM: 0x8039B120 (244 bytes)  unl_circuit_progress (fe_cir_unl_progress)
 * ROM: 0x8039B214 (836 bytes)  fe_cir_code_input
 * ROM: 0x8039B908 (128 bytes)  fe_cir_points_text
 * ROM: 0x8039B988 (152 bytes)  fe_cir_standing_text
 * ROM: 0x8039BA28 (184 bytes)  fe_cir_races_left_text
 * ROM: 0x8039BAE0 (160 bytes)  fe_cir_race_number_text
 * ROM: 0x803A5948 (4320 bytes)  fe_cir_draw
 * Native: the model records are cir_models[12] (id, scene node, highlight tilt, 3x3 transform, position, alpha), the screen's flags and floats are the cir_* globals, the
 * constants of the layout are cir_consts, the text pool is cir_text (offsets named below), the progress record of the local profile is circuit_progress (the race
 * record bytes of the profile block). The text helpers take their buffer as a `u8 *`. The callees take typed pointers
 * (their own ports), the scene functions the texture entry and the transform as pointers.
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/array_bounds.h"
#include "native/lang_table.h"
#include "render/rdl_text.h"
#include "modes/modes.h"

/* callee ports: the native functions of their files, called directly */
void *pp_MBOX_FindTexture_Err(const char *name, s16 *out, s8 lo, s8 hi, s32 err);
void pp_scene_node_tex_set(s16 node_index, NlTexture *tex, s32 word);
void scene_node_color_set(s16 index, const u32 *color);
void pp_scene_node_color2_set(s16 node_index, const s32 *src);
void scene_node_release_one(s16 index);
void scene_node_show(s32 node, s32 mode, u32 views);
void scene_node_hide(s32 node, s32 mode, u32 views);
void mat3_scale(const f32 (*src)[3], f32 (*dst)[3], f32 scale);
void mat3_tilt_x(f32 angle, f32 (*uv)[3]);
void mat3_turn_z(f32 angle, f32 (*uv)[3]);
void mat3_rotate_y(f32 angle, f32 (*uv)[3]);
void mat3_copy(const f32 *src, f32 *dst);
s32 pp_res_record_find_by_name(const u8 *name, s8 first, s8 last, s8 complain);
s32 pp_sign_extend_call(s32 id, Xform *object, s32 index, u32 flags);
u8 *pp_text_strcpy(u8 *destination, const u8 *source);
u8 *pp_text_strcat(u8 *destination, const u8 *source);
s32 pp_text_sprintf(u8 *dst, const u8 *fmt, const RdlArg *args);
s32 pp_text_width(const u8 *str, s16 maxlen);
u8 pp_text_glyph_height(void);
s32 pp_font_size_set(s32 sel);
void pp_profile_mode_set(ProfileRef *arg0, s32 arg1);
void pp_view_records_reset_all(void);
void pp_view_frame_quads_create(void);
void view_frame_quads_free(void);
UiBox *pp_ui_box_create(s32 x1, s32 y1, s32 x2, s32 y2, s32 style, s32 anim, s32 anim_id, s32 own);
void ui_box_release(UiBox *box);
void RemoveBlit(Blit *blit);
Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);
s32 pp_unl_any_circuit(s32 field);
void pp_race_record_begin(s32 arg0);
s32 pp_circuit_code_apply(const u8 *code);
u32 snd_play(u32 index, u32 other, u32 value, u8 mode);
void pp_menu_input_sound_play_two_way(s32 arg0);
void menu_input_sound_leftright(s32 arg0);
void menu_input_sound_updown(s32 arg0);
s8 pp_pak_present_get(s32 port);
void pp_set_next_game_state(s32 arg0);

void fe_cir_models(void);
void fe_cir_code_input(void);

/* the offsets of the strings of the text pool cir_text */
#define TEXT_CODE_PLACEHOLDER 0xD0    /* the starting text of the code buffer */
#define TEXT_TROPHY_NAME      0xE8
#define TEXT_FMT_RACE         0x12C   /* the race number */
#define TEXT_FMT_RACES_LEFT   0x130
#define TEXT_SEPARATOR        0x134
#define TEXT_FMT_POINTS       0x138
#define TEXT_TEX_HEADING      0x140
#define TEXT_TEX_TROPHY_A     0x150
#define TEXT_TEX_TROPHY_B     0x158
#define TEXT_TEX_TROPHY_C     0x15C
#define TEXT_TEX_ROW_ON       0x160
#define TEXT_TEX_ROW_OFF      0x170

/* the strings of the language table the layout reads (byte offsets into lang_text.strs) */
#define LANG_RACES_WORD     0x118   /* "race" */
#define LANG_RACES_WORDS    0x11C   /* "races" */

#define MODELS 12
#define MODEL_SUB1 4         /* the sub-records of rows 1 and 2 */
#define MODEL_SUB2 5
#define MODEL_TROPHY 7
#define SPEED_LIMIT_ROWS 60.0f

/* the identity matrix the ROM keeps at c_identity (nine floats): the start of every transform of the screen */
static const f32 identity_matrix[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };

static s8 lang_bank(void)
{
    return (s8)(lang.language - 1);
}

static ProfileRef *profile_ref(s32 k)
{
    return (ProfileRef *)ARRAY_AT(players, k).profile;
}

static const u8 *lang_str(u32 off)
{
    return lang_table_string(lang_text.strs, off);
}

static f32 (*matrix_rows(f32 *m))[3]
{
    return (f32 (*)[3])m;
}

/* the local player's progress record: circuits started, circuits won, race */
enum { PROGRESS_STARTED = 4, PROGRESS_WON = 8, PROGRESS_RACE = 9 };

/* ROM: 0x8039A448 */
u32 fe_cir_row_ok(s32 row)
{
    if (row == 3) {
        PakNoteHandle *note = ARRAY_AT(players, current_player).profile->slot->note;

        if (note != NULL)
            return 0;
    }
    if (row == 0)
        return cir_continue_offered != 0;
    if (row != 1)
        return 1;
    return cir_started != 0;
}
static u32 row_ok(s32 r) { return fe_cir_row_ok(r); }

/* ROM: 0x8039B00C */
void fe_cir_leave(void)
{
    s32 i;

    for (i = 0; i < MODELS; i++) {
        CirModel *m = &cir_models[i];

        if (m->node == -1)
            continue;
        if (gstate & 0x7C03FFFEu)
            scene_node_release_one((s16)m->node);
        m->node = -1;
    }
    cir_built = 0;
    if (cir_blit != NULL) {
        RemoveBlit(cir_blit);
        cir_blit = NULL;
    }
    if (cir_box != NULL) {
        ui_box_release(cir_box);
        cir_box = NULL;
    }
    if (cir_trophy != -1) {
        scene_node_release_one((s16)cir_trophy);
        cir_trophy = -1;
    }
    if (cir_trophy_text != -1) {
        scene_node_release_one((s16)cir_trophy_text);
        cir_trophy_text = -1;
    }
    view_frame_quads_free();
    cir_ready = 0;
}

/* the texture entry of a name of the text pool (the language bank of the screen) */
static NlTexture *texture(u32 text_off)
{
    s16 id;

    return (NlTexture *)pp_MBOX_FindTexture_Err((const char *)&cir_text[text_off], &id, 0, lang_bank(), 1);
}

static void set_texture(s16 node, NlTexture *tex)
{
    pp_scene_node_tex_set(node, tex, -1);
}

/* ROM: 0x8039B560 */
void fe_cir_build(void)
{
    u32 tint = cir_build_tint;
    s32 i;
    const f32 hundred = 100.0f, half = 0.5f;
    f32 tilt, lower_y, upper_y;
    CirModel *m;

    for (i = 0; i < MODELS; i++) {
        s32 rec;
        u32 flags;

        m = &cir_models[i];
        if (m->node != -1)
            continue;
        memcpy(m->xform, identity_matrix, sizeof m->xform);
        rec = pp_res_record_find_by_name(ARRAY_AT(cir_model_names, m->id), 0, lang_bank(), 1);
        flags = m->id == 0 || m->id == 1 || m->id == 2 ? 0x00042000u : 0;
        m->node = pp_sign_extend_call(rec, (Xform *)m->xform, -1, flags);
        scene_node_color_set((s16)m->node, &tint);
    }
    set_texture((s16)cir_models[6].node, texture(TEXT_TEX_HEADING));
    m = &cir_models[6];
    memcpy(m->xform, identity_matrix, sizeof m->xform);
    tilt = cir_consts.tilt;
    mat3_tilt_x(tilt, matrix_rows(m->xform));
    m->pos[1] = 115.0f;
    m->pos[0] = 0.0f;
    m->pos[2] = 200.0f;
    set_texture((s16)cir_models[7].node, texture(TEXT_TEX_TROPHY_A));
    set_texture((s16)cir_models[8].node, texture(TEXT_TEX_TROPHY_B));
    m = &cir_models[8];
    memcpy(m->xform, identity_matrix, sizeof m->xform);
    mat3_tilt_x(tilt, matrix_rows(m->xform));
    lower_y = cir_consts.lower_y;
    {
        f32 x = cir_consts.model8_x;

        m->pos[2] = hundred;
        m->pos[1] = lower_y;
        m->pos[0] = x;
    }
    mat3_scale((const f32 (*)[3])m->xform, matrix_rows(m->xform), half);
    m = &cir_models[9];
    memcpy(m->xform, identity_matrix, sizeof m->xform);
    mat3_tilt_x(tilt, matrix_rows(m->xform));
    mat3_turn_z(cir_consts.model9_turn, matrix_rows(m->xform));
    {
        f32 x = cir_consts.model9_x;

        m->pos[1] = lower_y;
        m->pos[2] = hundred;
        m->pos[0] = x;
    }
    set_texture((s16)cir_models[10].node, texture(TEXT_TEX_TROPHY_C));
    m = &cir_models[10];
    memcpy(m->xform, identity_matrix, sizeof m->xform);
    mat3_tilt_x(tilt, matrix_rows(m->xform));
    upper_y = cir_consts.upper_y;
    {
        f32 x = cir_consts.model10_x;

        m->pos[2] = hundred;
        m->pos[1] = upper_y;
        m->pos[0] = x;
    }
    mat3_scale((const f32 (*)[3])m->xform, matrix_rows(m->xform), half);
    m = &cir_models[11];
    memcpy(m->xform, identity_matrix, sizeof m->xform);
    mat3_tilt_x(tilt, matrix_rows(m->xform));
    {
        f32 x = cir_consts.model11_x;

        m->pos[1] = upper_y;
        m->pos[2] = hundred;
        m->pos[0] = x;
    }
    cir_built = 1;
    cir_snap = 1;
    pp_view_records_reset_all();
}

/* ROM: 0x8039B120 (leaf) */
/* the circuit kinds offered from the progress record (circuits started, circuits won, race): kind 0 while
 * the race < the limit s8 circuit_race_count and started; kind 1 = started; circuits won > 0 / >= 2 (attract only) /
 * == 3 unlock bytes of the tables unlock_circuits / unlock_tracks / circuit_placed; won == 2 outside attract hides kind 0 */
void fe_cir_unl_progress(void)   /* unl_circuit_progress (renamed: game/unlocks/cheats.c keeps an older, unshipped copy under the ROM name) */
{
    const u8 *rec = circuit_progress;
    s32 offered = (s8)rec[PROGRESS_RACE] < circuit_race_count;
    s32 won;
    s32 attract_flag;

    if (offered != 0)
        offered = rec[PROGRESS_STARTED] != 0;
    cir_continue_offered = (s8)offered;
    cir_started = (s8)rec[PROGRESS_STARTED];
    won = (s8)rec[PROGRESS_WON];
    if (won > 0) {
        unlock_circuits[0].circuit[1] = 1;
        unlock_tracks[0].track5 = 1;
        circuit_placed.item1 = 1;
        won = (s8)rec[PROGRESS_WON];
    }
    if (!(won < 2) && expansion_pak != 0) {
        unlock_circuits[0].circuit[2] = 1;
        unlock_tracks[0].track6 = 1;
        circuit_placed.item2 = 1;
        won = (s8)rec[PROGRESS_WON];
    }
    attract_flag = expansion_pak;
    if (won == 3) {
        unlock_circuits[0].circuit[3] = 1;
        circuit_placed.item3 = 1;
    }
    if (attract_flag == 0 && (s8)rec[PROGRESS_WON] == 2)
        cir_continue_offered = 0;
}

/* ---- the layout / draw text helpers ---------------------------------------------------------- */
#define TMP_LEN 64
static void sprintf_int(u8 *tmp, u32 fmt_off, s32 value)
{
    RdlArg args[2];

    args[0].k = 'i';
    args[0].v.i = value;
    args[1].k = 0;
    pp_text_sprintf(tmp, &cir_text[fmt_off], args);
}

/* ROM: 0x8039B908 (buffer, player): string +0x140, the player's points (gShadowTextureId[p].h2) through the points format, string +0x208 */
void fe_cir_points_text(u8 *buf, s32 p)
{
    u8 tmp[TMP_LEN];

    memset(tmp, 0, sizeof tmp);
    pp_text_strcpy(buf, lang_str(0x140));
    sprintf_int(tmp, TEXT_FMT_POINTS, ARRAY_AT(gShadowTextureId, p).h2);
    pp_text_strcat(buf, tmp);
    pp_text_strcat(buf, lang_str(0x208));
}

/* ROM: 0x8039B988 (buffer, player): string +0x134, the standing's name (the menu asset string of the player's place, offset by the header halfword +0x6C), the separator, string +0x204 */
void fe_cir_standing_text(u8 *buf, s32 p)
{
    u32 k, i;

    pp_text_strcpy(buf, lang_str(0x134));
    k = ARRAY_AT(gShadowTextureId, p).place;
    i = bytes_be16(lang_text.header, 0x6C);
    pp_text_strcat(buf, lang_table_string(lang_text.strings, k * 4u + i * 4u));
    pp_text_strcat(buf, &cir_text[TEXT_SEPARATOR]);
    pp_text_strcat(buf, lang_str(0x204));
}

/* ROM: 0x8039BA28 (buffer): string +0x120, races left (circuit_race_count - record race) through the races-left format, then "race" when exactly 1 left else "races", string +0x124 */
void fe_cir_races_left_text(u8 *buf)
{
    u8 tmp[TMP_LEN];
    s32 left = circuit_race_count - (s8)circuit_progress[PROGRESS_RACE];

    memset(tmp, 0, sizeof tmp);
    pp_text_strcpy(buf, lang_str(0x120));
    sprintf_int(tmp, TEXT_FMT_RACES_LEFT, left);
    pp_text_strcat(buf, tmp);
    if (circuit_race_count - (s8)circuit_progress[PROGRESS_RACE] == 1)
        pp_text_strcat(buf, lang_str(LANG_RACES_WORD));
    else
        pp_text_strcat(buf, lang_str(LANG_RACES_WORDS));
    pp_text_strcat(buf, lang_str(0x124));
}

/* ROM: 0x8039BAE0 (buffer): string +0x128, the race (record race) through the race format, then "race" when the race is 1 else "races", string +0x12C */
void fe_cir_race_number_text(u8 *buf)
{
    u8 tmp[TMP_LEN];

    memset(tmp, 0, sizeof tmp);
    pp_text_strcpy(buf, lang_str(0x128));
    sprintf_int(tmp, TEXT_FMT_RACE, (s8)circuit_progress[PROGRESS_RACE]);
    pp_text_strcat(buf, tmp);
    if ((s8)circuit_progress[PROGRESS_RACE] == 1)
        pp_text_strcat(buf, lang_str(LANG_RACES_WORD));
    else
        pp_text_strcat(buf, lang_str(LANG_RACES_WORDS));
    pp_text_strcat(buf, lang_str(0x12C));
}

/* the box width = max (itself, w) */
static void maxw(u32 w)
{
    s32 current = cir_box_width;

    if ((s32)w < current)
        cir_box_width = (s16)current;
    else
        cir_box_width = (s16)w;
}

/* ROM: 0x8039BB80 */
void fe_cir_layout(void)
{
    s32 started;

    cir_box_width = 0;
    started = cir_started;
    cir_box_height = 0;
    if (started != 0) {
        u8 text[0x50];
        s32 widest = 0, turns = 0, np;
        u32 player;

        pp_font_size_set(0xB);
        memset(text, 0, sizeof text);
        if (cir_continue_offered != 0) {
            cir_box_height = (s16)(cir_box_height + 0x23);
            maxw((u32)pp_text_width(lang_str(0x10C), -1));
            fe_cir_race_number_text(text);
            maxw((u32)pp_text_width(text, -1));
            fe_cir_races_left_text(text);
            maxw((u32)pp_text_width(text, -1));
        } else {
            cir_box_height = (s16)(cir_box_height + 0xF);
            maxw((u32)pp_text_width(lang_str(0x130), -1));
        }
        cir_box_height = (s16)(cir_box_height + (s32)pp_text_glyph_height() + 0x1E);
        player = current_player;
        for (;;) {
            s32 w;
            u32 other_player;

            pp_text_strcpy(text, race_seat_name(player));
            w = pp_text_width(text, -1);
            if (!(w < widest))
                widest = w;
            fe_cir_standing_text(text, (s32)player);
            w = pp_text_width(text, -1);
            if (!(w < widest))
                widest = w;
            fe_cir_points_text(text, (s32)player);
            w = pp_text_width(text, -1);
            if (!(w < widest))
                widest = w;
            other_player = player ^ 1;
            np = num_humans;
            if (np == 1)
                break;
            turns++;
            player = other_player;
            if (turns == 2)
                break;
        }
        if (!(np < 2)) {
            cir_box_width = (s16)(widest + 0xA0);
        } else {
            s32 current = cir_box_width;

            if (widest < current)
                cir_box_width = (s16)current;
            else
                cir_box_width = (s16)widest;
        }
    }
    cir_box_width = (s16)(cir_box_width + 0x14);
    {
        s32 top = cir_box_top, height = cir_box_height;
        s32 space = -top - height + 0xDC;
        s32 offset = (space < 0 ? space + 1 : space) >> 1;

        cir_box_y = (s16)(top + offset);
    }
}

/* ROM: 0x8039BE48 */
void fe_cir_setup(void)
{
    s32 i;
    const u8 *rec;

    for (i = 0; i < num_humans; i++)
        pp_profile_mode_set(profile_ref(i), game_mode);
    cir_circuit = 0;
    rec = circuit_progress;
    if (rec[PROGRESS_STARTED] != 0 && (s8)rec[PROGRESS_RACE] == 0) {
        circuit_progress[PROGRESS_STARTED] = 0;
        rec = circuit_progress;
    }
    cir_race_pick = (s8)rec[PROGRESS_RACE];
    if (rec[PROGRESS_STARTED] != 0) {
        circuit_session_rebuild();
        rec = circuit_progress;
        if (!((s8)rec[PROGRESS_RACE] < circuit_race_count)) {
            s32 k = (s8)ARRAY_AT(gShadowTextureId, 0).place;

            cir_spin = 1;
            if (k < 3) {
                s32 v;
                s32 node;

                v = pp_res_record_find_by_name(ARRAY_AT(cir_trophy_names, k), 0, lang_bank(), 1);
                v = pp_sign_extend_call(v, (Xform *)cir_trophy_xform, -1, 0);
                cir_trophy = v;
                v = pp_res_record_find_by_name(ARRAY_AT(cir_trophy_text_names, k), 0, lang_bank(), 1);
                v = pp_sign_extend_call(v, &c_identity[0], cir_trophy, 0x002C6084u);
                cir_trophy_text = v;
                set_texture((s16)cir_trophy_text, texture(TEXT_TROPHY_NAME));
                node = cir_trophy_text;
                ARRAY_AT(models, node).scaleB = cir_consts.trophy_node_size;
                scene_node_color_set((s16)node, &cir_trophy_tint);
                pp_scene_node_color2_set((s16)cir_trophy_text, (const s32 *)&cir_trophy_tint);
                scene_node_show(cir_trophy, 0, 0xF);
                mat3_copy(&identity_matrix[0][0], cir_trophy_xform);
                cir_trophy_xform[10] = -13.0f;
                cir_trophy_xform[9] = 0.0f;
                cir_trophy_xform[11] = 65.0f;
                pp_view_records_reset_all();
            }
        }
    }
    fe_cir_unl_progress();
    cir_row = 0;
    cir_code_dialog = 0;
    cir_confirm_dialog = 0;
    cir_confirm_yes = 0;
    fe_cir_layout();
    pp_view_frame_quads_create();
    fe_cir_build();
    cir_box = pp_ui_box_create(-0x14, 0, -10, 10, 0xC0, 0, 0, 0);
    cir_blit = pp_NewMultiBlit(0, 0, &cir_blit_desc, 1);
    cir_ready = 1;
}

/* cursor step: dir +1 / -1 until fe_cir_row_ok */
static void step_row(s32 dir)
{
    for (;;) {
        s32 row = cir_row + dir;

        cir_row = row;
        if (dir > 0) {
            if (!(row < 4)) {
                cir_row = 0;
                row = 0;
            }
        } else if (row < 0) {
            cir_row = 3;
            row = 3;
        }
        if (row_ok(row) != 0)
            break;
    }
}

/* ROM: 0x8039C140 */
void fe_cir_screen(void)
{
    u32 latch;
    s32 i;

    circuit_progress = ARRAY_AT(players, current_player).profile->slot->next->data->rec;
    latch = gstate_latch;
    if (latch != 1) {
        if (gstate != latch) {
            pp_set_next_game_state(0x80);
            return;
        }
        gstate_latch = 1;
    }
    if (cir_ready == 0)
        fe_cir_setup();
    if (row_ok(cir_row) == 0)
        step_row(1);
    if (cir_spin != 0) {
        f32 dt = tick_dt, spin_size = cir_consts.trophy_spin_size;
        f32 spin_step = -90.0f * dt;
        f32 spin = spin_step * spin_size;

        mat3_rotate_y(spin, matrix_rows(cir_trophy_xform));
        if (any_edge & 7) {
            if (cir_trophy != -1) {
                scene_node_release_one((s16)cir_trophy);
                cir_trophy = -1;
            }
            if (cir_trophy_text != -1) {
                scene_node_release_one((s16)cir_trophy_text);
                cir_trophy_text = -1;
            }
            pp_menu_input_sound_play_two_way((s32)any_edge);
            cir_spin = 0;
            cir_snap = 1;
        }
    } else if (cir_code_dialog != 0) {
        fe_cir_code_input();
    } else {
        u32 edge = any_edge;
        int sel = 0;

        if (edge & 1) {
            snd_play(0x2E, 0, 1, 0);
            if (cir_confirm_dialog != 0) {
                cir_confirm_dialog = 0;
                cir_confirm_yes = 0;
                cir_snap = 1;
            } else if (row_ok(0) == 0) {
                cir_row = 2;
                sel = 1;
            } else {
                circuit_session_rebuild();
                cir_leave = 1;
            }
        } else if (edge & 2) {
            snd_play(0x25, 0, 1, 0);
            sel = 1;
        } else if (edge & 4) {
            snd_play(0x26, 0, 1, 0);
            if (cir_confirm_dialog != 0) {
                cir_confirm_dialog = 0;
                cir_confirm_yes = 0;
                cir_snap = 1;
            } else {
                cir_leave = 2;
            }
        } else if (edge & 0x400) {
            if (cir_confirm_dialog == 0) {
                menu_input_sound_updown((s32)edge);
                step_row(-1);
            }
        } else if (edge & 0x800) {
            if (cir_confirm_dialog == 0) {
                menu_input_sound_updown((s32)edge);
                step_row(1);
            }
        } else if (edge & 0x3000) {
            if (cir_confirm_dialog != 0) {
                menu_input_sound_leftright((s32)edge);
                cir_confirm_yes = (s8)cir_confirm_yes == 0;
            } else {
                s32 cursor = cir_row;

                if (cursor == 2) {
                    menu_input_sound_leftright((s32)edge);
                    s32 c;

                    do {
                        edge = any_edge;
                        if (edge & 0x1000)
                            cir_circuit = cir_circuit - 1;
                        else if (edge & 0x2000)
                            cir_circuit = cir_circuit + 1;
                        c = cir_circuit;
                        if (c < 0) {
                            cir_circuit = 3;
                            c = 3;
                        }
                        if (!(c < 4)) {
                            cir_circuit = 0;
                            c = 0;
                        }
                    } while (pp_unl_any_circuit(c) == 0);
                } else if (cursor == 1) {
                    s32 c;

                    menu_input_sound_leftright((s32)edge);
                    edge = any_edge;
                    if (edge & 0x1000)
                        cir_race_pick = (s16)(cir_race_pick - 1);
                    else if (edge & 0x2000)
                        cir_race_pick = (s16)(cir_race_pick + 1);
                    c = cir_race_pick;
                    if (c < 0) {
                        cir_race_pick = (s8)circuit_progress[PROGRESS_RACE];
                        c = cir_race_pick;
                    }
                    if ((s8)circuit_progress[PROGRESS_RACE] < c)
                        cir_race_pick = 0;
                }
            }
        }
        if (sel) {
            s32 row = cir_row;

            if (row == 0) {
                circuit_session_rebuild();
                cir_leave = 1;
            } else if (row == 2) {
                if ((s8)cir_confirm_yes != 0 || cir_continue_offered == 0) {
                    pp_race_record_begin(cir_circuit);
                    circuit_session_rebuild();
                    cir_leave = 1;
                } else if (cir_confirm_dialog != 0) {
                    cir_confirm_dialog = 0;
                    cir_confirm_yes = 0;
                    cir_snap = 1;
                } else {
                    cir_confirm_yes = 0;
                    cir_confirm_dialog = 1;
                }
            } else if (row == 3) {
                cir_code_dialog = 1;
                cir_code_length = 0;
                cir_code_cursor = cir_code_length;
                pp_text_strcpy(cir_code_buffer, &cir_text[TEXT_CODE_PLACEHOLDER]);
                cir_code_wrong = 0;
                cir_code_invalid = 0;
            }
        }
    }
    for (i = 0; i < num_humans; i++) {
        PakNoteHandle *note = ARRAY_AT(players, i).profile->slot->note;

        if (note != NULL && pp_pak_present_get(note->note->port) != 0) {
            fe_cir_leave();
            pp_set_next_game_state(0x20);
            return;
        }
    }
    if (abort_flag != 0) {
        fe_cir_leave();
        pp_set_next_game_state(4);
    } else if (cir_leave != 0) {
        s32 leave;

        fe_cir_leave();
        leave = cir_leave;
        if (leave == 1) {
            if (cir_row == 0)
                pp_set_next_game_state(0x80);
            else if (cir_row == 2)
                pp_set_next_game_state(0x80);
        } else if (leave == 2) {
            pp_set_next_game_state(0x40);
        }
        cir_leave = 0;
    }
    fe_cir_models();
}

/* ROM: 0x8039A4D4 */
/* the follow step of the scroll position, shared by the rows and the trophy: the speed a distance asks for, held between 180 and 540 times the scale */
static f32 follow_speed(f32 distance, f32 rate, f32 scale)
{
    f32 speed = (distance * rate) / 10.0f;
    f32 max_speed = 540.0f * scale;
    f32 min_speed = 180.0f * scale;

    if (!(speed < max_speed))
        speed = max_speed;
    if (!(min_speed < speed))
        speed = min_speed;
    return speed;
}

void fe_cir_models(void)
{
    const f32 level_min = 0.0f;
    u8 unclamped = 1;           /* cleared when a position moved by a step */
    f32 row_top = level_min;          /* the position the selected row starts at */
    u32 tint = cir_row_tint;
    f32 old[3];
    s32 i;
    CirModel *trophy;
    f32 row_y, scale;
    const f32 rate = SPEED_LIMIT_ROWS;
    f32 tilt_pivot, tilt_top;

    if (cir_built == 0)
        return;
    if (cir_spin == 1) {
        for (i = 0; i < MODELS; i++) {
            if (i == 6 || i == 8 || i == 10) {
                scene_node_show(cir_models[i].node, 0, 0xF);
            } else {
                cir_models[i].alpha = 0;
                scene_node_hide(cir_models[i].node, 0, 0xF);
            }
        }
        return;
    }
    for (i = 0; i < MODELS; i++)
        scene_node_show(cir_models[i].node, 0, 0xF);
    row_y = cir_top;
    tilt_pivot = cir_consts.pivot;
    tilt_top = cir_consts.highlight;
    scale = 0.0f;
    for (i = 0; i < 4; i++) {
        CirModel *m = &cir_models[i];
        NlTexture *tex;
        f32 cur_tilt;

        if (cir_code_dialog != 0 || cir_confirm_dialog != 0) {
            scene_node_hide(m->node, 0, 0xF);
            if (i == 1)
                scene_node_hide(cir_models[MODEL_SUB1].node, 0, 0xF);
            else if (i == 2)
                scene_node_hide(cir_models[MODEL_SUB2].node, 0, 0xF);
            continue;
        }
        if (i == cir_row) {
            cur_tilt = m->tilt;
            row_top = row_y;
            if (cur_tilt < tilt_top) {
                m->tilt = cur_tilt + cir_consts.rise * tick_dt;
                cur_tilt = m->tilt;
            }
            if (tilt_top < cur_tilt)
                m->tilt = tilt_top;
            if (cir_snap != 0)
                m->tilt = tilt_top;
        } else {
            cur_tilt = m->tilt;
            if (level_min < cur_tilt) {
                m->tilt = cur_tilt - cir_consts.fall * tick_dt;
                cur_tilt = m->tilt;
            }
            if (cur_tilt < level_min)
                m->tilt = level_min;
            if (cir_snap != 0)
                m->tilt = level_min;
        }
        memcpy(old, m->pos, sizeof old);
        scale = cir_scale;
        {
            f32 x_base = cir_x;

            m->pos[1] = row_y;
            m->pos[0] = -100.0f * scale + x_base;
            m->pos[2] = cir_depth;
        }
        if (cir_snap == 0) {
            f32 old_y = old[1];
            f32 new_y = m->pos[1];
            f32 speed = cir_row_speed;
            f32 dist = fabsf(new_y - old_y);

            if (speed < (dist * rate) / 10.0f)
                speed = follow_speed(dist, rate, scale);
            if (old_y + speed * tick_dt < new_y) {
                unclamped = 0;
                m->pos[1] = old_y + speed * tick_dt;
                cir_row_speed = speed;
            } else {
                cir_row_speed = speed;
                if (new_y < old_y - speed * tick_dt) {
                    unclamped = 0;
                    m->pos[1] = old_y - speed * tick_dt;
                    cir_row_speed = speed;
                }
            }
        }
        mat3_scale(identity_matrix, matrix_rows(m->xform), scale);
        mat3_tilt_x(m->tilt - tilt_pivot, matrix_rows(m->xform));
        if (tilt_pivot < m->tilt)
            tex = texture(TEXT_TEX_ROW_ON);
        else
            tex = texture(TEXT_TEX_ROW_OFF);
        set_texture((s16)m->node, tex);
        {
            f32 fade_span = cir_pitch * cir_scale;
            f32 top = cir_top, y = m->pos[1];

            if (top + fade_span < y) {
                m->alpha = 0;
            } else {
                f32 bottom = cir_bottom;

                if (y < bottom - fade_span)
                    m->alpha = 0;
                else if (top < y)
                    m->alpha = pp_f2i_u8(255.0f - ((y - top) * 255.0f) / fade_span);
                else if (y < bottom)
                    m->alpha = pp_f2i_u8(255.0f - ((bottom - y) * 255.0f) / fade_span);
                else
                    m->alpha = 0xFF;
            }
        }
        if (row_ok(i) == 0)
            m->alpha = 0;
        tint = (tint & ~0xFFu) | m->alpha;
        scene_node_color_set((s16)m->node, &tint);
        if (i == 1 || i == 2) {
            CirModel *sub = &cir_models[i == 1 ? MODEL_SUB1 : MODEL_SUB2];

            scale = cir_scale;
            sub->tilt = m->tilt;
            sub->pos[0] = 100.0f * scale + cir_x;
            sub->pos[1] = m->pos[1];
            sub->pos[2] = m->pos[2];
            mat3_scale(identity_matrix, matrix_rows(sub->xform), scale);
            mat3_tilt_x(sub->tilt - tilt_pivot, matrix_rows(sub->xform));
            set_texture((s16)sub->node, tex);
            sub->alpha = m->alpha;
            scene_node_color_set((s16)sub->node, &tint);
            if (row_ok(i) == 0 || m->alpha == 0)
                scene_node_hide(sub->node, 0, 0xF);
            else
                scene_node_show(sub->node, 0, 0xF);
        }
        if (row_ok(i) == 0) {
            scene_node_hide(m->node, 0, 0xF);
        } else if (m->alpha == 0) {
            scene_node_hide(m->node, 0, 0xF);
            row_y = row_y - cir_pitch * cir_scale;
        } else {
            scene_node_show(m->node, 0, 0xF);
            row_y = row_y - cir_pitch * cir_scale;
        }
    }
    /* the trophy record */
    trophy = &cir_models[MODEL_TROPHY];
    memcpy(old, trophy->pos, sizeof old);
    {
        f32 turn = cir_consts.trophy_turn;
        f32 spun;

        trophy->tilt = trophy->tilt + turn * tick_dt;
        spun = trophy->tilt;
        if (turn < spun)
            trophy->tilt = spun - turn;
    }
    {
        f32 depth = cir_trophy_depth, col_x = cir_x, focal = cir_depth;
        f32 x_scaled = col_x * depth;
        f32 x_shift, x_proj, y_in;

        scale = cir_scale;
        trophy->pos[2] = depth;
        x_shift = -140.0f * scale;
        x_proj = x_scaled / focal;
        y_in = row_top;
        trophy->pos[0] = x_proj + x_shift;
        trophy->pos[1] = (y_in * depth) / focal;
    }
    if (cir_snap == 0) {
        f32 old_y = old[1], new_y = trophy->pos[1];
        f32 speed = cir_trophy_speed;
        f32 dist = fabsf(new_y - old_y);

        if (speed < (dist * rate) / 10.0f)
            speed = follow_speed(dist, rate, scale);
        if (old_y + speed * tick_dt < new_y) {
            trophy->pos[1] = old_y + speed * tick_dt;
            cir_trophy_speed = speed;
        } else if (new_y < old_y - speed * tick_dt) {
            trophy->pos[1] = old_y - speed * tick_dt;
            cir_trophy_speed = speed;
        } else {
            cir_trophy_speed = 180.0f * scale;
        }
    }
    mat3_scale(identity_matrix, matrix_rows(trophy->xform), scale * cir_consts.trophy_scale);
    mat3_turn_z(trophy->tilt, matrix_rows(trophy->xform));
    mat3_tilt_x(tilt_pivot, matrix_rows(trophy->xform));
    if (cir_code_dialog != 0 || cir_confirm_dialog != 0) {
        scene_node_hide(trophy->node, 0, 0xF);
        scene_node_hide(cir_models[9].node, 0, 0xF);
    } else {
        scene_node_show(trophy->node, 0, 0xF);
        scene_node_show(cir_models[9].node, 0, 0xF);
    }
    if (unclamped == 1)
        cir_row_speed = level_min;
    cir_snap = 0;
}

/* ROM: 0x803A5948 (blit Info callback) */
s32 fe_cir_draw(Blit *blit);

/* ---- dispatch entries ------------------------------------------------------------------------ */
/* ROM: 0x8039B214 : the code-entry dialog of the circuit screen
 * (fe_cir_screen while cir_code_dialog is set). Cursor cir_code_cursor on a 3 x 12 key grid (0..31) or -2 (the
 * delete key); the repeat word any_repeat, first match only: 0x400 (sound 0x28) -2 -> 21, < 8 -> +24, < 12 -> -2,
 * else -12; 0x800 (0x27) -2 -> 9, < 20 -> +12, < 24 -> -2, else -24; 0x1000 (0x29) -2 -> 31, 24 -> -2, % 12 == 0 ->
 * +11, else -1; 0x2000 (0x2C) -2 -> 24, 31 -> -2, % 12 == 11 -> -11, else +1. Then the edge word any_edge: & 2
 * (sound 0x25): on the delete key the last of the cir_code_length characters of the buffer becomes '.' and
 * the two message flags clear; else (fewer than 20 typed) the key's character (code_symbols.chars [cursor]) is appended and, at 20, the
 * code is checked (circuit_code_apply (buffer)): 0 -> cir_code_wrong = 1,
 * -1 -> cir_code_invalid = 1, else the dialog closes, unl_circuit_progress runs, cir_snap = 1, cir_race_pick = the record's race. Else & 5:
 * the two-way sound, the dialog closes, cir_snap = 1. */
static void code_sfx(u32 id) { snd_play(id, 0, 1, 0); }
void fe_cir_code_input(void)
{
    u32 rp = any_repeat;
    u32 e;

    if (rp & 0x400) {
        s32 v;

        code_sfx(0x28);
        v = cir_code_cursor;
        cir_code_cursor = (s16)(v == -2 ? 0x15 : v < 8 ? v + 0x18 : v < 12 ? -2 : v - 12);
    } else if (rp & 0x800) {
        s32 v;

        code_sfx(0x27);
        v = cir_code_cursor;
        cir_code_cursor = (s16)(v == -2 ? 9 : v < 0x14 ? v + 12 : v < 0x18 ? -2 : v - 0x18);
    } else if (rp & 0x1000) {
        s32 v;

        code_sfx(0x29);
        v = cir_code_cursor;
        cir_code_cursor = (s16)(v == -2 ? 0x1F : v == 0x18 ? -2 : v % 12 == 0 ? v + 11 : v - 1);
    } else if (rp & 0x2000) {
        s32 v;

        code_sfx(0x2C);
        v = cir_code_cursor;
        cir_code_cursor = (s16)(v == -2 ? 0x18 : v == 0x1F ? -2 : v % 12 == 11 ? v - 11 : v + 1);
    }
    e = any_edge;
    if (e & 2) {
        s32 v, n, r;

        code_sfx(0x25);
        v = cir_code_cursor;
        if (v == -2) {
            n = cir_code_length;
            if (n <= 0)
                return;
            cir_code_length = (s16)(n - 1);
            ARRAY_AT(cir_code_buffer, cir_code_length) = 0x2E;
            cir_code_wrong = 0;
            cir_code_invalid = 0;
            return;
        }
        n = cir_code_length;
        if (!(n < 0x14))
            return;
        ARRAY_AT(cir_code_buffer, n) = code_symbols.chars[v];
        cir_code_length = (s16)(n + 1);
        if (cir_code_length != 0x14)
            return;
        r = pp_circuit_code_apply(cir_code_buffer);
        if (r == 0) {
            cir_code_wrong = 1;
            return;
        }
        if (r == -1) {
            cir_code_invalid = 1;
            return;
        }
        cir_code_dialog = 0;
        fe_cir_unl_progress();
        cir_snap = 1;
        cir_race_pick = (s16)(s32)(s8)circuit_progress[PROGRESS_RACE];
        return;
    }
    if (e & 5) {
        pp_menu_input_sound_play_two_way((s32)e);
        cir_code_dialog = 0;
        cir_snap = 1;
    }
}
