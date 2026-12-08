/*
 * fe10_ptrec — the RECORDS and TOTALS screen (front-end state 0x2000).
 *
 * fe_rec_screen is the per-frame handler: it runs the set-up (fe_rec_setup), reads the pad, moves between pages and rows (fe_rec_page, fe_rec_rows, fe_rec_page_kind), handles the records input including delete
 * (profile_progress_erase) and the profile check, counts the notes on the pak (fe_rec_pak_counts), draws (fe_rec_draw, fe_rec_records_draw) and leaves (fe_rec_leave).
 *
 * ROM: 0x80394058 (1292 bytes)  fe_rec_screen
 * ROM: 0x80393B3C (1308 bytes)  fe_rec_setup
 * ROM: 0x8039338C (1960 bytes)  fe_rec_records_input
 * ROM: 0x803932E4 (168 bytes)  fe_rec_leave
 * ROM: 0x803931C0 (276 bytes)  fe_rec_page
 * ROM: 0x803930B8 (264 bytes)  fe_rec_pak_counts
 * ROM: 0x80393004 (180 bytes)  fe_rec_rows
 * ROM: 0x80392F28 (220 bytes)  fe_rec_page_kind
 * ROM: 0x803923B0 (2936 bytes)  fe_rec_draw
 * ROM: 0x803915E8 (3528 bytes)  fe_rec_records_draw
 *
 * Native: the screen's rows are records_rows (ScreenRow: the row kind, the scene node, the tilt angle, the node's matrix and position, the alpha), the row flags are
 * records_row_enabled / records_row_visible and records_totals_enabled / records_totals_visible, the note list is the pak list (ghost_refs_a is its head; a note is a
 * ProfileRef, its ProfileSlot holds the links, the note handle and the profile's data), and every constant the screen reads from the overlay's data is a named global of the model (records_*). The scene-node, matrix, sound and text callees are
 * called directly, as are the profile and pak callees (profile_load, profile_progress_erase, stats_totals_accumulate, records_merge_player, pak_note_image_release),
 * the box and multi-blit creation (ui_box_create, NewMultiBlit) and scene_node_create (through sign_extend_call). The colour words and the texture-id out words are locals.
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "native/lang_table.h"

void pp_pak_note_image_release(ProfileRef *ref);
void pp_records_merge_player(const ProfileRef *handle);
s32 pp_profile_load(ProfileRef *h);
s32 pp_profile_progress_erase(ProfileRef *arg0);
void stats_totals_accumulate(const ProfileRef *handle);
void ui_box_release(UiBox *box);   /* audio/ui_box_release.c */

/* the callees: the native functions of their files */
void scene_node_show(s32 node, s32 mode, u32 views);
void scene_node_hide(s32 node, s32 mode, u32 views);
void scene_node_color_set(s16 index, const u32 *color);
void scene_node_release_one(s16 index);
void mat3_scale(const f32 (*src)[3], f32 (*dst)[3], f32 scale);
void mat3_tilt_x(f32 angle, f32 (*uv)[3]);
void mat3_turn_z(f32 angle, f32 (*uv)[3]);
void RemoveBlit(Blit *blit);
void records_tables_clear(void);
void pp_scene_node_tex_set(s16 node_index, NlTexture *tex, s32 word);
UiBox *pp_ui_box_create(s32 x1, s32 y1, s32 x2, s32 y2, s32 style, s32 anim, s32 anim_id, s32 own);
Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);
void *pp_MBOX_FindTexture_Err(const char *name, s16 *out, s8 lo, s8 hi, s32 err);
s32 pp_res_record_find_by_name(const u8 *name, s8 first, s8 last, s8 complain);
s32 pp_sign_extend_call(s32 id, Xform *object, s32 index, u32 flags);
void menu_input_sound_leftright(s32 arg0);
void menu_input_sound_updown(s32 arg0);
void pp_menu_input_sound_play(s32 arg0);
void pp_set_next_game_state(s32 arg0);
void pp_view_frame_quads_create(void);
void view_frame_quads_free(void);
void pp_view_records_reset_all(void);
void pp_pak_file_active_set(PakNoteHandle *handle, s32 active);
s8 pp_pak_enabled_get(s32 port);
s8 pp_pak_state_byte5_get(s32 port);
s8 pp_pak_state_byte6_get(s32 port);
u8 *pp_text_strcpy(u8 *destination, const u8 *source);

void fe_rec_draw(void);
void fe_rec_records_draw(void);
int records_online_page_input(void);   /* records_online.c (NEW) */
int records_online_open(void);
int records_link_has_host(void);   /* records_link.c (NEW) */

/* the rows of the records_rows table by their role */
enum {
    ROW_PAGE_FIRST = 0,        /* rows 0..10: the records page's rows (the notes' rows are 3..10) */
    ROW_PAGE_COUNT = 11,
    ROW_TOTALS_FIRST = 11,     /* rows 11, 12: the two totals rows */
    ROW_DIALOG = 12,           /* the records page's dialog row */
    ROW_CONFIRM = 13,          /* the confirm marker of the selected record row */
    ROW_VALUE_RECORDS = 14,    /* the value row beside the controller row of the records page */
    ROW_TOTALS_VALUE_A = 15,   /* the value rows beside the two totals rows */
    ROW_TOTALS_VALUE_B = 16,
    ROW_TITLE = 17,            /* the heading and its tabs */
    ROW_HEADING = 18,
    ROW_LABEL_A = 19,
    ROW_LABEL_B = 20,
    ROW_LABEL_C = 21,
    ROW_LABEL_D = 22,
    ROW_COUNT = 23
};
#define NO_NODE (-1)
#define SOUND_ROW_KINDS 0x42000u   /* the scene-node flags of the rows whose kind is one of the selectable ones */

/* ---- shared pieces ------------------------------------------------------------------------------- */
static ScreenRow *row_at(s32 i) { return &ARRAY_AT(records_rows, i); }
static s16 node_of(const ScreenRow *r) { return (s16)r->node; }

/* the identity matrix (the ROM's c_identity: 1 0 0 / 0 1 0 / 0 0 1) */
static const f32 identity[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };

/* the identity matrix into a row's matrix */
static void identity_set(f32 *mat) { memcpy(mat, identity, sizeof identity); }
static f32 (*mat_rows(f32 *mat))[3] { return (f32 (*)[3])mat; }
static const f32 (*identity_rows(void))[3] { return identity; }

static s32 lang_index(void) { return (s8)(lang.language - 1); }

/* a texture of the loaded banks by its name; the id goes to a local */
static void *texture_find(const u8 *name)
{
    s16 id;

    return pp_MBOX_FindTexture_Err((const char *)name, &id, 0, (s8)lang_index(), 1);
}
static void node_texture_set(const ScreenRow *r, void *texture)
{
    pp_scene_node_tex_set(node_of(r), (NlTexture *)texture, -1);
}

/* IDO float -> unsigned (truncate) stored as a byte */
static u8 f2a(f32 v) { return pp_f2i_u8(v); }

/* the alpha of a row at y: hidden outside [top - h, bot + h] (h = row height x scale), a 255 ramp over one row height at each edge */
static void alpha_of(ScreenRow *r, f32 y)
{
    f32 top = ytop;
    f32 h = rowh * records_scale;
    f32 bot;

    if (top + h < y) {
        r->alpha = 0;
        return;
    }
    bot = ybot;
    if (y < bot - h) {
        r->alpha = 0;
        return;
    }
    if (top < y) {
        r->alpha = f2a(255.0f - ((y - top) * 255.0f) / h);
        return;
    }
    if (y < bot) {
        r->alpha = f2a(255.0f - ((bot - y) * 255.0f) / h);
        return;
    }
    r->alpha = 0xFF;
}

/* the speed follows |cur - y| x 60 (x scale: the title, not the rows) / 10, clamped to [180, 540] x scale */
static f32 speed_follow(f32 *speed, f32 d, f32 sc, int scaled)
{
    f32 current = *speed;
    f32 distance = fabsf(d);
    f32 m = scaled ? ((distance * 60.0f) * sc) / 10.0f : (distance * 60.0f) / 10.0f;

    if (current < m) {
        f32 hi = 540.0f * sc, lo = 180.0f * sc;

        *speed = m;
        current = *speed;
        if (current < hi)
            *speed = current;
        else
            *speed = hi;
        current = *speed;
        if (lo < current)
            *speed = current;
        else
            *speed = lo;
        current = *speed;
    }
    return current;
}

/* the heading's y moves to `target` at the title speed (else: speed = 180 x scale) */
static void title_follow(f32 target, f32 sc)
{
    ScreenRow *title = row_at(ROW_HEADING);
    f32 y = title->pos[1];
    f32 speed = speed_follow(&vhdr, y - target, sc, 1);

    if (target + speed * tick_dt < y) {
        title->pos[1] = target + speed * tick_dt;
        return;
    }
    if (y < target - speed * tick_dt) {
        title->pos[1] = target - speed * tick_dt;
        return;
    }
    vhdr = 180.0f * sc;
}

/* a row's y moves to `target` at the row speed; returns 1 when it moved */
static int row_follow(ScreenRow *r, f32 target, f32 sc)
{
    f32 y = r->pos[1];
    f32 speed = speed_follow(&vrow, y - target, sc, 0);

    if (target + speed * tick_dt < y) {
        r->pos[1] = target + speed * tick_dt;
        return 1;
    }
    if (y < target - speed * tick_dt) {
        r->pos[1] = target - speed * tick_dt;
        return 1;
    }
    return 0;
}

/* the tilt angle moves towards lim (up when up != 0) by step x dt; snap: lim at once */
static void tilt_to(f32 *angle, int up, f32 lim, f32 step)
{
    f32 current = *angle;

    if (up) {
        if (current < lim) {
            *angle = current + step * tick_dt;
            current = *angle;
        }
        if (lim < current)
            *angle = lim;
    } else {
        if (lim < current) {
            *angle = current - step * tick_dt;
            current = *angle;
        }
        if (current < lim)
            *angle = lim;
    }
    if ((s32)records_snap != 0)
        *angle = lim;
}

/* model shown or hidden */
static void node_show(s32 node, int on)
{
    if (on)
        scene_node_show(node, 0, 15);
    else
        scene_node_hide(node, 1, 15);
}

/* a node of the player list (the list head is ghost_refs_a: first / last): a ProfileRef, whose slot holds the links (link, left), the note handle and the
 * profile's data (ghost_note_create_port puts them there) */
static ProfileRef *note_first(void) { return (ProfileRef *)ghost_refs_a.first; }
static ProfileRef *note_last(void) { return (ProfileRef *)ghost_refs_a.last; }
static ProfileRef *note_selected(void) { return (ProfileRef *)note; }
static void note_select(ProfileRef *n) { note = n; }

/* the controller (pak port) a node's note is on */
static s32 note_port(const ProfileRef *n) { return n->slot->note->note->port; }
/* the neighbour of a node in the list: previous (backwards) or next */
static ProfileRef *note_link(const ProfileRef *n, int backwards) { return backwards ? n->slot->left : n->slot->link; }

/* the selected note steps along the list to the next node of the shown controller; returns the node (0: none) */
static ProfileRef *walk(int backwards)
{
    ProfileRef *selected = note_selected();
    ProfileRef *t;

    if (selected == NULL)
        return NULL;
    t = note_link(selected, backwards);
    for (;;) {
        note_select(t);
        if (t == NULL)
            return NULL;
        if ((s32)ctl == note_port(t))
            return t;
        t = note_link(t, backwards);
    }
}
/* none found: from the list end (last for backwards, first otherwise) */
static ProfileRef *walk_wrap(int from_last, int backwards)
{
    ProfileRef *t = from_last ? note_last() : note_first();

    note_select(t);
    if (t == NULL)
        return NULL;
    if ((s32)ctl == note_port(t))
        return t;
    for (;;) {
        t = note_link(t, backwards);
        note_select(t);
        if (t == NULL)
            return NULL;
        if ((s32)ctl != note_port(t))
            continue;
        return t;
    }
}

/* the repeat word's step: 0x1000 -1, 0x2000 +1, else 0 */
static s32 step_dir(u32 w) { return (w & 0x1000) ? -1 : (s32)(s8)((w & 0x2000) ? 1 : 0); }

/* the per-kind stat index (the words of the overlay that the pak screen calls port_status) and the table of the stats a kind offers */
static u32 *stat_index(u32 kind_value) { return &ARRAY_AT(fe_ovl_pak_screen, kind_value).port_status; }
static s8 stat_enabled(u32 kind_value, s32 i) { return ARRAY_AT(records_stat_enabled, (s32)(kind_value * 13u) + i); }

/* a stat index stepped by d until the stat is offered, wrapping 0..12 (negative -> 12) */
static void stat_cycle(u32 kind_value, s32 d)
{
    u32 *index = stat_index(kind_value);
    s32 value = (s32)*index;

    do {
        s32 next = (s32)((u32)value + (u32)d);

        *index = (u32)next;
        value = next;
        if (next < 0) {
            *index = 12;
            value = 12;
        }
        if (!(value < 13)) {
            *index = 0;
            value = 0;
        }
    } while (stat_enabled(kind_value, value) == 0);
}

/* ROM: 0x80392F28 */
void fe_rec_page_kind(void)
{
    s32 selected_track = track;
    s32 i;

    if (selected_track < 12)
        kind = 0;
    else if (selected_track < 20)
        kind = 1;
    else if (selected_track < 24)
        kind = 2;
    else if (selected_track < 25)
        kind = 3;
    else if (selected_track < 29) {
        kind = 4;
        records_arena = (s8)(selected_track - 0x19);
    } else
        kind = 5;
    for (i = 0; i < 2; i++) {
        records_totals_enabled[i] = 1;
        records_totals_visible[i] = 1;
    }
}

/* ROM: 0x80393004 */
void fe_rec_rows(void)
{
    s32 count;
    s32 count_m1;
    s32 count_m2;
    s32 count_m3;
    s32 i;

    records_row_enabled[0] = 1;
    records_row_visible[0] = 1;
    records_row_enabled[1] = 1;
    records_row_visible[1] = 1;
    records_row_enabled[2] = 0;
    count = (s32)ARRAY_AT(pak_port_notes, ctl).port_note_count;
    records_row_visible[2] = count < 1;
    count_m1 = (s32)((u32)count - 1);
    count_m2 = (s32)((u32)count - 2);
    count_m3 = (s32)((u32)count - 3);
    for (i = 0; i != 8; i += 4) {
        records_row_enabled[i + 6] = i < count_m3;
        records_row_visible[i + 6] = i < count_m3;
        records_row_enabled[i + 5] = i < count_m2;
        records_row_visible[i + 5] = i < count_m2;
        records_row_enabled[i + 4] = i < count_m1;
        records_row_visible[i + 4] = i < count_m1;
        records_row_enabled[i + 3] = i < count;
        records_row_visible[i + 3] = i < count;
    }
}

/* ROM: 0x803930B8 */
void fe_rec_pak_counts(void)
{
    s32 port;

    for (port = 0; port != 4; port++) {
        u32 *count = &ARRAY_AT(pak_port_notes, port).port_note_count;
        const ProfileRef *n;

        if (ARRAY_AT(pads, port).connected == 0) {
            *count = (u32)-4;
            continue;
        }
        if (pp_pak_enabled_get(port) == 0) {
            *count = (u32)-1;
            continue;
        }
        if (pp_pak_state_byte5_get(port) != 0) {
            *count = (u32)-2;
            continue;
        }
        if (pp_pak_state_byte6_get(port) != 0) {
            *count = (u32)-3;
            continue;
        }
        *count = 0;
        for (n = note_first(); n != NULL; n = n->slot->link) {
            if (port == note_port(n))
                *count = *count + 1;
        }
    }
}

/* ROM: 0x803931C0 */
void fe_rec_page(s32 page)
{
    records_page = (u32)page;
    if (page == 0) {
        fe_rec_pak_counts();
        fe_rec_rows();
        dlg_a = 0;
        dlg_c = 0;
        dlg_b = 0;
        records_confirm = 0;
    } else if (page == 1) {
        if (note == NULL && !(track < 0x1D)) {
            u32 stat_kind = kind;
            u32 *index = stat_index(stat_kind);
            s32 value;

            track = 0;
            value = (s32)*index;
            if (stat_enabled(stat_kind, value) == 0) {
                do {
                    s32 next = value + 1;

                    *index = (u32)next;
                    value = next;
                    if (!(next < 13)) {
                        *index = 0;
                        value = 0;
                    }
                } while (stat_enabled(stat_kind, value) == 0);
            }
        }
        fe_rec_page_kind();
    }
    records_snap = 1;
}

/* ROM: 0x803932E4 */
void fe_rec_leave(void)
{
    s32 i;

    for (i = 0; i != ROW_COUNT; i++) {
        ScreenRow *r = row_at(i);

        if (r->node == NO_NODE)
            continue;
        scene_node_release_one((s16)r->node);
        r->node = NO_NODE;
    }
    records_setup_done = 0;
    if (records_box != NULL) {
        ui_box_release(records_box);
        records_box = NULL;
    }
    if (records_blit != NULL) {
        RemoveBlit(records_blit);
        records_blit = NULL;
    }
    view_frame_quads_free();
    records_entered = 0;
}

/* ROM: 0x80393B3C */
/* x / y / z of a position stored, each reloaded and multiplied by 1.0f, as the ROM */
static void position_set(f32 *pos, f32 x, f32 y, f32 z)
{
    pos[1] = y;
    pos[0] = x;
    pos[2] = z;
    pos[0] = pos[0] * 1.0f;
    pos[1] = pos[1] * 1.0f;
    pos[2] = pos[2] * 1.0f;
}

void fe_rec_setup(void)
{
    u32 colour;
    f32 tilt;
    f32 y;
    f32 depth;
    s32 i;

    curr = 0;
    note_select(NULL);
    fe_rec_page(0);
    pp_view_frame_quads_create();
    colour = records_node_colour;
    for (i = 0; i != ROW_COUNT; i++) {
        ScreenRow *r = row_at(i);
        s32 record;
        u32 flags;
        s32 h;

        if (r->node != NO_NODE)
            continue;
        identity_set(r->mat);
        record = pp_res_record_find_by_name(ARRAY_AT(records_row_names, r->kind), 0, (s8)lang_index(), 1);
        flags = r->kind == 0 || r->kind == 1 || r->kind == 2 || r->kind == 7 || r->kind == 8 || r->kind == 9 || r->kind == 10 || r->kind == 11
                    ? SOUND_ROW_KINDS : 0;
        h = pp_sign_extend_call(record, (Xform *)r->mat, -1, flags);
        r->node = h;
        scene_node_color_set((s16)h, &colour);
        scene_node_hide(r->node, 1, 15);
        scene_node_show(r->node, 0, 15);
    }
    node_texture_set(row_at(ROW_TITLE), texture_find(records_tex_title));
    identity_set(row_at(ROW_TITLE)->mat);
    tilt = records_setup_tilt;
    mat3_tilt_x(tilt, mat_rows(row_at(ROW_TITLE)->mat));
    position_set(row_at(ROW_TITLE)->pos, 0.0f, 115.0f, 200.0f);
    node_texture_set(row_at(ROW_HEADING), texture_find(records_tex_heading));
    node_texture_set(row_at(ROW_LABEL_A), texture_find(records_tex_label));
    identity_set(row_at(ROW_LABEL_A)->mat);
    mat3_tilt_x(tilt, mat_rows(row_at(ROW_LABEL_A)->mat));
    y = records_setup_y;
    depth = 100.0f;
    row_at(ROW_LABEL_A)->pos[1] = y;
    row_at(ROW_LABEL_A)->pos[2] = depth;
    row_at(ROW_LABEL_A)->pos[0] = records_setup_x_a;
    mat3_scale(mat_rows(row_at(ROW_LABEL_A)->mat), mat_rows(row_at(ROW_LABEL_A)->mat), 0.5f);
    identity_set(row_at(ROW_LABEL_B)->mat);
    mat3_tilt_x(tilt, mat_rows(row_at(ROW_LABEL_B)->mat));
    mat3_turn_z(records_setup_turn, mat_rows(row_at(ROW_LABEL_B)->mat));
    row_at(ROW_LABEL_B)->pos[1] = y;
    row_at(ROW_LABEL_B)->pos[2] = depth;
    row_at(ROW_LABEL_B)->pos[0] = records_setup_x_b;
    node_texture_set(row_at(ROW_LABEL_C), texture_find(records_tex_label_c));
    identity_set(row_at(ROW_LABEL_C)->mat);
    mat3_tilt_x(tilt, mat_rows(row_at(ROW_LABEL_C)->mat));
    position_set(row_at(ROW_LABEL_C)->pos, records_setup_x_c, y, depth);
    mat3_scale(mat_rows(row_at(ROW_LABEL_C)->mat), mat_rows(row_at(ROW_LABEL_C)->mat), 0.5f);
    identity_set(row_at(ROW_LABEL_D)->mat);
    mat3_tilt_x(tilt, mat_rows(row_at(ROW_LABEL_D)->mat));
    position_set(row_at(ROW_LABEL_D)->pos, records_setup_x_d, y, depth);
    records_setup_done = 1;
    records_snap = 1;
    pp_view_records_reset_all();
    records_box = pp_ui_box_create(-0x14, 0, -0xA, 0xA, 0xC0, 0, 0, 0);
    records_blit = pp_NewMultiBlit(0, 0, &records_blit_desc, 1);
    dlg_a = 0;
    dlg_c = 0;
    dlg_b = 0;
    records_confirm = 0;
    records_entered = 1;
}

/* the records and totals of every profile (the default cars' and every note's on the paks) into the tables: the record pages of the
 * page's first row; 0 when a profile does not load */
static int all_records_load(void)
{
    s32 i;
    ProfileRef *n;

    records_tables_clear();
    for (i = 0; i != 4; i++) {
        stats_totals_accumulate(&default_car[i]);
        pp_records_merge_player(&default_car[i]);
    }
    for (n = note_first(); n != NULL; n = n->slot->link) {
        if (n->slot->next != NULL) {           /* the profile's data is loaded */
            stats_totals_accumulate(n);
            pp_records_merge_player(n);
        } else {
            if (pp_profile_load(n) == 0)
                return 0;
            stats_totals_accumulate(n);
            pp_records_merge_player(n);
            pp_pak_note_image_release(n);
        }
    }
    return 1;
}

/* ROM: 0x8039338C */
/* the records page's row selection moves to the row above (or wraps) until an enabled one is found; the note follows the row */
static s32 row_step_back_no_move(s32 row)
{
    do {
        s32 previous = (s32)((u32)row - 1);

        curr = previous;
        row = previous;
        if (previous < 0) {
            curr = 10;
            row = 10;
        }
        if (!(row < 3) && row < 11) {
            if (ARRAY_AT(records_row_enabled, row) == 1) {
                if (walk(1) == NULL)
                    note_select(note_last());
                break;
            }
        }
        note_select(NULL);
    } while (ARRAY_AT(records_row_enabled, row) == 0);
    return row;
}

void fe_rec_records_input(void)
{
    s32 row = curr;
    u32 edge;

    if (ARRAY_AT(records_row_enabled, row) == 0) {
        records_confirm = 0;
        row = row_step_back_no_move(row);
    }
    do {
        if (dlg_c == 1)
            break;
        if (dlg_a == 1) {
            u32 w = any_repeat;

            if (w & 0x3000) {
                menu_input_sound_leftright((s32)w);
                dlg_b = dlg_b == 0;
            }
            break;
        }
        if (row == 1 && (any_cur & 0x3000)) {
            u32 w = any_repeat;

            if (w & 0x1000) {
                menu_input_sound_leftright((s32)w);
                ctl = (s8)(ctl - 1);
                if (ctl < 0)
                    ctl = 3;
            } else if (w & 0x2000) {
                menu_input_sound_leftright((s32)w);
                ctl = (s8)(ctl + 1);
                if (!(ctl < 4))
                    ctl = 0;
            }
            fe_rec_rows();
            records_snap = 1;
            break;
        }
        if (!(row < 3) && row < 12 && (any_cur & 0x3000)) {
            if (any_edge & 0x3000) {
                menu_input_sound_leftright((s32)any_repeat);
                records_confirm = records_confirm == 0;
            }
            break;
        }
        {
            u32 w = any_repeat;

            if (w & 0x400) {
                menu_input_sound_updown((s32)w);
                records_confirm = 0;
                row = curr;
                do {
                    s32 row_up;

                    if (row == 3 && ARRAY_AT(records_row_enabled, row) == 1) {
                        if (walk(1) != NULL)
                            break;
                    }
                    row_up = (s32)((u32)row - 1);
                    curr = row_up;
                    row = row_up;
                    if (row_up < 0) {
                        curr = 10;
                        row = 10;
                    }
                    if (!(row < 3) && row < 11) {
                        if (ARRAY_AT(records_row_enabled, row) == 1) {
                            if (walk(1) == NULL)
                                walk_wrap(1, 1);
                            break;
                        }
                    }
                    note_select(NULL);
                } while (ARRAY_AT(records_row_enabled, row) == 0);
            } else if (w & 0x800) {
                menu_input_sound_updown((s32)w);
                records_confirm = 0;
                row = curr;
                do {
                    s32 row_down;

                    if (row == 10 && ARRAY_AT(records_row_enabled, row) == 1) {
                        if (walk(0) != NULL)
                            break;
                    }
                    row_down = (s32)((u32)row + 1);
                    curr = row_down;
                    row = row_down;
                    if (!(row_down < 11)) {
                        curr = 0;
                        row = 0;
                    }
                    if (!(row < 3) && row < 11) {
                        if (ARRAY_AT(records_row_enabled, row) == 1) {
                            if (walk(0) == NULL)
                                walk_wrap(0, 0);
                            break;
                        }
                    }
                    note_select(NULL);
                } while (ARRAY_AT(records_row_enabled, row) == 0);
            }
        }
    } while (0);

    edge = any_edge;
    if (edge & 2) {
        if (records_confirm == 1) {
            pp_menu_input_sound_play((s32)edge);
            if (dlg_c == 1) {
                dlg_c = 0;
                return;
            }
            if (dlg_a == 1) {
                if (dlg_b == 1) {
                    ProfileRef *selected = note_selected();

                    if (selected != NULL) {
                        if (pp_profile_progress_erase(selected) != 0)
                            dlg_c = 1;
                    } else {
                        s32 i;

                        for (i = 0; i != 4; i++)
                            pp_profile_progress_erase(&default_car[i]);
                        dlg_c = 1;
                    }
                }
                dlg_a = 0;
                return;
            }
            {
                ProfileRef *selected = note_selected();

                if (selected != NULL)
                    pp_text_strcpy(records_dialog_text, selected->slot->name);
                else
                    pp_text_strcpy(records_dialog_text, lang_table_string(lang_text.strs, 0x2C4));
            }
            dlg_a = 1;
            dlg_b = 0;
            return;
        }
        row = curr;
        if (row != 0 && (row < 3 || !(row < 11)))
            return;
        pp_menu_input_sound_play((s32)edge);
        {
            ProfileRef *selected = note_selected();

            if (selected != NULL) {
                if (pp_profile_load(selected) == 0)
                    return;
                pp_pak_file_active_set(note_selected()->slot->note, 1);
                fe_rec_page(1);
                return;
            }
        }
        if (!all_records_load())
            return;
        fe_rec_page(1);
        return;
    }
    if (edge & 5) {
        pp_menu_input_sound_play((s32)edge);
        if (dlg_c == 1) {
            dlg_c = 0;
            return;
        }
        if (dlg_a == 1) {
            dlg_a = 0;
            return;
        }
        fe_rec_leave();
        pp_set_next_game_state(0x10);
    }
}

/* ROM: 0x80394058 */
void fe_rec_screen(void)
{
    if (records_entered == 0) {
        fe_rec_setup();
        /* NEW: with a records host (the web build's online page) RECORDS opens on the online board, over every record's pages
         * (records_online.c); R shows the pak's */
        if (records_link_has_host() && all_records_load()) {
            fe_rec_page(1);
            records_online_open();
        }
    }
    fe_rec_pak_counts();
    fe_rec_rows();
    if (!((s32)ARRAY_AT(pak_port_notes, ctl).port_note_count > 0)) {
        if (note != NULL)
            fe_rec_page(0);
        note_select(NULL);
    }
    if (abort_flag != 0) {
        fe_rec_leave();
        pp_set_next_game_state(0x10);
        fe_rec_draw();
        return;
    }
    if (records_page == 0) {
        fe_rec_records_input();
        fe_rec_draw();
        return;
    }
    if (records_page != 1) {
        fe_rec_draw();
        return;
    }
    if (records_online_page_input()) {   /* NEW: the online boards (records_online.c); 0 with no host installed */
        fe_rec_draw();
        return;
    }
    if (any_cur & 0x3000) {
        u32 repeat = any_repeat;

        if (curt == 0) {
            s32 dir = step_dir(repeat);

            if (dir != 0) {
                ProfileRef *selected;
                s32 value;
                s32 lim;

                menu_input_sound_leftright((s32)repeat);
                selected = note_selected();
                value = track;
                lim = selected == NULL ? 0x1C : 0x1D;
                do {
                    track = (s8)(value + dir);
                    value = track;
                    if (value < 0) {
                        track = (s8)lim;
                        value = track;
                    }
                    if (lim < value) {
                        track = 0;
                        value = track;
                    }
                } while (ARRAY_AT(records_track_enabled, value) == 0);
                fe_rec_page_kind();
            }
        } else {
            s32 stat_dir = step_dir(repeat);

            if (stat_dir != 0) {
                menu_input_sound_leftright((s32)repeat);
                stat_cycle(kind, stat_dir);
                fe_rec_page_kind();
            }
        }
    } else {
        u32 repeat = any_repeat;

        if (repeat & 0x400) {
            s32 row;

            menu_input_sound_updown((s32)repeat);
            row = (s32)curt;
            do {
                s32 row_prev = (s32)((u32)row - 1);

                curt = (u32)row_prev;
                row = row_prev;
                if (row_prev < 0) {
                    curt = 1;
                    row = 1;
                }
            } while (ARRAY_AT(records_totals_enabled, row) == 0);
        } else if (repeat & 0x800) {
            s32 row;

            menu_input_sound_updown((s32)repeat);
            row = (s32)curt;
            do {
                s32 row_next = (s32)((u32)row + 1);

                curt = (u32)row_next;
                row = row_next;
                if (!(row_next < 2)) {
                    curt = 0;
                    row = 0;
                }
            } while (ARRAY_AT(records_totals_enabled, row) == 0);
        }
    }
    {
        u32 stat_kind = kind;
        u32 *index = stat_index(stat_kind);
        s32 value = (s32)*index;
        s32 row = (s32)curt;
        s32 stat_ok = stat_enabled(stat_kind, value);
        s32 totals_ok = ARRAY_AT(records_totals_enabled, row);

        if (stat_ok == 0) {
            do {
                s32 stat_next = value + 1;

                *index = (u32)stat_next;
                value = stat_next;
                if (!(stat_next < 13)) {
                    *index = 0;
                    value = 0;
                }
            } while (stat_enabled(stat_kind, value) == 0);
        }
        if (totals_ok == 0) {
            do {
                s32 row_prev = (s32)((u32)row - 1);

                curt = (u32)row_prev;
                row = row_prev;
                if (row_prev < 0) {
                    curt = 1;
                    row = 1;
                }
            } while (ARRAY_AT(records_totals_enabled, row) == 0);
        }
    }
    {
        u32 edge = any_edge;

        if (edge & 7) {
            pp_menu_input_sound_play((s32)edge);
            fe_rec_page(0);
            if (note_selected() != NULL) {
                pp_pak_file_active_set(note_selected()->slot->note, 0);
                pp_pak_note_image_release(note_selected());
            }
        }
    }
    fe_rec_draw();
}

/* ROM: 0x803923B0 / 0x803915E8 common: the title matrix */
/* Walks the rows' visible flags for the title: the count of visible rows and of those before the cursor place the title's y; the heading row follows its
 * turn (turn: the angle advances by turn x dt and wraps at turn) and its matrix is reset, its position is set from the screen's depth and base. Returns the y of
 * the first row (through *ytop) and the number of visible rows before the cursor, as a float (through *before); `pos` receives the heading's position as it was. */
static void title_block(const s8 *flags, s32 nrows, s32 cursor, f32 *pos, f32 turn, f32 *first_y, f32 *before)
{
    s32 shown = 0;
    s32 passed = 0;
    s32 i;
    f32 gaps;
    f32 rows_height;
    f32 scaled_height;
    f32 window;
    f32 y;
    f32 before_f;
    ScreenRow *title = row_at(ROW_HEADING);
    f32 angle;
    f32 depth;
    f32 view_depth;
    f32 x0;
    f32 m;
    f32 yy;

    for (i = 0; i != nrows; i++) {
        if (flags[i] == 0)
            continue;
        shown++;
        if (i < cursor)
            passed++;
    }
    gaps = (f32)(shown - 1);
    rows_height = gaps * rowh;
    window = ytop - ybot;
    scaled_height = rows_height * records_scale;
    if (window < scaled_height) {
        before_f = (f32)passed;
        y = ytop - (before_f * window) / gaps;
    } else {
        before_f = (f32)passed;
        y = ytop - (before_f * rowh) * records_scale;
    }
    pos[0] = title->pos[0];
    pos[1] = title->pos[1];
    pos[2] = title->pos[2];
    title->angle = title->angle + turn * tick_dt;
    angle = title->angle;
    if (turn < angle)
        title->angle = angle - turn;
    identity_set(title->mat);
    depth = records_title_depth;
    view_depth = records_view_depth;
    x0 = xbase * depth;
    title->pos[2] = depth;
    m = -165.0f * records_scale;
    yy = y * depth;
    title->pos[0] = x0 / view_depth + m;
    title->pos[1] = yy / view_depth;
    *first_y = y;
    *before = before_f;
}

/* the heading's matrix after the follow: the turn about z, the tilt about x, the scale; returns the tilt */
static f32 title_matrix(f32 tilt, f32 scale_factor)
{
    ScreenRow *title = row_at(ROW_HEADING);
    f32 matrix_scale;

    mat3_turn_z(title->angle, mat_rows(title->mat));
    mat3_tilt_x(tilt, mat_rows(title->mat));
    matrix_scale = records_scale * scale_factor;
    mat3_scale(mat_rows(title->mat), mat_rows(title->mat), matrix_scale);
    return tilt;
}

/* a value row r placed next to row `row` at x offset xoff x scale: matrix, texture, colour, shown */
static void value_row(u32 *colour, const ScreenRow *row, ScreenRow *r, f32 xoff, f32 lim, void *texture, s8 shown)
{
    f32 scale = records_scale;
    u8 alpha;

    r->pos[0] = xoff * scale + xbase;
    r->pos[1] = row->pos[1];
    r->pos[2] = row->pos[2];
    r->angle = row->angle;
    mat3_scale(identity_rows(), mat_rows(r->mat), scale);
    mat3_tilt_x(r->angle - lim, mat_rows(r->mat));
    node_texture_set(r, texture);
    alpha = row->alpha;
    r->alpha = alpha;
    scene_node_color_set(node_of(r), colour);
    node_show(r->node, shown != 0 && row->alpha != 0);
}

/* one row's texture, colour and visibility (the alpha goes into the colour word's low byte); returns the texture */
static void *row_text(u32 *colour, ScreenRow *row, f32 lim, const u8 *name_hi, const u8 *name_lo, s8 shown)
{
    void *texture = lim < row->angle ? texture_find(name_hi) : texture_find(name_lo);
    u8 alpha;

    node_texture_set(row, texture);
    alpha_of(row, row->pos[1]);
    if (shown == 0)
        row->alpha = 0;
    alpha = row->alpha;
    *colour = (*colour & ~0xFFu) | alpha;
    scene_node_color_set(node_of(row), colour);
    node_show(row->node, shown != 0 && row->alpha != 0);
    return texture;
}

/* ROM: 0x803923B0 */
void fe_rec_draw(void)
{
    u32 colour;
    f32 pos[3];
    f32 first_y;
    f32 before;
    f32 tilt;
    f32 row_y;
    f32 tilt_step;
    f32 lim;
    u8 settled = 1;
    s32 i;
    s32 row_no;

    if (records_setup_done == 0)
        return;
    if (records_page == 0) {
        fe_rec_records_draw();
        return;
    }
    if (records_page != 1)
        return;
    colour = totals_rows_colour;
    title_block(records_totals_visible, 2, (s32)curt, pos, records_totals_title_turn, &first_y, &before);
    if (records_snap == 0)
        title_follow(pos[1], records_scale);
    tilt = title_matrix(records_totals_title_tilt, records_totals_title_scale);
    row_y = (before * rowh) * records_scale + first_y;
    for (i = 0; i < ROW_TOTALS_FIRST; i++)
        scene_node_hide(row_at(i)->node, 1, 15);
    tilt_step = records_totals_tilt_step;
    lim = records_totals_tilt_limit;
    for (row_no = ROW_TOTALS_FIRST; row_no != ROW_TOTALS_FIRST + 2; row_no++) {
        ScreenRow *row = row_at(row_no);
        s32 cur = (s32)curt;
        int selected = row_no == cur + 11;
        s8 shown = ARRAY_AT(records_totals_visible, row_no - ROW_TOTALS_FIRST);
        f32 scale;
        void *texture;

        tilt_to(&row->angle, selected, selected ? lim : 0.0f, tilt_step);
        pos[0] = row->pos[0];
        pos[1] = row->pos[1];
        pos[2] = row->pos[2];
        scale = records_scale;
        row->pos[1] = row_y;
        row->pos[0] = -140.0f * scale + xbase;
        row->pos[2] = records_view_depth;
        if (records_snap == 0 && row_follow(row, pos[1], scale))
            settled = 0;
        mat3_scale(identity_rows(), mat_rows(row->mat), scale);
        mat3_tilt_x(row->angle - tilt, mat_rows(row->mat));
        texture = row_text(&colour, row, tilt, records_totals_row_tex_hi, records_totals_row_tex_lo, shown);
        if (row_no == ROW_TOTALS_FIRST) {
            /* the ROM reads this row's flag from the byte after the cursor's high bytes (the second byte of the cursor word), not from the flag table */
            value_row(&colour, row, row_at(ROW_TOTALS_VALUE_A), 100.0f, tilt, texture, (s8)((u32)curr >> 16));
        } else {
            value_row(&colour, row, row_at(ROW_TOTALS_VALUE_B), 100.0f, tilt, texture, ARRAY_AT(records_totals_visible, row_no - ROW_TOTALS_FIRST));
        }
        if (shown == 1)
            row_y = row_y - rowh * records_scale;
    }
    for (i = ROW_TOTALS_FIRST + 2; i != ROW_COUNT; i++)
        node_show(row_at(i)->node, !(i < ROW_TOTALS_FIRST + 4));
    if (settled == 1)
        vrow = 0.0f;
    records_snap = 0;
}

/* ROM: 0x803915E8 */
void fe_rec_records_draw(void)
{
    u32 colour;
    f32 pos[3];
    f32 first_y;
    f32 before;
    f32 tilt;
    f32 tilt_step;
    f32 row_y;
    f32 lim;
    u8 settled = 1;
    s32 i;
    s32 row_no;
    s32 dialog_open = dlg_a;

    colour = records_rows_colour;
    if (dialog_open == 1 || dlg_c == 1) {
        for (i = 0; i != ROW_COUNT; i++)
            node_show(row_at(i)->node, i == ROW_TITLE || i == ROW_LABEL_A || i == ROW_LABEL_C || i == ROW_LABEL_D);
        return;
    }
    for (i = 0; i != ROW_COUNT; i++) {
        int hidden = i == ROW_DIALOG || i == ROW_TOTALS_VALUE_A || i == ROW_TOTALS_VALUE_B;

        node_show(row_at(i)->node, !hidden);
    }
    title_block(records_row_visible, ROW_PAGE_COUNT, curr, pos, records_title_turn, &first_y, &before);
    if (records_snap == 0)
        title_follow(pos[1], records_scale);
    tilt = title_matrix(records_title_tilt, records_title_scale);
    tilt_step = records_row_tilt_step;
    row_y = (before * rowh) * records_scale + first_y;
    lim = records_row_tilt_limit;
    for (row_no = 0; row_no != ROW_PAGE_COUNT; row_no++) {
        ScreenRow *row = row_at(row_no);
        s8 shown = ARRAY_AT(records_row_visible, row_no);
        int up = row_no == curr && records_confirm == 0;
        u32 row_kind = (u32)row->kind;
        f32 scale;
        f32 xo;
        void *texture;

        tilt_to(&row->angle, up, up ? lim : 0.0f, tilt_step);
        pos[0] = row->pos[0];
        pos[1] = row->pos[1];
        pos[2] = row->pos[2];
        scale = records_scale;
        xo = row_kind == 11 ? 0.0f : row_kind == 9 ? -80.0f : -120.0f;
        row->pos[0] = xo * scale + xbase;
        row->pos[1] = row_y;
        row->pos[2] = records_view_depth;
        if (records_snap == 0 && row_follow(row, pos[1], scale))
            settled = 0;
        mat3_scale(identity_rows(), mat_rows(row->mat), scale);
        mat3_tilt_x(row->angle - tilt, mat_rows(row->mat));
        texture = row_text(&colour, row, tilt, records_row_tex_hi, records_row_tex_lo, shown);
        if (row_no == 1) {
            value_row(&colour, row, row_at(ROW_VALUE_RECORDS), 160.0f, tilt, texture, shown);
        } else {
            s32 cursor_row = curr;

            if (cursor_row < 3 || !(cursor_row < 11)) {
                ScreenRow *confirm = row_at(ROW_CONFIRM);

                confirm->angle = 0.0f;
                scene_node_hide(confirm->node, 1, 15);
            } else if (row_no == cursor_row) {
                ScreenRow *confirm = row_at(ROW_CONFIRM);
                int c = records_confirm != 0;
                void *marker;
                u8 alpha;

                scale = records_scale;
                confirm->pos[0] = 120.0f * scale + xbase;
                confirm->pos[1] = row->pos[1];
                confirm->pos[2] = row->pos[2];
                tilt_to(&confirm->angle, c, c ? lim : 0.0f, tilt_step);
                mat3_scale(identity_rows(), mat_rows(confirm->mat), scale);
                mat3_tilt_x(confirm->angle - tilt, mat_rows(confirm->mat));
                marker = tilt < confirm->angle ? texture_find(records_confirm_tex_hi) : texture_find(records_confirm_tex_lo);
                node_texture_set(confirm, marker);
                alpha = row->alpha;
                confirm->alpha = alpha;
                scene_node_color_set(node_of(confirm), &colour);
                node_show(confirm->node, shown != 0 && confirm->alpha != 0);
            }
        }
        if (shown == 1)
            row_y = row_y - rowh * records_scale;
    }
    for (i = ROW_PAGE_COUNT; i != ROW_PAGE_COUNT + 2; i++)
        scene_node_hide(row_at(i)->node, 1, 15);
    if (settled == 1)
        vrow = 0.0f;
    records_snap = 0;
}
