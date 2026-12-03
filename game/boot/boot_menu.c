/*
 * boot_menu — the front-end main menu (front-end state 0x10): set-up, animation and drawing.
 *
 * Overlay (image A) functions, hand-ported from the ROM in boot reach order: fe_menu_enter (the first
 * pass of fe_menu_screen), fe_menu_update (per frame), fe_marker_follow (the
 * easing of the two moving markers), fe_menu_draw_3d (the 3D menu's text layer),
 * fe_menu_draw (the UI element's draw callback) (title_pos_calc, native, is in title_pos_calc.c).
 *
 * Native: the overlay data is the model's. menu_rows holds the 18 row records (ten menu rows, the player-count
 * marker row, four scenery text rows, the spinning selection bar, the player-count digits marker): the string id,
 * the scene object handle, the eased highlight level and a transform with position. The layout constants are
 * menu_consts, the highlight windows menu_fade, the texture and format names menu_names, the row names
 * menu_row_names; the scalars are members of fe_ovl (main_menu_*) and the globals menu_sel, menu_action,
 * menu_ready, menu_rec_end (the set-up flag), menu_obj (the music Blit). Frame slots are locals. The text, scene node,
 * matrix, texture and blit callees are called directly with typed pointers (the row transform Xform, the NlTexture
 * of a name, the blit descriptor table, the row-name strings).
 *
 * ROM: 0x8038FFD8  fe_menu_enter
 * ROM: 0x8038F79C  fe_menu_update
 * ROM: 0x803ADDA8  fe_menu_draw_3d
 * ROM: 0x803AE1C0  fe_menu_draw
 */
#include "native/types.h"
#include "native/lang_table.h"
#include "native/array_bounds.h"
#include "render/rdl_text.h"

extern u8 boot_menu_remaster;   /* boot_online.c: the remastered menus (NEW; 0: the ROM's screens) */

#define MENU_ROWS 10        /* menu rows (the other records of menu_rows are the markers and the scenery) */
#define ROW_COUNT_MARKER 10 /* menu_rows[10]: the player-count marker of row 0 */
#define ROW_SCENERY 11      /* menu_rows[11 .. 15]: the scenery text rows (11 title, 12 / 13 / 14 / 15 their pieces) */
#define ROW_BAR 16          /* menu_rows[16]: the spinning selection bar */
#define ROW_DIGITS 17       /* menu_rows[17]: the player-count digits marker and the logo */

s32 fe_menu_row_enabled(s32 row);                                                    /* boot_frontend.c */
void fe_menu_enter(void);
void fe_menu_update(void);
void fe_marker_follow(f32 *spd, f32 *pos, f32 tgt, f32 f2);
void fe_menu_draw_3d(void);
s32 fe_menu_draw(Blit *element);

void pp_speed_mode0_wrapper(f32 blend, f32 amount);
void pp_sync_entry_register(s32 arg0, s32 arg1);
void pp_view_frame_quads_create(void);
void pp_view_records_reset_all(void);
void controller_and_player_input_clear(void);
s32 pp_res_record_find_by_name(const u8 *name, s8 first, s8 last, s8 complain);
s32 pp_sign_extend_call(s32 id, Xform *object, s32 index, u32 flags);   /* math/sign_extend_call.c: scene_node_create with the index sign-extended */
void *pp_MBOX_FindTexture_Err(const char *name, s16 *out, s8 lo, s8 hi, s32 err);
void pp_scene_node_tex_set(s16 node_index, NlTexture *tex, s32 word);
Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);   /* hud/NewMultiBlit.c */
void scene_node_color_set(s16 index, const u32 *color);
void scene_node_hide(s32 node, s32 mode, u32 views);
void scene_node_show(s32 node, s32 mode, u32 views);
void mat3_scale(const f32 (*src)[3], f32 (*dst)[3], f32 scale);
void mat3_scale_rows(const f32 (*src)[3], f32 (*dst)[3], f32 sx, f32 sy, f32 sz);
void mat3_tilt_x(f32 angle, f32 (*uv)[3]);
void mat3_turn_z(f32 angle, f32 (*uv)[3]);
void screen_fade_set(f32 amount);
void title_pos_calc(s32 idx, const f32 *node, const f32 *gfx, f32 *cam, s16 *xy);
void pp_text_depth_set(f32 value);
void pp_text_mode_set(u32 first, u32 second);
s32 pp_font_size_set(s32 sel);
void pp_text_color_set(s32 mode);
void pp_text_draw(s16 x, s16 y, const u8 *object);
s16 text_center_x(const u8 *str, s16 x);
void pp_set_text_rgba(u8 a, u8 b, u8 c, u8 d);
void pp_text_shadow_set(u32 first, u32 second);
s16 pp_text_line_height(void);
s32 pp_text_sprintf(u8 *dst, const u8 *fmt, const RdlArg *args);

/* the ROM's identity transform (c_identity, original's 0x8011418C: the 3x3 identity and a zero position) every row starts from */
#define IDENTITY_M_BYTES (9 * sizeof(f32))

typedef f32 (*Mat3)[3];

/* the last bank of the resource tables: (s8)(language byte - 1), the column every text lookup uses */
static s8 last_bank(void) { return (s8)(lang.language - 1); }

/* the identity matrix, scaled / tilted into a row's own matrix */
static Mat3 mat_of(MenuRow *row) { return (Mat3)row->xf.m; }

/* the row's transform set to the identity: the ROM copies the whole 48-byte record, the matrix and the zero position that follows it */
static void xform_identity(Xform *xf)
{
    memcpy(xf, &c_identity[0], sizeof *xf);
}

/* binds the texture named `name` (looked up in the loaded banks) to the scene object of `row` */
static void bind_text(const MenuRow *row, const u8 *name)
{
    s16 id;
    void *entry = pp_MBOX_FindTexture_Err((const char *)name, &id, 0, last_bank(), 1);

    pp_scene_node_tex_set((s16)row->handle, (NlTexture *)entry, -1);
}

/* ROM: 0x8038FFD8 (main menu enter, first pass while the menu is not ready). Speed set-up as the menu
 * handler (non-race sub-mode < 13: speed_mode0_wrapper (music volume / 10, the blend constant),
 * sync_entry_register (6, 1)), then the frame quads; the 18 row records whose object handle is -1 get an
 * identity transform, their string object (the record of the row's name, then its scene object, with flag
 * 0x42000 for ids 0 / 1 else 0) and the text style word (scene_node_color_set).
 * Then the fixed scenery: four text objects (rows 11, 12, 14, 16) with transforms tilted by the scenery
 * angle, their positions and angles (the menu_consts), the music blit, confirm 0, with the cheat
 * menu off the button-sequence matcher is armed (sequence, window 0.0, position 0). */
void fe_menu_enter(void)
{
    u32 style = fe_ovl.main_menu_style;
    s32 r;

    if (options.song < 0xD) {
        f32 a = (f32)options.music_volume / 10.0f;
        pp_speed_mode0_wrapper(a, menu_consts.music_blend);
        pp_sync_entry_register(6, 1);
    }
    pp_view_frame_quads_create();
    for (r = 0; r != 18; r++) {
        MenuRow *row = &menu_rows[r];
        const u8 *name;
        s32 s;
        u32 id;
        u32 fl;
        s32 h;

        if (row->handle != -1)
            continue;
        xform_identity(&row->xf);
        name = ARRAY_AT(menu_row_names, row->string_id);
        s = pp_res_record_find_by_name(name, 0, last_bank(), 1);
        id = row->string_id;
        fl = id == 0 || id == 1 ? 0x42000u : 0u;
        h = pp_sign_extend_call(s, &row->xf, -1, fl);
        row->handle = h;
        scene_node_color_set((s16)h, &style);
    }
    {
        MenuRow *title = &menu_rows[ROW_SCENERY];
        MenuRow *piece1 = &menu_rows[ROW_SCENERY + 1];
        MenuRow *piece2 = &menu_rows[ROW_SCENERY + 2];
        MenuRow *piece3 = &menu_rows[ROW_SCENERY + 3];
        MenuRow *piece4 = &menu_rows[ROW_SCENERY + 4];
        f32 tilt = menu_consts.scenery_tilt;
        f32 y_a;
        f32 y_b;
        const f32 z = 100.0f;

        bind_text(title, menu_names.scenery_0);
        memcpy(title->xf.m, c_identity[0].m, IDENTITY_M_BYTES);
        mat3_tilt_x(tilt, mat_of(title));
        title->xf.pos_y = 115.0f;
        title->xf.pos_x = 0.0f;
        title->xf.pos_z = 200.0f;
        bind_text(piece1, menu_names.scenery_1);
        memcpy(piece1->xf.m, c_identity[0].m, IDENTITY_M_BYTES);
        mat3_tilt_x(tilt, mat_of(piece1));
        y_a = menu_consts.scenery_a_y;
        piece1->xf.pos_z = z;
        piece1->xf.pos_y = y_a;
        piece1->xf.pos_x = menu_consts.scenery_a_x;
        mat3_scale(mat_of(piece1), mat_of(piece1), 0.5f);
        memcpy(piece2->xf.m, c_identity[0].m, IDENTITY_M_BYTES);
        mat3_tilt_x(tilt, mat_of(piece2));
        mat3_turn_z(menu_consts.scenery_b_turn, mat_of(piece2));
        piece2->xf.pos_y = y_a;
        piece2->xf.pos_z = z;
        piece2->xf.pos_x = menu_consts.scenery_b_x;
        bind_text(piece3, menu_names.scenery_2);
        memcpy(piece3->xf.m, c_identity[0].m, IDENTITY_M_BYTES);
        mat3_tilt_x(tilt, mat_of(piece3));
        y_b = menu_consts.scenery_c_y;
        piece3->xf.pos_z = z;
        piece3->xf.pos_y = y_b;
        piece3->xf.pos_x = menu_consts.scenery_c_x;
        mat3_scale(mat_of(piece3), mat_of(piece3), 0.5f);
        memcpy(piece4->xf.m, c_identity[0].m, IDENTITY_M_BYTES);
        mat3_tilt_x(tilt, mat_of(piece4));
        piece4->xf.pos_y = y_b;
        piece4->xf.pos_z = z;
        piece4->xf.pos_x = menu_consts.scenery_d_x;
        bind_text(&menu_rows[ROW_BAR], menu_names.scenery_3);
    }
    menu_rec_end = 1;
    fe_ovl.main_menu_snap = 1;
    pp_view_records_reset_all();
    menu_obj = pp_NewMultiBlit(0, 0, &main_menu_blit, 1);
    menu_action = 0;
    controller_and_player_input_clear();
    if (cheat_menu_on == 0) {
        cheat_seq = &ARRAY_AT(cheat_codes, 21);
        code_deadline = 0.0f;
        cheat_step = 0;
    }
    menu_ready = 1;
}

/* follow-speed limiter of a moving marker (two copies in the ROM: the speed main_menu_marker_speed_a on the y of the
 * selection bar, main_menu_marker_speed_b on the x of the player-count marker). pos = the record's coordinate, tgt = the
 * previous frame's value of it, f2 = scale (main_menu_scale). The speed follows |pos - tgt| * 60 / 10 when that exceeds
 * it, clamped to [180 * f2, 540 * f2]; then the coordinate moves from tgt by at most speed * dt, else (within one step)
 * stays and the speed drops to 180 * f2. Also the SELECT MODE screen's selection bar (boot_mode.c, mode_select_marker_speed). */
void fe_marker_follow(f32 *spd, f32 *pos, f32 tgt, f32 f2)
{
    const f32 f22 = 60.0f, f24 = 10.0f, f30 = 180.0f;
    f32 f18 = *pos;
    f32 f16 = fabsf(f18 - tgt);
    f32 f12 = *spd;

    if (f12 < (f16 * f22) / f24) {
        f32 f14 = 540.0f * f2, f0 = f30 * f2;

        *spd = (f16 * f22) / f24;
        f12 = *spd;
        if (f12 < f14) *spd = f12; else *spd = f14;
        f12 = *spd;
        if (f0 < f12) *spd = f12; else *spd = f0;
        f12 = *spd;
    }
    if (tgt + f12 * tick_dt < f18) {
        *pos = tgt + f12 * tick_dt;
    } else if (f18 < tgt - f12 * tick_dt) {
        *pos = tgt - f12 * tick_dt;
    } else {
        *spd = f30 * f2;
    }
}

/* ROM: 0x8038F79C (main menu per-frame update, called by 0x80390418 every frame): nothing while the menu is not
 * set up. Per row k = 0..9 (y from main_menu_y0 stepping down by main_menu_spacing * scale per enabled row):
 * a disabled row (fe_menu_row_enabled) is hidden (scene_node_hide (handle, 0, 15)); an enabled one shown
 * (scene_node_show (handle, 0, 15)), its highlight eased (rate ease_rate * dt) up to highlight_on when
 * selected, down to 0 when not (snap right away on the first pass), its position (x0, y, z) and scale
 * applied, tilt highlight - angle_offset, its text style (row_lit when the highlight is above
 * angle_offset, else row_dim); row 0 also places the player-count marker (row 10, 160 * scale right of the
 * row, marker_scale scaled; count_lit / count_dim). Then the spinning selection bar (row 16, angle += bar_spin * dt
 * modulo, at the selected row's y) and the player-count marker (row 17, x = 72 + 22.5 * players) follow their
 * targets (fe_marker_follow) unless snapping; the menu title (row 17, title_lit / title_dim) and the logo
 * transform. The snap flag is cleared. */
void fe_menu_update(void)
{
    f32 prev_bar[3];
    f32 prev_marker[3];
    f32 f20;
    f32 f2;
    f32 bar_y;
    s32 k;

    if (menu_rec_end == 0)
        return;
    {
        const f32 f30 = menu_consts.ease_rate, f28 = menu_consts.angle_offset, f24 = menu_consts.marker_scale;
        const f32 f26 = 0.0f, f22 = menu_consts.highlight_on;

        f20 = fe_ovl.main_menu_y0;
        bar_y = f20;
        for (k = 0; k != MENU_ROWS; k++) {
            MenuRow *row = &menu_rows[k];

            if (fe_menu_row_enabled(k) == 0) {
                scene_node_hide(row->handle, 0, 0xF);
                continue;
            }
            scene_node_show(row->handle, 0, 0xF);
            if ((u32)k == menu_sel) {
                f32 f0 = row->highlight;

                if (f0 < f22) {
                    row->highlight = f0 + f30 * tick_dt;
                    f0 = row->highlight;
                }
                if (f22 < f0) row->highlight = f22;
                else if (fe_ovl.main_menu_snap == 1) row->highlight = f22;
                bar_y = f20;
            } else {
                f32 f0 = row->highlight;

                if (f26 < f0) {
                    row->highlight = f0 - f30 * tick_dt;
                    f0 = row->highlight;
                }
                if (f0 < f26) row->highlight = f26;
                else if (fe_ovl.main_menu_snap == 1) row->highlight = f26;
            }
            row->xf.pos_y = f20;
            row->xf.pos_x = fe_ovl.main_menu_x0;
            row->xf.pos_z = fe_ovl.main_menu_z;
            mat3_scale((const f32 (*)[3])c_identity[0].m, mat_of(row), fe_ovl.main_menu_scale);
            mat3_tilt_x(row->highlight - f28, mat_of(row));
            bind_text(row, f28 < row->highlight ? menu_names.row_lit : menu_names.row_dim);
            if (k == 0) {
                MenuRow *marker = &menu_rows[ROW_COUNT_MARKER];

                f2 = fe_ovl.main_menu_scale;
                marker->highlight = row->highlight;
                marker->xf.pos_y = menu_rows[0].xf.pos_y;
                marker->xf.pos_x = menu_rows[0].xf.pos_x + 160.0f * f2;
                marker->xf.pos_z = menu_rows[0].xf.pos_z;
                marker->xf.pos_x = marker->xf.pos_x * f24;
                marker->xf.pos_y = marker->xf.pos_y * f24;
                marker->xf.pos_z = marker->xf.pos_z * f24;
                mat3_scale((const f32 (*)[3])c_identity[0].m, mat_of(marker), f2);
                mat3_tilt_x(marker->highlight - f28, mat_of(marker));
                bind_text(marker, f28 < marker->highlight ? menu_names.count_lit : menu_names.count_dim);
            }
            f20 = f20 - fe_ovl.main_menu_spacing * fe_ovl.main_menu_scale;
        }
    }
    /* selection bar: spin, then follow the selected row's y */
    {
        MenuRow *bar = &menu_rows[ROW_BAR];
        f32 f0;
        f32 z;
        f32 d;

        prev_bar[0] = bar->xf.pos_x;
        prev_bar[1] = bar->xf.pos_y;
        prev_bar[2] = bar->xf.pos_z;
        f2 = menu_consts.bar_spin;
        bar->highlight = bar->highlight + f2 * tick_dt;
        f0 = bar->highlight;
        if (f2 < f0) bar->highlight = f0 - f2;
        f2 = fe_ovl.main_menu_scale;
        z = fe_ovl.main_menu_z;
        d = fe_ovl.main_menu_depth;
        bar->xf.pos_z = d;
        bar->xf.pos_x = (fe_ovl.main_menu_x0 * d) / z + -60.0f * f2;
        bar->xf.pos_y = (bar_y * d) / z;
        if (fe_ovl.main_menu_snap == 0) fe_marker_follow(&fe_menu_state.main_menu_marker_speed_a, &bar->xf.pos_y, prev_bar[1], f2);
        mat3_scale((const f32 (*)[3])c_identity[0].m, mat_of(bar), menu_consts.bar_scale * f2);
        mat3_turn_z(bar->highlight, mat_of(bar));
        mat3_tilt_x(menu_consts.angle_offset, mat_of(bar));
    }
    /* player-count marker */
    {
        MenuRow *digits = &menu_rows[ROW_DIGITS];
        f32 z;
        f32 n;
        f32 d;
        f32 off;

        prev_marker[0] = digits->xf.pos_x;
        prev_marker[1] = digits->xf.pos_y;
        prev_marker[2] = digits->xf.pos_z;
        z = fe_ovl.main_menu_z;
        n = (f32)num_humans;
        f2 = fe_ovl.main_menu_scale;
        d = fe_ovl.main_menu_depth;
        off = (72.0f + n * 22.5f) * f2;
        digits->xf.pos_x = (fe_ovl.main_menu_x0 * d) / z + off;
        digits->xf.pos_z = d;
        digits->xf.pos_y = (fe_ovl.main_menu_y0 * d) / z;
        if (fe_ovl.main_menu_snap == 0) fe_marker_follow(&fe_menu_state.main_menu_marker_speed_b, &digits->xf.pos_x, prev_marker[0], f2);
        bind_text(digits, menu_consts.angle_offset < menu_rows[0].highlight ? menu_names.title_lit : menu_names.title_dim);
        {   /* the ROM's f26 is the bar's scale constant by now */
            f32 kk = menu_consts.bar_scale;

            /* NEW: the remastered menus draw the coin round (boot_online.c boot_menu_remaster); the ROM's x is 0.6 */
            mat3_scale_rows((const f32 (*)[3])c_identity[0].m, mat_of(digits), boot_menu_remaster ? kk : 0.6f, kk, kk);
        }
        mat3_scale(mat_of(digits), mat_of(digits), fe_ovl.main_menu_scale);
        mat3_tilt_x(menu_rows[0].highlight + menu_consts.angle_offset, mat_of(digits));
    }
    fe_ovl.main_menu_snap = 0;
}


/* ---- main-menu screen draw (UI element callback) --------------------------- */

/* the text-shadow pair of the menu text, as a struct of two words */
static void shadow_set(void)
{
    pp_text_shadow_set(text_defaults.menu_shadow_a, text_defaults.menu_shadow_b);
}

/* title_pos_calc (idx 0, the point `node`, the first view's camera, no camera output): the screen position of the point */
static void menu_pos(const f32 *node, s16 xy[2])
{
    title_pos_calc(0, node, (const f32 *)&views[0], NULL, xy);
}

/* the row's label: string table (lang_text.strings) indexed by the language column (the u16 at +0x28 of the table
 * header lang_text.header) and the row */
const u8 *boot_online_row_label(s32 row);   /* boot_online.c: the ONLINE label of row 5 (NULL: the game's own) */
static const u8 *row_label(s32 i)
{
    u32 column = bytes_be16(lang_text.header, 0x28);
    const u8 *online = boot_online_row_label(i);

    if (online != NULL)
        return online;

    return lang_table_string(lang_text.strings, (column + (u32)i) * 4u);
}

/* The digits "1" to "4" of a row's player-count marker: the text of `fmt` for the number j + 1, built in `buf` */
static void digit_text(u8 *buf, const u8 *fmt, s32 j)
{
    RdlArg args[2];

    args[0].k = 'i';
    args[0].v.i = j + 1;
    args[1].k = 0;
    args[1].v.i = 0;
    pp_text_sprintf(buf, fmt, args);
}

/* ROM: 0x803ADDA8 (the 3D main menu's text layer, called by 0x803AE1C0 when the menu is set up): title (the string
 * at +0x9C of the language table) centred at the projected position of the title row, style 13 / colour 1; per
 * enabled row whose highlight is not inside the hidden window (hidden_low, hidden_high): fade (128.0 inside the
 * fade window, else -1.0), shadow + colour (RGBA E0E0E0FF below lit_below, else colour 0x16), the label at the
 * projected row position, 35 px left; row 0 also the four player-count digits ("%d" fmt_3d, 16 px apart, from
 * the projection of the marker row - 18 px): colour 3 for digits past the connected pads
 * (main_menu_max_players), 0x16 for the current count unless a row is selected (menu_sel != 0), else 0. */
void fe_menu_draw_3d(void)
{
    u8 buf[0x30];
    s16 xy[2];
    f32 f20;
    s32 s2;
    s32 i;
    const u8 *title = lang_table_string(lang_text.strs, 0x9C);

    memset(buf, 0, sizeof buf);
    pp_text_depth_set(0.0f);
    pp_text_mode_set(0, 1);
    menu_pos(&menu_rows[ROW_SCENERY].xf.pos_x, xy);
    f20 = (f32)xy[1];
    s2 = xy[0];
    pp_font_size_set(0xD);
    pp_text_color_set(1);
    {
        s16 cx = text_center_x(title, (s16)s2);

        pp_text_draw(cx, (s16)pp_f2i_s32(f20), title);
    }
    pp_font_size_set(0xA);
    {
        const f32 f30 = menu_fade.fade_high, f28 = menu_fade.fade_low;
        const f32 f26 = menu_fade.hidden_high, f24 = menu_fade.hidden_low, f22 = -1.0f;

        for (i = 0; i != MENU_ROWS; i++) {
            const MenuRow *rec = &menu_rows[i];
            f32 f0;

            if (fe_menu_row_enabled(i) == 0)
                continue;
            f0 = rec->highlight;
            if (f24 < f0 && f0 < f26)
                continue;
            if (f28 < f0 && f0 < f30) screen_fade_set(128.0f);
            else screen_fade_set(f22);
            if (rec->highlight < menu_fade.lit_below) {
                shadow_set();
                pp_set_text_rgba(0xE0, 0xE0, 0xE0, 0xFF);
            } else {
                shadow_set();
                pp_text_color_set(0x16);
            }
            menu_pos(&rec->xf.pos_x, xy);
            f20 = (f32)xy[1];
            s2 = xy[0] - 0x23;
            pp_text_draw((s16)s2, (s16)pp_f2i_s32(f20), row_label(i));
            if (i != 0)
                continue;
            menu_pos(&menu_rows[ROW_COUNT_MARKER].xf.pos_x, xy);
            f20 = (f32)xy[1];
            s2 = xy[0] - 0x12;
            {
                s32 y = (s16)pp_f2i_s32(f20);
                s32 j;

                for (j = 0; j != 4; j++, s2 += 0x10) {
                    u32 col;
                    s16 dx;

                    digit_text(buf, menu_names.fmt_projected, j);
                    if (menu_sel != 0) col = j < (s32)fe_ovl.main_menu_max_players ? 0 : 3;
                    else if (!(j < (s32)fe_ovl.main_menu_max_players)) col = 3;
                    else col = j + 1 == num_humans ? 0x16 : 0;
                    pp_text_color_set((s32)col);
                    dx = text_center_x(buf, (s16)s2);
                    pp_text_draw(dx, (s16)y, buf);
                }
            }
        }
        screen_fade_set(f22);
        pp_text_mode_set(0, 3);
        shadow_set();
        pp_text_depth_set(f22);
    }
}

/* ROM: 0x803AE1C0 (UI element draw callback of the main menu, element arg in a0): the 3D menu's text when it is
 * set up (menu_rec_end == 1); else a flat list: title (the string at +0x9C of the language table) at (160, 10),
 * then from y = 40 every enabled row's label at x 160 (selected: colour 0x16, else RGBA E0E0E0FF), 22.5 px
 * apart; row 0 adds the digits 1..4 (fmt_flat) from x 230, 16 px apart: grey 404040FF except the current count
 * (colour 0x16 with no row selected, else black shadow one pixel down-right and E0E0E0FF). Returns 1. */
s32 fe_menu_draw(Blit *element)
{
    u8 buf[0x30];
    f32 f20;
    s32 i;
    const u8 *title;

    (void)element;
    if (menu_rec_end == 1) {
        fe_menu_draw_3d();
        return 1;
    }
    title = lang_table_string(lang_text.strs, 0x9C);
    memset(buf, 0, sizeof buf);
    pp_text_depth_set(0.0f);
    pp_text_mode_set(1, 3);
    pp_font_size_set(0xD);
    pp_text_color_set(1);
    pp_text_draw(0xA0, (s16)pp_f2i_s32(10.0f), title);
    (void)pp_text_line_height();
    pp_font_size_set(0xA);
    f20 = 40.0f;
    for (i = 0; i != MENU_ROWS; i++) {
        s32 y;

        if (fe_menu_row_enabled(i) == 0)
            continue;
        if ((u32)i == menu_sel) pp_text_color_set(0x16);
        else pp_set_text_rgba(0xE0, 0xE0, 0xE0, 0xFF);
        y = (s16)pp_f2i_s32(f20);
        pp_text_draw(0xA0, (s16)y, row_label(i));
        if (i == 0) {
            s32 x = 0xE6;
            s32 j;

            for (j = 0; j != 4; j++, x += 0x10) {
                digit_text(buf, menu_names.fmt_flat, j);
                if (menu_sel == 0) {
                    if (j + 1 == num_humans) pp_text_color_set(0x16);
                    else pp_set_text_rgba(0x40, 0x40, 0x40, 0xFF);
                } else if (j + 1 == num_humans) {
                    s32 sy = (s16)pp_f2i_s32(f20 + 1.0f);

                    pp_set_text_rgba(0, 0, 0, 0xFF);
                    pp_text_draw((s16)(x + 1), (s16)sy, buf);
                    pp_set_text_rgba(0xE0, 0xE0, 0xE0, 0xFF);
                } else {
                    pp_set_text_rgba(0x40, 0x40, 0x40, 0xFF);
                }
                pp_text_draw((s16)x, (s16)y, buf);
            }
        }
        f20 = f20 + 22.5f;
    }
    screen_fade_set(-1.0f);
    pp_text_mode_set(0, 3);
    shadow_set();
    pp_text_depth_set(-1.0f);
    return 1;
}

/* ROM: 0x800A6244 title_pos_calc: native, in title_pos_calc.c */

/* ROM: 0x8008E398 (main image, "sign_extend_call": 0x8008E26C (a0, a1, (s16)a2, a3), returning its v0, the
 * object-create wrapper the main menu's row set-up stores the handle of) runs the merged registry's port,
 * game/math/sign_extend_call.c (registry ret 'i'). */
