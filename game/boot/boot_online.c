/*
 * boot_online — the ONLINE screens (added behaviour, not in the original game).
 *
 * Opt-in: nothing here runs unless the online option is on (boot_online_set(1) before
 * boot_run, the app's "Online" setting or the runner's --online); with it off
 * boot_online_install does nothing and the game is exactly the ROM's. The screens are
 * front-end screens built from the game's own menu machinery, the way the OPTIONS screen
 * (state 0x200, main image) builds itself: pill objects from the game's models (BUTTON_S3G1,
 * BUTTON_S1G1, BUTTON_S2G1, CURSORG1, AB_BUTTONG1, ARROW_FGG1), a UI element whose draw
 * callback is a host function drawing with the game's text routines (font 13 for the title,
 * 11 for rows, under the font mutex), the results screens' cell boxes for
 * tables, the game's sounds, and the front end's edge and repeat words for input.
 * Wiring, all behind the option: MAIN MENU row 5 (WEB SITE, hidden in the ROM by the table
 * is enabled and relabelled "ONLINE"; A on it runs the ROM's empty case
 * and the host then requests state 0x10000000 (the unused DEBUG state, which has no
 * handler); the dispatcher gets one extra branch that runs the online screens
 * for that state. What the screens show comes from a host through online_link.h (the room list, the room
 * with its 16 seats, the match and the results) and what the player does goes back as actions; with no host
 * the demo provider (online_demo.c) serves made-up rooms. NAME, ROOM NAME and the room code use the game's own
 * high-score name entry; CHANGE CAR runs the game's own car select. The host's data is native statics here: the
 * UI descriptor, the pill records and the per-frame string pool.
 *
 * ROM: none (C helper)
 */
#include "boot.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "native/types.h"
#include "native/array_bounds.h"
#include "native/lang_table.h"
#include "native/mutex_ids.h"
#include "online_link.h"
#include "frontend/records_link.h"

void view_frame_quads_free(void);
void pp_view_records_reset_all(void);
void pp_view_frame_quads_create(void);
void pp_screen_point_lists_scroll(void);
void pp_pak_note_scan(u32 a0, u32 a1);
void pp_set_next_game_state(s32 arg0);
void RemoveBlit(Blit *blit);
void scene_node_free(s16 index, s32 free_children, s32 free_siblings);
void scene_node_hide(s32 node, s32 mode, u32 views);
void scene_node_show(s32 node, s32 mode, u32 views);
s32 scene_node_create(s32 id, Xform *object, s16 parent, s32 flags);
Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);   /* hud/NewMultiBlit.c */
void *pp_MBOX_FindTexture_Err(const char *name, s16 *out, s8 lo, s8 hi, s32 err);
s32 pp_res_record_find_by_name(const u8 *name, s8 first, s8 last, s8 complain);
void pp_scene_node_tex_set(s16 node_index, NlTexture *tex, s32 word);
void title_pos_calc(s32 idx, const f32 *node, const f32 *gfx, f32 *cam, s16 *xy);
void pp_results_cell_box_draw(s32 x, s32 width, const u8 *color, s32 y, s32 height);   /* frontend/results_cell_box_draw.c */
void mat3_scale(const f32 (*src)[3], f32 (*dst)[3], f32 scale);
void mat3_tilt_x(f32 angle, f32 (*uv)[3]);
void mat3_turn_z(f32 angle, f32 (*uv)[3]);
void menu_input_sound_updown(s32 arg0);
void pp_menu_input_sound_play(s32 arg0);
void menu_input_sound_leftright(s32 arg0);
void controller_and_player_input_clear(void);   /* objects/controller_and_player_input_clear.c */
void pp_text_depth_set(f32 value);
void screen_fade_set(f32 amount);
void pp_set_text_rgba(u8 a, u8 b, u8 c, u8 d);
void pp_text_color_set(s32 mode);
s32 pp_text_font_set(s32 selection);
void pp_text_shadow_set(u32 first, u32 second);
void pp_text_draw(s16 x, s16 y, const u8 *object);   /* frontend/text_draw.c */
s32 pp_text_width(const u8 *str, s16 maxlen);        /* frontend/text_width.c */

int boot_online_on;
extern int (*fe_online_frame_pre)(int *menu);      /* game/input/fe_screen_dispatch.c */
extern void (*fe_online_frame_post)(int menu);
void boot_online_set(int on) { boot_online_on = on != 0; }

/* ---- host objects ---------------------------------------------------------- */
/* The draw callback of the text layer is a host function the blit walker calls by this identity (a host address no ROM function has). */
#define NREC       40

/* One pill record (the layout of the OPTIONS screen's records): the model id, the scene node handle (-1: none), the flip angle,
 * the object's transform (matrix and position) and the colour word the scene node shows. */
typedef struct OnlineRec {
    s32 model;
    s32 handle;
    f32 angle;
    Xform xf;
    u32 color;
} OnlineRec;
static OnlineRec g_rec[NREC];
#define REC(i)     (&ARRAY_AT(g_rec, (i)))
enum { R_TITLE, R_BBADGE, R_BARROW, R_ABADGE, R_AARROW, R_CURSOR, R_ROW = 8, R_VAL = 24 };
#define MAXROWS 16

/* model ids (the OPTIONS row-name table options_row_names) */
enum { M_S3 = 0, M_S1 = 1, M_S2 = 2, M_CURSOR = 3, M_AB = 4, M_ARROW = 6 };
/* the game's texture names (the options screen's own) */
static const char S_CURSOR[] = "CURSOR";
static const char S_B1[] = "B1";
static const char S_A1[] = "A1";
static const char S_BUTTON_TITLE[] = "BUTTON_TITLE";
static const char S_BUTTON_SELECT[] = "BUTTON_SELECT";
static const char S_BUTTON[] = "BUTTON";
static const char S_ONLINE_LABEL[] = "ONLINE";
static f32 g_spd[2];                      /* row follow speed, cursor follow speed (host scratch: nothing else reads them) */

static const f32 PI = 3.14159274f, HALF_PI = 1.57079637f;
static const f32 identity[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };

typedef f32 (*Mat3)[3];
static Mat3 mat_of(OnlineRec *r) { return (Mat3)r->xf.m; }

/* ---- small helpers --------------------------------------------------------- */
static s8 last_bank(void) { return (s8)(lang.language - 1); }

/* a host string for the text routines (per-frame pool) */
static u8 g_pool_bytes[0x2000];
static u32 g_pool;
static const u8 *hstr(const char *s)
{
    u32 n = (u32)strlen(s) + 1;
    u8 *at;

    if (g_pool + n > sizeof g_pool_bytes) g_pool = 0;
    at = &g_pool_bytes[g_pool];
    memcpy(at, s, n);
    g_pool = (g_pool + n + 3u) & ~3u;
    return at;
}
/* string i of the game's text table (the table the menus label rows from) */
static const u8 *gstr(u32 i) { return lang_table_string(lang_text.strings, i * 4u); }
static void gcopy(char *out, size_t n, const u8 *a)
{
    size_t i = 0;
    for (; i + 1 < n; i++) { u8 c = a[i]; if (!c) break; out[i] = (char)c; }
    out[i] = 0;
}

static void font(u32 f)                    /* under the font mutex, as the game does */
{
    mutex_take(MUTEX_FONT);
    pp_text_font_set(f);
    mutex_give(MUTEX_FONT);
}
static void colour(u32 c) { pp_text_color_set(c); }
/* text colour indices of the game's palette: 1 white, 3 grey, 5 red, 11 green,
 * 14 yellow; 0x16 the animated highlight the menus use for the selected item */
enum { C_WHITE = 1, C_GREY = 3, C_RED = 5, C_GREEN = 11, C_YELLOW = 14, C_LIT = 0x16 };
static void text_at(s32 x, s32 y, const u8 *s) { pp_text_draw((s16)x, (s16)y, s); }
static s32 text_w(const u8 *s) { return pp_text_width(s, (s16)-1); }
static void text_c(s32 x, s32 y, const u8 *s) { text_at(x - (text_w(s) >> 1), y, s); }
static void text_r(s32 x, s32 y, const u8 *s) { text_at(x - text_w(s), y, s); }
static void fade(f32 a) { screen_fade_set(a); }
static void depth(f32 z) { pp_text_depth_set(z); }
static void shadow_default(void)
{
    pp_text_shadow_set(text_defaults.menu_shadow_a, text_defaults.menu_shadow_b);
}
/* a results-screen cell box (x, w, colour bytes, y, h) */
static void cell(s32 x, s32 y, s32 w, s32 h, u32 r, u32 g, u32 b, u32 a)
{
    u8 col[4];

    col[0] = (u8)r; col[1] = (u8)g; col[2] = (u8)b; col[3] = (u8)a;
    pp_results_cell_box_draw(x, w, col, y, h);
}
/* screen position of a 3D point (title_pos_calc, the first view's camera) */
static void proj(const f32 *pos, s32 *x, s32 *y)
{
    s16 xy[2];

    title_pos_calc(0, pos, (const f32 *)&views[0], NULL, xy);
    *x = xy[0]; *y = xy[1];
}
/* NEW: the screen y of a 3D point as title_pos_calc computes it, before it truncates (the first view's camera) */
void mat3_mul_vec3(const f32 *vec, f32 *out, const f32 *mat);
static f32 proj_yf(const f32 *pos)
{
    const f32 *g = (const f32 *)&views[0];
    const f32 d[3] = { pos[0] - g[9], pos[1] - g[10], pos[2] - g[11] };
    f32 p[3];
    mat3_mul_vec3(d, p, g);
    if (p[2] < 2.5f) p[2] = 2.5f;
    return view_projections[0].farz - p[1] / p[2] * view_projections[0].invy * view_projections[0].h;
}
/* NEW: a pill's label centred on the pill. A label drawn at text y = Y + LABEL_DY (Y: the pill centre's projected y) has its letters'
 * middle on the pill face's middle; title_pos_calc truncates Y, which put the labels up to a pixel off, and the font's letters sit
 * LABEL_DY above the y they are drawn at. label_y rounds instead; snap_rec moves a pill by under half a pixel so that Y + LABEL_DY is
 * a whole pixel, so the label lands on the face's middle exactly (measured on the web build at 1920 x 1080: within 1.5 px). */
#define LABEL_DY       0.8f              /* font 11, the rows */
#define LABEL_DY_BACK  0.2f              /* ... on a selected pill's back face (measured: its face shows 0.6 px higher than its plane's) */
extern s16 title_label_y;   /* title_pos_calc.c: the remastered menus' label y (text_draw.c) */
extern f32 title_label_yf;
extern u8 title_label_back;
extern u8 boot_menu_remaster;
static s32 label_y(const f32 *pos, f32 dy) { return (s32)floorf(proj_yf(pos) + dy + 0.5f); }
/* the remastered menus (boot_menu_remaster): the y of pill r's label, the face's middle as title_pos_calc gives it for the ROM's screens
 * (label_face), noted for text_draw.c, which centres the label's capitals on it */
static int label_face(const f32 *node, const f32 *gfx, f32 out[3]);
static s32 label_y_rec(const OnlineRec *r)
{
    f32 face[3];
    int shown = label_face(&r->xf.pos_x, (const f32 *)&views[0], face);
    if (!shown) memcpy(face, &r->xf.pos_x, sizeof face);
    title_label_back = shown == 2;
    title_label_yf = proj_yf(face);
    title_label_y = (s16)floorf(title_label_yf + 0.5f);
    return title_label_y;
}
static void snd_ok(u32 b) { pp_menu_input_sound_play(b); }
static void snd_move(u32 b) { menu_input_sound_updown(b); }
static void snd_side(u32 b) { menu_input_sound_leftright((s32)b); }

/* ---- objects ---------------------------------------------------------------- */
static void ident(OnlineRec *r) { memcpy(r->xf.m, identity, sizeof identity); }
static void texture(const OnlineRec *r, const char *name)
{
    s16 id;
    void *t = pp_MBOX_FindTexture_Err(name, &id, 0, last_bank(), 1);

    pp_scene_node_tex_set((s16)r->handle, (NlTexture *)t, -1);
}
static void obj_new(int i, u32 model)
{
    OnlineRec *r = REC(i);
    s32 s, h;
    u32 fl;

    r->model = (s32)model;
    r->angle = 0.0f;
    ident(r);
    s = pp_res_record_find_by_name(ARRAY_AT(options_row_names, model), 0, last_bank(), 1);
    fl = model <= M_S2 ? 0x42000u : 0u;
    h = scene_node_create(s, &r->xf, -1, fl);
    r->handle = h;
    ARRAY_AT(models, (s16)h).v3C = 0xFFFFFFFFu;
    r->color = 0xFFFFFFFFu;
}
static void obj_show(int i, int on)
{
    s32 h = REC(i)->handle;
    if (h == -1) return;
    if (on) scene_node_show(h, 0, 0xF);
    else scene_node_hide(h, 0, 0xF);
}
static void obj_alpha(int i, u32 a)
{
    OnlineRec *r = REC(i);
    s32 h = r->handle;
    r->color = (r->color & ~0xFFu) | (a & 0xFFu);
    if (h != -1) ARRAY_AT(models, (s16)h).v3C = r->color;
}
static void obj_pos(int i, f32 x, f32 y, f32 z)
{
    OnlineRec *r = REC(i);
    r->xf.pos_x = x; r->xf.pos_y = y; r->xf.pos_z = z;
}
/* identity, then the X tilt and Z turn in the order the game uses
 * for that object (turn_first: the OPTIONS cursor; else the MAIN MENU A arrow), then scale */
static void obj_orient2(int i, f32 tilt, f32 turn, f32 scale, int turn_first)
{
    OnlineRec *r = REC(i);
    Mat3 m = mat_of(r);
    ident(r);
    if (turn_first && turn != 0.0f) mat3_turn_z(turn, m);
    mat3_tilt_x(tilt, m);
    if (!turn_first && turn != 0.0f) mat3_turn_z(turn, m);
    if (scale != 1.0f) mat3_scale((const f32 (*)[3])m, m, scale);
}
static void obj_orient(int i, f32 tilt, f32 turn, f32 scale) { obj_orient2(i, tilt, turn, scale, 0); }
/* NEW: the middle of the face a pill shows: its front face (model y 35) or, past the half turn, its back face (y -64), through the
 * node's matrix (rows applied to model units / 16, the matrix holding the scale; the sign as measured on the screen: a selected
 * pill's face shows above its node's projection). A selected pill's label is placed on it. */
static void face_point(const OnlineRec *r, f32 out[3])
{
    f32 yf = (r->angle > HALF_PI ? -64.0f : 35.0f) / 16.0f;
    for (int k = 0; k < 3; k++) out[k] = (&r->xf.pos_x)[k] - r->xf.m[3 + k] * yf;
}
/* NEW: moves pill i up or down by under half a pixel so that its face's projected middle plus dy is a whole pixel: the label drawn
 * there (label_y) sits on the face's middle to the pixel */
static f32 row_dy(const OnlineRec *r) { return r->angle > HALF_PI ? LABEL_DY_BACK : LABEL_DY; }
static void snap_rec(int i, f32 dy)
{
    OnlineRec *r = REC(i);
    if (dy == LABEL_DY) dy = row_dy(r);
    f32 a[3], b[3];
    face_point(r, a);
    memcpy(b, a, sizeof b);
    b[1] += 1.0f;
    f32 ya = proj_yf(a), slope = proj_yf(b) - ya;
    if (slope != 0.0f) r->xf.pos_y += (floorf(ya + dy + 0.5f) - (ya + dy)) / slope;
}
/* NEW: as obj_orient (no turn), the model's z (a pill's height on the screen) scaled by vscale more: the compact rows' shorter pills */
static void obj_orient_v(int i, f32 tilt, f32 scale, f32 vscale)
{
    obj_orient2(i, tilt, 0.0f, scale, 0);
    if (vscale != 1.0f) { Mat3 m = mat_of(REC(i)); for (int k = 0; k < 3; k++) m[2][k] *= vscale; }
}
static void obj_free_all(void)
{
    for (int i = 0; i < NREC; i++) {
        OnlineRec *r = REC(i);
        s32 h = r->handle;
        if (h != -1) scene_node_free((s16)h, 0, 0);
        r->handle = -1;
    }
}

/* ---- the host's data (online_link.h) ------------------------------------------------------------------------------
 * Every frame the screens copy the state the host published; what they show comes from it, and what the player does
 * goes back as actions. With no host installed when the screens open, the demo provider (online_demo.c) serves them. */
static OnlineState g_state;
static u32 g_state_serial;
/* NEW (TIME TRIAL): the records host's latest state (records_link.h): its boards, the posting of the last run, whether it runs trials */
static RecordsState g_rs;
static u32 g_rs_serial;
static void records_refresh(void)
{
    if (records_link_has_host() && records_link_read(&g_rs, g_rs_serial)) g_rs_serial = g_rs.serial;
}
/* the host runs TIME TRIAL (the web page over the lobby's boards): the MAIN MENU offers it */
static int trials_on(void)
{
    records_refresh();
    return records_link_has_host() && g_rs.trials != 0;
}
void (*boot_online_match_start)(const OnlineMatch *match);   /* the match start of the game (NULL: wait for the host's results) */

static int result_is_you(const OnlineResults *res, int p);
static void post(OnlineAction *a) { online_link_post(a); }
static void post_kind(int kind, int value, int value2)
{
    OnlineAction a;
    memset(&a, 0, sizeof a);
    a.kind = kind;
    a.value = value;
    a.value2 = value2;
    post(&a);
}

/* ---- screen state ---------------------------------------------------------- */
enum { SC_ONLINE, SC_CREATE, SC_BROWSE, SC_LOBBY, SC_RESULTS, SC_TRIAL, SC_COUNT };
typedef struct { int kind; char label[24]; char value[24]; } Row;   /* kind 0 action, 1 label + value */
/* NEW (the online version): the screens' state is this machine's (its player, its room, the fields it saw the match at), so it is a view
 * region (boot_online_view_regions): out of the match's snapshots and sim hash */
static struct {
    int sc, built, snap;
    Blit *elem;                       /* the text layer: the blit whose draw callback is online_draw */
    int sel[SC_COUNT];                /* selected row per screen */
    /* CREATE ROOM: the settings being edited; edit_room: the screen edits the room the player hosts (SAVE SETTINGS) */
    OnlineSettings cs;
    char cname[ONLINE_ROOM_NAME];
    int cname_typed;                  /* the player typed the room name: CREATE ROOM keeps it instead of "<NAME> ROOM" */
    int cpriv, edit_room;
    /* browse */
    int bsel, btop, fmode, fregion, bfocus, bfsel;
    /* waiting for the host to put the player in a room (after create / join / join by code / quick match) */
    int wait_room, wait_from;
    int lobby_from;
    /* lobby: the host's seat pick (kick / hand over host); the match countdown */
    int pick, pick_seat;
    char match_seen[ONLINE_ID_LEN];
    u32 match_field;                  /* VI field the screens first saw the current match */
    int match_started;
    int in_room_seen;                 /* the room as the screens last saw it: a room the page joined by itself (a room link) shows */
    u32 state_field;                  /* VI field the screens copied the host's latest state at (the running race's time from its race_ms) */
    s32 results_seen;
    Row rows[MAXROWS];
    int nrows, rowon[MAXROWS], hrow;  /* hrow: 1 = compact rows of small pills under a table (lobby / results) */
    int lobby_acts[MAXROWS];          /* the room lobby's rows as their actions (LB_*: lobby_act) */
    const char *title;
    char titlebuf[32];
    /* NEW: TIME TRIAL (the MAIN MENU's TIME TRIAL row): the board raced (a race track 0-5 in a direction, or a stunt arena 6-9), the
     * car, and the ghost: the board entry's run raced against ("" none); ghost_you: the player's own best */
    int ttrack, tdir, tcar, tpaint;
    char tghost[RECORDS_RUN_ID_LEN];
    int tghost_you;
    int tghost_chosen;                /* the player picked the ghost on this board (else the board's best is taken when it arrives) */
    int tasked;                       /* tkey was asked of the host */
    RecordsBoardKey tkey;
    int tstarted;                     /* a trial was started from this screen: its posting is shown */
} screens = { .sc = SC_ONLINE, .built = -1, .cname = "RACER ROOM", .fmode = -1, .fregion = -1, .lobby_from = SC_ONLINE, .title = "ONLINE" };
#define g_sc screens.sc
#define g_built screens.built
#define g_snap screens.snap
#define g_elem screens.elem
#define g_sel screens.sel
#define g_cs screens.cs
#define g_cname screens.cname
#define g_cname_typed screens.cname_typed
#define g_cpriv screens.cpriv
#define g_edit_room screens.edit_room
#define g_bsel screens.bsel
#define g_btop screens.btop
#define g_fmode screens.fmode
#define g_fregion screens.fregion
#define g_bfocus screens.bfocus
#define g_bfsel screens.bfsel
#define g_wait_room screens.wait_room
#define g_wait_from screens.wait_from
#define g_lobby_from screens.lobby_from
#define g_pick screens.pick
#define g_pick_seat screens.pick_seat
#define g_match_seen screens.match_seen
#define g_match_field screens.match_field
#define g_match_started screens.match_started
#define g_results_seen screens.results_seen
#define g_rows screens.rows
#define g_nrows screens.nrows
#define g_rowon screens.rowon
#define g_hrow screens.hrow
#define g_lobby_acts screens.lobby_acts
#define g_title screens.title
#define g_titlebuf screens.titlebuf

static const char *track_name(int mode, int t, char *buf, size_t n)
{
    if (mode == ONLINE_MODE_CIRCUIT) { const u8 *s = gstr(304u + (u32)(t & 3)); gcopy(buf, n, s); return buf; }   /* BEGINNER .. EXTREME */
    if (mode == ONLINE_MODE_BATTLE) snprintf(buf, n, "ARENA %d", t + 1);
    else if (mode == ONLINE_MODE_STUNT) snprintf(buf, n, "STUNT %d", t + 1);
    else snprintf(buf, n, "TRACK %d", t + 1);
    return buf;
}
static int mode_has_ai(int mode) { return mode == ONLINE_MODE_RACE || mode == ONLINE_MODE_CIRCUIT; }
static const OnlineRoomState *room(void) { return &g_state.room; }
static int you_host(void) { return g_state.room.in_room && g_state.room.you_are_host; }
/* NEW: the host started the race and its countdown runs: the room lobby's rows and keys are off until the race takes the screen (the
 * lobby has no way to call a started race off, so nothing on the screen can) */
static int match_counting_down(void);
static int lobby_locked(void);
static int race_running(void);
static void step_sel(int dir);
static const OnlineSeat *your_seat(void)
{
    int s = g_state.room.your_seat;
    return g_state.room.in_room && s >= 0 && s < ONLINE_MAX_SEATS ? &g_state.room.seats[s] : NULL;
}
static int you_ready(void) { const OnlineSeat *y = your_seat(); return y != NULL && y->ready; }

/* ---- the game's own name entry (frontend/GetHighScoreName.c, fe10_ptend.c hs_entry_draw) --------------------------
 * NAME, ROOM NAME and the room code are typed on the high-score letter grid: the game's input routine moves the cursor
 * and edits the name, its draw routine draws the grid. The screens keep the commit themselves (START, or A on END), so
 * the name never goes into the game's name table; the entry buffers and the deadline are saved and put back. */
void pp_GetHighScoreName(s32 player);
void unl_recompute(void);                       /* modes/unl_recompute.c */
void hs_entry_draw(s32 p);
u8 pp_FilterBadChars(u8 *name);
f32 viGetTimeToDeadline(void);
void bv_deadline_set(f32 secs);
enum { ENTRY_NONE, ENTRY_NAME, ENTRY_ROOM_NAME, ENTRY_CODE };
#define ENTRY_CODE_LEN 6
static int g_entry;
static struct { HighName name; name_entry_t cell; s16 cursor; f32 deadline; } g_entry_saved;

static void entry_open(int purpose, const char *initial)
{
    g_entry_saved.name = ARRAY_AT(entry_names, 0);
    g_entry_saved.cell = ARRAY_AT(name_entry, 0);
    g_entry_saved.cursor = ARRAY_AT(name_cursor, 0);
    g_entry_saved.deadline = viGetTimeToDeadline();
    bv_deadline_set(3600.0f);                  /* the game's entry ends itself at the deadline */
    memset(ARRAY_AT(entry_names, 0).chars, 0, sizeof ARRAY_AT(entry_names, 0).chars);
    size_t n = strlen(initial);
    if (n > 12) n = 12;
    memcpy(ARRAY_AT(entry_names, 0).chars, initial, n);
    ARRAY_AT(name_cursor, 0) = (s16)n;
    ARRAY_AT(name_entry, 0).cell = 0;
    g_entry = purpose;
}
static void entry_close(void)
{
    ARRAY_AT(entry_names, 0) = g_entry_saved.name;
    ARRAY_AT(name_entry, 0) = g_entry_saved.cell;
    ARRAY_AT(name_cursor, 0) = g_entry_saved.cursor;
    bv_deadline_set(g_entry_saved.deadline);
    g_entry = ENTRY_NONE;
}
static void enter_lobby_when_seated(int from) { g_wait_room = 1; g_wait_from = from; }
static void entry_commit(void)
{
    char text[16];
    u8 filtered[16];
    int n = 0;
    memcpy(filtered, ARRAY_AT(entry_names, 0).chars, 13);
    filtered[13] = 0;
    if (g_entry != ENTRY_CODE) pp_FilterBadChars(filtered);   /* the game's own name filter (a room code is typed as shown: never starred) */
    for (int i = 0; filtered[i] && i < 12; i++) text[n++] = (char)filtered[i];
    while (n > 0 && text[n - 1] == ' ') n--;
    text[n] = 0;
    int purpose = g_entry;
    entry_close();
    if (n == 0) return;
    OnlineAction a;
    memset(&a, 0, sizeof a);
    switch (purpose) {
    case ENTRY_NAME:
        a.kind = ONLINE_ACT_SET_NAME;
        snprintf(a.text, sizeof a.text, "%s", text);
        post(&a);
        break;
    case ENTRY_ROOM_NAME:
        snprintf(g_cname, sizeof g_cname, "%s", text);
        g_cname_typed = 1;
        break;
    case ENTRY_CODE:
        a.kind = ONLINE_ACT_JOIN_CODE;
        snprintf(a.text, sizeof a.text, "%s", text);
        post(&a);
        enter_lobby_when_seated(g_sc);
        break;
    }
}
/* one frame of the entry: the player's controller words (players[0]: START 1, A 2, B 4) */
static void entry_input(void)
{
    const PlayerRec *pad = &ARRAY_AT(players, 0);
    s16 cell = ARRAY_AT(name_entry, 0).cell, cursor = ARRAY_AT(name_cursor, 0);
    if ((pad->edge & 1) || ((pad->edge & 2) && cell == -1)) { snd_ok(pad->edge); entry_commit(); return; }
    if ((pad->edge & 4) && cursor == 0) { snd_ok(pad->edge); entry_close(); return; }
    pp_GetHighScoreName(0);
    if (g_entry == ENTRY_CODE && ARRAY_AT(name_cursor, 0) >= ENTRY_CODE_LEN) ARRAY_AT(name_entry, 0).cell = -1;   /* END, as at 12 */
}

static void screen_free(void);
/* ---- the game's own car select (frontend/fe10_car.c, state 0x100) for CHANGE CAR ----------------------------------
 * The screens hand the frame to the car-select state and take it back when that screen leaves: on confirm (it asks
 * for the race, 0x40000) the chosen car and colour go to the room, on B (it asks for SELECT TRACK, 0x80) nothing
 * changes. Either way the next state becomes the online screens again. The mode the car select reads is the room's. */
static int g_car_select;               /* 1: CHANGE CAR for the room; 2 (NEW): the TIME TRIAL's car */
static s32 g_car_saved_mode;
static s8 g_car_saved_choice;          /* TIME TRIAL: player 1's car choice, put back after (the local game's own stays as it was) */
static ProfileRef *g_car_saved_profile;
static void car_change_open_for(int purpose);
static void car_change_open(void) { car_change_open_for(1); }
static void car_change_open_for(int purpose)
{
    screen_free();
    g_car_saved_mode = game_mode;
    /* the car select reads player 1's profile; the PLAYERS screen, which the online path skips, gives a player without a
     * Controller Pak profile the port's default one (boot_players.c default_profile) */
    g_car_saved_profile = ARRAY_AT(players, 0).profile;
    if (g_car_saved_profile == NULL) ARRAY_AT(players, 0).profile = &ARRAY_AT(default_car, 0);
    unl_recompute();                           /* the car list's unlocks from that profile, as the PLAYERS screen does */
    /* SELECT MODE rows: 0 single race, 6 battle (a TIME TRIAL's car: a single race's) */
    game_mode = purpose == 1 && room()->settings.mode == ONLINE_MODE_BATTLE ? 6 : 0;
    /* NEW: a battle room's TEAM row opens on the team the room has for this player (online_battle_team: the pick, or the default) */
    if (game_mode == 6) {
        const OnlineRoomState *r = room();
        int t = online_battle_team(r->seats, ONLINE_MAX_SEATS, r->settings.teams, r->your_seat);
        if (r->your_seat >= 0 && r->your_seat < ONLINE_MAX_SEATS && r->seats[r->your_seat].team >= 0) t = r->seats[r->your_seat].team;
        ARRAY_AT(team_table, 0) = (s8)(t >= 0 && t < ONLINE_TEAMS ? t : 0);
    }
    g_car_saved_choice = ARRAY_AT(car_choice, 0);
    if (purpose == 2) ARRAY_AT(car_choice, 0) = (s8)screens.tcar;
    g_car_select = purpose;
    pp_set_next_game_state(0x100);
}
/* the dispatcher's post hook, while the car select runs */
static void car_select_watch(void)
{
    u32 next = (u32)gstate_next;
    if (gstate != 0x100u || next == 0x100u) return;
    if (next == 0x40000u && g_car_select == 2) {     /* NEW: the TIME TRIAL's car */
        s32 car = ARRAY_AT(car_choice, 0);
        s32 colour = car_colour.current[array_index(car, 13, __LINE__)];
        screens.tcar = car >= 0 && car <= 12 ? car : 0;
        screens.tpaint = colour >= 0 && colour <= 2 ? colour : -1;
        fprintf(stderr, "[online] TIME TRIAL car %d colour %d (field %u)\n", car, colour, boot_os_field());
    } else if (next == 0x40000u && match_counting_down())   /* confirmed after the host started the race: the room's cars are set */
        fprintf(stderr, "[online] car select: confirmed during the race countdown, not sent (field %u)\n", boot_os_field());
    else if (next == 0x40000u) {               /* confirmed */
        s32 car = ARRAY_AT(car_choice, 0);
        s32 colour = car_colour.current[array_index(car, 13, __LINE__)];
        OnlineAction a;
        memset(&a, 0, sizeof a);
        a.kind = ONLINE_ACT_CHANGE_CAR;
        a.value = car;
        a.value2 = colour;
        /* NEW: a battle room's car select: the TEAM row's team goes to the room too (the race's team with TEAMS on) */
        a.team = game_mode == 6 ? ARRAY_AT(team_table, 0) : -1;
        post(&a);
        fprintf(stderr, "[online] car select: car %d colour %d team %d (field %u)\n", car, colour, a.team, boot_os_field());
    }
    game_mode = g_car_saved_mode;
    if (g_car_select == 2) ARRAY_AT(car_choice, 0) = g_car_saved_choice;
    ARRAY_AT(players, 0).profile = g_car_saved_profile;
    unl_recompute();
    g_car_select = 0;
    if (next == 0x40000u || next == 0x80u) {   /* confirm or back: return to the online screens */
        g_built = -1;
        pp_set_next_game_state(0x10000000);
    }
}

/* rows of the current screen (values recomputed every frame) */
static void add_row(int kind, const char *label, const char *value, int on)
{
    if (g_nrows >= MAXROWS) return;
    Row *r = &g_rows[g_nrows];
    r->kind = kind;
    snprintf(r->label, sizeof r->label, "%s", label);
    snprintf(r->value, sizeof r->value, "%s", value ? value : "");
    g_rowon[g_nrows] = on;
    g_nrows++;
}
static void gval(char *b, size_t n, u32 i) { gcopy(b, n, gstr(i)); }
static const char *on_off(int on, char *b, size_t n) { gval(b, n, on ? 148 : 147); return b; }   /* ON / OFF */
enum { CR_NAME, CR_VIS, CR_MAX, CR_MODE, CR_TRACK, CR_LAPS, CR_TEAMS, CR_POINTS, CR_MINUTES, CR_AIFILL, CR_AILEVEL, CR_CATCHUP, CR_CREATE };
enum { LB_READY, LB_CAR, LB_SETTINGS, LB_LEAVE, LB_WATCH };
/* NEW: the room lobby row `row` as its action (LB_*): the rows build_rows made (the host's ROOM SETTINGS row, a late joiner's WATCH RACE) */
/* NEW: the CREATE ROOM / ROOM SETTINGS row `row` as its CR_*: the rows are CR_NAME.. in order, CATCH UP left out where it does not act */
static int create_act(int row) { return row >= CR_CATCHUP && !mode_has_ai(g_cs.mode) ? row + 1 : row; }
static int lobby_act(int row) { return row >= 0 && row < g_nrows ? g_lobby_acts[row] : -1; }
static void add_lobby_row(int act, const char *label, int on) { if (g_nrows < MAXROWS) g_lobby_acts[g_nrows] = act; add_row(0, label, 0, on); }
/* NEW: the room races a race this player has no car in (a late joiner, never one who left the race): it may watch it (web/online spectator) */
static int can_watch(void)
{
    const OnlineRoomState *r = &g_state.room;
    return race_running() && r->your_seat >= 0 && r->your_seat < ONLINE_MAX_SEATS && !((r->race_seats >> r->your_seat) & 1);
}
/* ---- TIME TRIAL (NEW, not original behaviour) ------------------------------------------------------------------------------
 * A solo run of one of the lobby's boards with a ghost, from the MAIN MENU's TIME TRIAL row (row 8, the ROM's hidden PATH EDITOR, whose
 * jump-table case is empty like WEB SITE's): the board (TRACK 1-6 in a direction, or STUNT 1-4), the car (the game's car select, or
 * LEFT / RIGHT), the ghost (the board's best, the player's own best, any entry of its top 10, or none), START TRIAL. START posts
 * RECORDS_ACT_TRIAL; the host (web/online records-host.ts) plays the run in a match instance of its own, posts it and gives the screen
 * back here, where the posting and the run against its ghost are shown. Offered only while a records host runs trials. */
enum { TR_TRACK, TR_DIR, TR_CAR, TR_GHOST, TR_START };
static int wrap(int v, int d, int lo, int hi);
#define TRIAL_TRACKS (RECORDS_RACE_TRACKS + RECORDS_STUNT_ARENAS)
static int trial_stunt(void) { return screens.ttrack >= RECORDS_RACE_TRACKS; }
static RecordsBoardKey trial_key(void)
{
    RecordsBoardKey k;
    if (trial_stunt()) { k.metric = RECORDS_METRIC_STUNT; k.track = screens.ttrack - RECORDS_RACE_TRACKS; k.direction = RECORDS_DIR_FORWARD; }
    else { k.metric = RECORDS_METRIC_TIME; k.track = screens.ttrack; k.direction = screens.tdir; }
    return k;
}
static int key_same(const RecordsBoardKey *a, const RecordsBoardKey *b)
{
    return a->metric == b->metric && a->track == b->track && a->direction == b->direction;
}
/* the host has the trial's board */
static int trial_board_ready(void)
{
    RecordsBoardKey k = trial_key();
    return g_rs.status == RECORDS_BOARD_READY && key_same(&g_rs.key, &k);
}
/* the ghosts the board offers, in the order LEFT / RIGHT steps over them: its entries from #1 down (the player's own best second when it
 * is not among them), then NONE. An entry whose ghost does not replay on this build (RecordsEntry.ghost 0) is not offered. */
typedef struct { const RecordsEntry *e; int you; } TrialGhost;
static int trial_ghosts(TrialGhost *out)
{
    int n = 0, you_listed = 0;
    if (trial_board_ready()) {
        for (int i = 0; i < g_rs.count && i < RECORDS_ROWS; i++) {
            const RecordsEntry *e = &g_rs.entries[i];
            int mine = g_rs.has_you && e->rank == g_rs.you.rank;
            if (!e->ghost) continue;
            out[n].e = e; out[n].you = mine; n++;
            you_listed |= mine;
            if (n == 1 && g_rs.has_you && g_rs.you.ghost && !mine && g_rs.you.rank > 1) { out[n].e = &g_rs.you; out[n].you = 1; n++; you_listed = 1; }
        }
        if (!you_listed && g_rs.has_you && g_rs.you.ghost) { out[n].e = &g_rs.you; out[n].you = 1; n++; }
    }
    out[n].e = NULL; out[n].you = 0; n++;          /* NONE */
    return n;
}
/* the ghost picked now: its index in trial_ghosts, or the board's best (the first) when none was picked on this board */
static int trial_ghost_index(const TrialGhost *g, int n)
{
    if (!screens.tghost_chosen) return 0;
    for (int i = 0; i < n; i++) {
        if (g[i].e == NULL) { if (!screens.tghost[0]) return i; continue; }
        if (strcmp(g[i].e->run_id, screens.tghost) == 0) return i;
    }
    return n - 1;                                  /* the picked run is not on the board any more: none */
}
static void trial_ghost_pick(const TrialGhost *g)
{
    snprintf(screens.tghost, sizeof screens.tghost, "%s", g->e ? g->e->run_id : "");
    screens.tghost_you = g->you;
}
static void trial_ghost_label(const TrialGhost *g, char *out, size_t n)
{
    if (g->e == NULL) snprintf(out, n, "NONE");
    else if (g->you) snprintf(out, n, "YOUR BEST");
    else snprintf(out, n, "#%d %s", (int)g->e->rank, g->e->name);
}
/* ask the host for the trial's board when it is not the one asked for last */
static void trial_ask_board(void)
{
    RecordsBoardKey k = trial_key();
    RecordsAction a;
    if (screens.tasked && key_same(&k, &screens.tkey)) return;
    memset(&a, 0, sizeof a);
    a.kind = RECORDS_ACT_SHOW_BOARD;
    a.key = k;
    records_link_post(&a);
    screens.tkey = k;
    screens.tasked = 1;
    screens.tghost_chosen = 0;                     /* a new board: its best is the ghost until the player picks another */
    screens.tstarted = 0;
}
static const char *trial_track_name(int t, char *buf, size_t n)
{
    if (t >= RECORDS_RACE_TRACKS) snprintf(buf, n, "STUNT %d", t - RECORDS_RACE_TRACKS + 1);
    else snprintf(buf, n, "TRACK %d", t + 1);
    return buf;
}
static const char *trial_dir_name(int d) { return d == RECORDS_DIR_MIRROR ? "MIRROR" : d == RECORDS_DIR_BACKWARD ? "BACKWARD" : "FORWARD"; }
static void trial_open(void)
{
    s32 car = ARRAY_AT(car_choice, 0);
    if (screens.tcar < 0 || screens.tcar > 12) screens.tcar = car >= 0 && car <= 12 ? car : 0;
    screens.tasked = 0;
    g_sel[SC_TRIAL] = 0;
    trial_ask_board();
}
static void trial_change(int row, int d)
{
    switch (row) {
    case TR_TRACK: screens.ttrack = wrap(screens.ttrack, d, 0, TRIAL_TRACKS - 1); break;
    case TR_DIR: screens.tdir = wrap(screens.tdir, d, 0, RECORDS_DIR_COUNT - 1); break;
    case TR_CAR: screens.tcar = wrap(screens.tcar, d, 0, 12); screens.tpaint = -1; break;
    case TR_GHOST: {
        TrialGhost g[RECORDS_ROWS + 2];
        int n = trial_ghosts(g), i = trial_ghost_index(g, n);
        i = (i + d + n) % n;
        trial_ghost_pick(&g[i]);
        screens.tghost_chosen = 1;
        break; }
    }
    trial_ask_board();
}
/* START TRIAL: the host plays the run (the screens' instance waits on this screen meanwhile) */
static void trial_start(void)
{
    TrialGhost g[RECORDS_ROWS + 2];
    int n = trial_ghosts(g), i = trial_ghost_index(g, n);
    RecordsAction a;
    memset(&a, 0, sizeof a);
    a.kind = RECORDS_ACT_TRIAL;
    a.key = trial_key();
    a.value = screens.tcar;
    a.paint = screens.tpaint;
    if (g[i].e) snprintf(a.run_id, sizeof a.run_id, "%s", g[i].e->run_id);
    records_link_post(&a);
    screens.tstarted = 1;
    fprintf(stderr, "[online] TIME TRIAL: %s %s, car %d, ghost %s (field %u)\n", trial_stunt() ? "stunt" : "race",
            trial_stunt() ? "" : trial_dir_name(screens.tdir), screens.tcar, a.run_id[0] ? a.run_id : "none", boot_os_field());
}

enum { RS_NEXT, RS_CAR, RS_LEAVE };
static void build_rows(void)
{
    char v[32], t[32];
    g_nrows = 0; g_hrow = 0;
    switch (g_sc) {
    case SC_ONLINE:
        g_title = "ONLINE";
        add_row(0, "BROWSE ROOMS", 0, 1);
        add_row(0, "CREATE ROOM", 0, 1);
        add_row(0, "JOIN BY CODE", 0, 1);
        add_row(0, "QUICK MATCH", 0, 1);
        add_row(1, "NAME", g_state.player_name, 1);
        break;
    case SC_CREATE: {
        int m = g_cs.mode;
        g_title = g_edit_room ? "ROOM SETTINGS" : "CREATE ROOM";
        add_row(1, "ROOM NAME", g_cname, 1);
        add_row(1, "VISIBILITY", g_cpriv ? "PRIVATE" : "PUBLIC", 1);
        snprintf(v, sizeof v, "%d", g_cs.max_seats); add_row(1, "MAX PLAYERS", v, 1);
        add_row(1, "MODE", online_mode_name(m), 1);
        gval(t, sizeof t, 13); add_row(1, t, track_name(m, g_cs.track, v, sizeof v), 1);              /* TRACK */
        snprintf(v, sizeof v, "%d", g_cs.laps); gval(t, sizeof t, 15); add_row(1, t, v, m == ONLINE_MODE_RACE);   /* LAPS */
        add_row(1, "TEAMS", on_off(g_cs.teams, v, sizeof v), m == ONLINE_MODE_BATTLE);
        snprintf(v, sizeof v, "%d", g_cs.points); add_row(1, "POINTS", v, m == ONLINE_MODE_BATTLE);
        snprintf(v, sizeof v, "%d", g_cs.minutes); add_row(1, "MINUTES", v, m == ONLINE_MODE_BATTLE || m == ONLINE_MODE_STUNT);
        add_row(1, "AI FILL", on_off(g_cs.ai_fill, v, sizeof v), mode_has_ai(m));
        gval(v, sizeof v, 371u + (u32)g_cs.ai_level); add_row(1, "AI LEVEL", v, mode_has_ai(m) && g_cs.ai_fill);   /* NORMAL .. EXTREME */
        /* NEW: CATCH UP only where it acts: the drones' catch-up (race_frame.c race_drone_catchup) runs in a race or a circuit; battle and
         * stunt have no drones, so the row is left out (CREATE ROOM moves up one: create_act maps the rows to CR_*) */
        if (mode_has_ai(m)) add_row(1, "CATCH UP", on_off(g_cs.catch_up, v, sizeof v), 1);
        add_row(0, g_edit_room ? "SAVE SETTINGS" : "CREATE ROOM", 0, 1);
        if (g_sel[SC_CREATE] >= g_nrows) g_sel[SC_CREATE] = g_nrows - 1;   /* CREATE ROOM, when CATCH UP left the rows */
        break; }
    case SC_BROWSE:
        g_title = "BROWSE ROOMS";
        break;
    case SC_LOBBY:
        snprintf(g_titlebuf, sizeof g_titlebuf, "%s", room()->name);
        g_title = g_titlebuf;
        g_hrow = 1;
        /* NEW: a player who joined while the room races may watch that race: WATCH RACE first (selected on entering the lobby); staying
         * in the lobby waits for the next race as before */
        if (can_watch()) add_lobby_row(LB_WATCH, "WATCH RACE", 1);
        /* NEW: while the room races (after its countdown) START RACE / READY is off, drawn dimmed: the next race is the room's
         * after this one; CHANGE CAR (for the next race) and LEAVE ROOM stay */
        if (you_host()) add_lobby_row(LB_READY, "START RACE", !race_running());
        else add_lobby_row(LB_READY, you_ready() ? "NOT READY" : "READY", !race_running());
        add_lobby_row(LB_CAR, "CHANGE CAR", 1);
        /* NEW: the host's ROOM SETTINGS as a row too (the R button opens it as well), off while the room races */
        if (you_host()) add_lobby_row(LB_SETTINGS, "ROOM SETTINGS", !race_running());
        add_lobby_row(LB_LEAVE, "LEAVE ROOM", 1);
        break;
    case SC_TRIAL: {
        TrialGhost gh[RECORDS_ROWS + 2];
        int n = trial_ghosts(gh);
        g_title = "TIME TRIAL";
        gval(t, sizeof t, 13); add_row(1, t, trial_track_name(screens.ttrack, v, sizeof v), 1);     /* TRACK */
        add_row(1, "DIRECTION", trial_dir_name(screens.tdir), !trial_stunt());
        gcopy(v, sizeof v, ARRAY_AT(car_name_strings, array_index(screens.tcar, 13, __LINE__))); add_row(1, "CAR", v, 1);
        trial_ghost_label(&gh[trial_ghost_index(gh, n)], v, sizeof v); add_row(1, "GHOST", v, 1);
        add_row(0, "START TRIAL", 0, 1);
        break; }
    case SC_RESULTS:
        gval(g_titlebuf, sizeof g_titlebuf, 301); g_title = g_titlebuf;                            /* RACE RESULTS */
        g_hrow = 1;
        gval(t, sizeof t, 300); add_row(0, t, 0, 1);                                               /* NEXT RACE */
        add_row(0, "CHANGE CAR", 0, 1);
        add_row(0, "LEAVE ROOM", 0, 1);
        break;
    }
    if (g_sel[g_sc] >= g_nrows) g_sel[g_sc] = 0;
    if (g_nrows > 0 && !g_rowon[g_sel[g_sc]]) step_sel(1);   /* the selected row went off (the room started racing): the next one */
}

/* ---- screen build / tear-down ---------------------------------------------- */
static void screen_free(void)
{
    if (g_elem != NULL) { RemoveBlit(g_elem); g_elem = NULL; }
    view_frame_quads_free();
    obj_free_all();
    g_built = -1;
}
s32 online_draw(Blit *elem);
static BlitDescriptor g_desc;               /* the text layer's descriptor: the options screen's with this file's callback */
static void screen_build(void)
{
    build_rows();
    pp_view_frame_quads_create();
    /* title pill (OPTIONS record 31: S2, BUTTON_TITLE, (0, 115, 200)) */
    obj_new(R_TITLE, M_S2); obj_orient(R_TITLE, -HALF_PI, 0, 1.0f); obj_pos(R_TITLE, 0.0f, 115.0f, 200.0f);
    texture(REC(R_TITLE), S_BUTTON_TITLE);
    /* B badge + arrow (OPTIONS records 29 / 30), A badge + arrow mirrored (MAIN MENU records 12 / 13) */
    obj_new(R_BBADGE, M_AB); obj_orient(R_BBADGE, -HALF_PI, 0, 0.5f); obj_pos(R_BBADGE, -75.1f, 55.2f, 100.0f);
    texture(REC(R_BBADGE), S_B1);
    obj_new(R_BARROW, M_ARROW); obj_orient(R_BARROW, -HALF_PI, 0, 1.0f); obj_pos(R_BARROW, -87.1f, 55.2f, 100.0f);
    obj_new(R_ABADGE, M_AB); obj_orient(R_ABADGE, -HALF_PI, 0, 0.5f); obj_pos(R_ABADGE, 75.1f, 55.2f, 100.0f);
    texture(REC(R_ABADGE), S_A1);
    obj_new(R_AARROW, M_ARROW); obj_orient(R_AARROW, -HALF_PI, PI, 1.0f); obj_pos(R_AARROW, 87.1f, 55.2f, 100.0f);
    /* cursor (OPTIONS record 28) */
    obj_new(R_CURSOR, M_CURSOR); obj_pos(R_CURSOR, -160.0f, 75.0f, 225.0f);
    texture(REC(R_CURSOR), S_CURSOR);
    for (int i = 0; i < g_nrows; i++) {
        if (g_hrow) obj_new(R_ROW + i, M_S1);
        else if (g_rows[i].kind == 1) { obj_new(R_ROW + i, M_S3); obj_new(R_VAL + i, M_S1); }
        else obj_new(R_ROW + i, M_S3);
    }
    pp_view_records_reset_all();
    /* the text layer: a UI element like the OPTIONS screen's (descriptor), callback = host */
    g_desc = options_list_blit;
    g_desc.animfunc = online_draw;
    g_elem = pp_NewMultiBlit(0, 0, &g_desc, 1);
    controller_and_player_input_clear();
    g_spd[0] = 0.0f; g_spd[1] = 180.0f;
    g_snap = 1;
    g_built = g_sc;
    static const char *const nm[] = { "ONLINE", "CREATE ROOM", "BROWSE ROOMS", "ROOM LOBBY", "ONLINE RESULTS", "TIME TRIAL" };
    fprintf(stderr, "[online] screen %s (field %u)\n", nm[g_sc], boot_os_field());
}
static void go(int sc)
{
    screen_free();
    g_sc = sc;
    g_pick = 0;
}

/* ---- per-frame pill update (the OPTIONS screen's behaviour) ----------- */
static f32 follow(f32 *spd, f32 cur, f32 tgt, f32 lo, f32 hi, int *moving)
{
    f32 dt = tick_dt;
    f32 s = *spd;
    f32 want = fabsf(tgt - cur) * 60.0f / 10.0f;
    if (s < want) { s = want; if (s > hi) s = hi; if (s < lo) s = lo; }
    *spd = s;
    if (cur + s * dt < tgt) { if (moving) *moving = 1; return cur + s * dt; }
    if (tgt < cur - s * dt) { if (moving) *moving = 1; return cur - s * dt; }
    return tgt;
}
static void ease_flip(int i, int lit)
{
    OnlineRec *r = REC(i);
    f32 a = r->angle, dt = tick_dt, rate = 4.0f * PI;
    if (lit) { if (a < PI) a += rate * dt; if (a > PI || g_snap) a = PI; }
    else { if (a > 0.0f) a -= rate * dt; if (a < 0.0f || g_snap) a = 0.0f; }
    r->angle = a;
}
static void row_pill(int i, f32 x, f32 y, f32 z, f32 scale, f32 vscale, f32 ang, u32 alpha)
{
    if (REC(i)->handle == -1) return;
    REC(i)->angle = ang;
    obj_orient_v(i, ang - HALF_PI, scale, vscale);
    obj_pos(i, x, y, z);
    texture(REC(i), ang > HALF_PI ? S_BUTTON_SELECT : S_BUTTON);
    obj_alpha(i, alpha);
    obj_show(i, alpha != 0);
}
static u32 edge_alpha(f32 y)
{
    if (y > 140.0f || y < -160.0f) return 0;
    if (y > 100.0f) return pp_f2i_u8(255.0f - (y - 100.0f) * 255.0f / 40.0f);
    if (y < -120.0f) return pp_f2i_u8(255.0f - (-120.0f - y) * 255.0f / 40.0f);
    return 255;
}
/* The pill models' extents at scale 1, in the game's x units (1/16 model unit; BUTTON_S1G1 x +-1599, BUTTON_S2G1 +-1919, BUTTON_S3G1
 * +-2239, all 544 high: the N64 models and the remaster pack's glb alike): the half width to the tip of each round end, and the radius
 * of that end. The spinning coin sits on the centre of the left end's round, where the ROM puts it on OPTIONS (options_menu_anim.c: the
 * cursor at x -160 depth 225 beside the label pill at x -90 depth 300, (-90 - (140 - 17)) * 0.75 = -159.75), and a row's text
 * stays clear of it. */
#define PILL_S1_TIP        100.0f
#define PILL_S2_TIP        120.0f
#define PILL_S3_TIP        140.0f
#define PILL_END_RADIUS    17.0f
/* a row value's text stays this far inside its value pill's tips, on the flat of the pill or the inner part of its round ends */
#define PILL_VALUE_INSET   12.0f
/* the title pill (BUTTON_S2G1) has a stud inside each end: the title stays this far inside the pill's tips (the remaster's studs end 23
 * units in, the N64's sooner) */
#define TITLE_TEXT_INSET   26.0f
/* the coin's x at the cursor's depth 225 (x and y scaled 225 / 300) for a pill at pill_x (depth 300) of tip half width `tip`, scaled */
static f32 cursor_x(f32 pill_x, f32 tip, f32 scale) { return (pill_x - (tip - PILL_END_RADIUS) * scale) * 0.75f; }
/* the lobby's and the results' rows under the table: the MAIN MENU's pill, a little wider (HROW_PILL_SCALE), 38.4 units high at
 * full height (the pill model is 544 units high, 1/16 unit each). Every count of rows keeps a gap between the pills (at least 6 px
 * at 1080 lines; NEW: the N64 layout's pills touched at four rows and overlapped at five): fewer rows keep the full height, more
 * are made shorter (HROW_VSCALE_*: the pill's height only, its width and label as they were) and start a little higher. The last
 * pill ends above the foot of the 4:3 picture (y -207 at depth 300). */
#define HROW_TOP     -76.0f
#define HROW_SPACING 40.0f
#define HROW_VSCALE  0.93f                 /* up to three rows (the results, a guest's lobby): 35.7 high, 4.3 apart */
#define HROW_SPACING_4 37.5f               /* four rows (the host's room lobby, with ROOM SETTINGS) */
#define HROW_VSCALE_4  0.88f               /* 33.8 high, 3.7 apart */
#define HROW_TOP_5     -66.0f
#define HROW_SPACING_5 30.3f               /* five (a host who joined during the race, with WATCH RACE) */
#define HROW_VSCALE_5  0.68f               /* 26.1 high, 4.2 apart */
#define LOBBY_ROWS_FULL 4                  /* the room lobby with this many rows has no ROOM CODE line: the code is on the info line */
/* ... a little wider than the MAIN MENU's, so their longest label (ROOM SETTINGS) centred on the pill clears the cursor */
#define HROW_PILL_SCALE 1.13f
#define ROOM_CODE_Y     208                /* the room lobby's ROOM CODE line (screen y, under the rows) */
#define ROW_OFF_ALPHA   0x60u              /* a row that is off (the lobby's during the race countdown): its pill and text this faded */
/* the x (depth 300) of the centre of a single pill's text: the pill's own centre (each screen's pills are wide enough that its longest
 * label still clears the coin on the round of its left end) */
static f32 pill_text_x(f32 pill_x) { return pill_x; }
static f32 g_rowy[MAXROWS], g_rowx[MAXROWS];
static u32 g_rowa[MAXROWS];
static void hide_rows(void)
{
    for (int i = 0; i < g_nrows; i++) { obj_show(R_ROW + i, 0); obj_show(R_VAL + i, 0); g_rowa[i] = 0; }
    obj_show(R_CURSOR, 0);
}
static void update_pills(void)
{
    int sel = g_sel[g_sc];
    f32 dt = tick_dt;
    if (g_entry != ENTRY_NONE) { hide_rows(); return; }       /* the name entry covers the rows */
    /* cursor spin (OPTIONS record 28: += 2 pi dt, rotZ, rotX pi / 2, scale 0.4) */
    {
        OnlineRec *r = REC(R_CURSOR);
        f32 a = r->angle + 2.0f * PI * dt;
        if (a > 2.0f * PI) a -= 2.0f * PI;
        r->angle = a;
        obj_orient2(R_CURSOR, HALF_PI, a, 0.4f, 1);
    }
    if (g_hrow) {                                              /* lobby / results: compact rows under the table */
        int off = g_sc == SC_LOBBY && lobby_locked();   /* dimmed, none lit, no cursor */
        for (int i = 0; i < g_nrows; i++) {
            int row_off = off || !g_rowon[i];                    /* a row that is off on its own (START RACE while racing): dimmed too */
            if (row_off) REC(R_ROW + i)->angle = 0.0f;       /* unlit at once: no pill edge-on mid-flip while the rows are off */
            else ease_flip(R_ROW + i, i == sel && !g_pick);
            int five = g_nrows > LOBBY_ROWS_FULL, four = g_nrows == LOBBY_ROWS_FULL;
            f32 top = five ? HROW_TOP_5 : HROW_TOP, step = five ? HROW_SPACING_5 : four ? HROW_SPACING_4 : HROW_SPACING;
            f32 vs = five ? HROW_VSCALE_5 : four ? HROW_VSCALE_4 : HROW_VSCALE;
            g_rowx[i] = 0.0f; g_rowy[i] = top - step * (f32)i; g_rowa[i] = row_off ? ROW_OFF_ALPHA : 255;
            row_pill(R_ROW + i, g_rowx[i], g_rowy[i], 300.0f, HROW_PILL_SCALE, vs, REC(R_ROW + i)->angle, g_rowa[i]);
            snap_rec(R_ROW + i, LABEL_DY);
        }
        OnlineRec *r = REC(R_CURSOR);
        f32 ty = g_rowy[sel] * 0.75f, cy = r->xf.pos_y;
        f32 ny = g_snap ? ty : follow(&g_spd[1], cy, ty, 180.0f, 540.0f, 0);
        /* on the round of the pill's left end, at the cursor's depth 225 */
        obj_pos(R_CURSOR, cursor_x(g_rowx[sel], PILL_S1_TIP, HROW_PILL_SCALE), ny, 225.0f);
        obj_show(R_CURSOR, !g_pick && !off);
        return;
    }
    if (g_sc == SC_BROWSE) { obj_show(R_CURSOR, 0); return; }
    /* vertical rows: enabled rows from y = 100 down, 40 apart; more than 7 scroll as OPTIONS does */
    int nen = 0, before = 0;
    for (int i = 0; i < g_nrows; i++) if (g_rowon[i]) { if (i < sel) before++; nen++; }
    f32 top, sely;
    if (nen <= 7) { top = 100.0f; sely = 100.0f - 40.0f * (f32)before; }
    else {
        f32 sy = 75.0f - (f32)before * 165.0f / (f32)(nen - 1);
        sely = sy * 1.3325f;
        top = (f32)pp_f2i_s32(sy * 1.3325f + (f32)(before * 40));
    }
    int moving = 0;
    f32 y = top;
    for (int i = 0; i < g_nrows; i++) {
        int lab = R_ROW + i, val = R_VAL + i;
        ease_flip(lab, i == sel);
        if (!g_rowon[i]) { obj_show(lab, 0); obj_show(val, 0); g_rowa[i] = 0; continue; }
        f32 cy = REC(lab)->xf.pos_y;
        f32 ny = g_snap ? y : follow(&g_spd[0], cy, y, 0.0f, 540.0f, &moving);
        u32 al = edge_alpha(ny);
        f32 ang = REC(lab)->angle;
        if (g_rows[i].kind == 1) {
            row_pill(lab, -90.0f, ny, 300.0f, 1.0f, 1.0f, ang, al);
            REC(val)->angle = ang;
            row_pill(val, 150.0f, ny * 31.0f / 30.0f, 310.0f, 1.0f, 1.0f, ang, al);
            snap_rec(lab, LABEL_DY);
            g_rowx[i] = -90.0f;
        } else {
            row_pill(lab, 0.0f, ny, 300.0f, 1.0f, 1.0f, ang, al);
            snap_rec(lab, LABEL_DY);
            g_rowx[i] = 0.0f;
        }
        g_rowy[i] = ny; g_rowa[i] = al;
        y -= 40.0f;
    }
    if (!moving) g_spd[0] = 0.0f;
    /* cursor follows the selected row, at depth 225 (y scaled 225 / 300), left of the pill */
    {
        OnlineRec *r = REC(R_CURSOR);
        /* on the round of the selected pill's left end: a label + value row's label pill or a single pill, both BUTTON_S3G1 (the
         * label pill at x -90: the coin at x -160, as on OPTIONS) */
        f32 cx = cursor_x(g_rowx[sel], PILL_S3_TIP, 1.0f);
        f32 ty = sely * 0.75f, cy = r->xf.pos_y;
        f32 ny = g_snap ? ty : follow(&g_spd[1], cy, ty, 180.0f, 540.0f, 0);
        obj_pos(R_CURSOR, cx, ny, 225.0f);
        obj_show(R_CURSOR, 1);
    }
}
static void update_fixed(void)
{
    obj_show(R_TITLE, 1); obj_show(R_BBADGE, 1); obj_show(R_BARROW, 1);
    obj_show(R_ABADGE, 1); obj_show(R_AARROW, 1);
}

/* ---- input ------------------------------------------------------------------ */
#define B_START 0x1u
#define B_A     0x2u
#define B_B     0x4u
#define B_Z     0x80u
#define B_L     0x100u
#define B_R     0x200u
#define B_UP    0x400u
#define B_DOWN  0x800u
#define B_LEFT  0x1000u
#define B_RIGHT 0x2000u
static void step_sel(int dir)
{
    int n = g_nrows, s = g_sel[g_sc];
    for (int k = 0; k < n; k++) {
        s = (s + dir + n) % n;
        if (g_rowon[s]) break;
    }
    g_sel[g_sc] = s;
}
static int wrap(int v, int d, int lo, int hi) { v += d; if (v > hi) v = lo; if (v < lo) v = hi; return v; }
static void create_change(int row, int d)
{
    switch (row) {
    case CR_NAME: entry_open(ENTRY_ROOM_NAME, g_cname); break;
    case CR_VIS: g_cpriv ^= 1; break;
    case CR_MAX: g_cs.max_seats = wrap(g_cs.max_seats, d, 2, ONLINE_MAX_SEATS); break;
    case CR_MODE: {
        int had_ai = mode_has_ai(g_cs.mode);
        g_cs.mode = wrap(g_cs.mode, d, 0, ONLINE_MODE_COUNT - 1);
        if (g_cs.track >= online_track_count(g_cs.mode)) g_cs.track = 0;
        /* NEW: CATCH UP came or went: the rows after it changed kind (a label + value pill, or the CREATE ROOM button), so the screen's
         * pills are built again for the new rows (the frame handler rebuilds a freed screen) */
        if (mode_has_ai(g_cs.mode) != had_ai) screen_free();
        break; }
    case CR_TRACK: g_cs.track = wrap(g_cs.track, d, 0, online_track_count(g_cs.mode) - 1); break;
    case CR_LAPS: g_cs.laps = wrap(g_cs.laps, d, 1, 8); break;
    case CR_TEAMS: g_cs.teams ^= 1; break;
    case CR_POINTS: g_cs.points = wrap(g_cs.points, d, 1, 50); break;
    case CR_MINUTES: g_cs.minutes = wrap(g_cs.minutes, d, 1, 15); break;
    case CR_AIFILL: g_cs.ai_fill ^= 1; break;
    case CR_AILEVEL: g_cs.ai_level = wrap(g_cs.ai_level, d, 0, 2); break;
    case CR_CATCHUP: g_cs.catch_up ^= 1; break;
    }
}
static const char ROOM_SUFFIX[] = " ROOM";
/* a new room's name before the player types one: "<PLAYER NAME> ROOM", the name alone when that is longer than a room name may be
 * (online_link.h ONLINE_ROOM_NAME_MAX), "RACER ROOM" with no name yet */
static void room_name_default(void)
{
    const char *name = g_state.player_name;

    if (name[0] == 0) snprintf(g_cname, sizeof g_cname, "RACER ROOM");
    else if (strlen(name) + strlen(ROOM_SUFFIX) <= ONLINE_ROOM_NAME_MAX) snprintf(g_cname, sizeof g_cname, "%s%s", name, ROOM_SUFFIX);
    else snprintf(g_cname, sizeof g_cname, "%s", name);
}
static void create_open(int edit_room)
{
    g_edit_room = edit_room;
    if (edit_room) {
        g_cs = room()->settings;
        snprintf(g_cname, sizeof g_cname, "%s", room()->name);
        g_cpriv = room()->is_private;
    } else {
        online_settings_default(&g_cs);
        if (!g_cname_typed) room_name_default();
    }
    g_sel[SC_CREATE] = 0;
    go(SC_CREATE);
}
static void create_submit(void)
{
    OnlineAction a;
    memset(&a, 0, sizeof a);
    a.kind = g_edit_room ? ONLINE_ACT_SETTINGS : ONLINE_ACT_CREATE;
    a.settings = g_cs;
    if (!mode_has_ai(g_cs.mode)) a.settings.catch_up = 1;   /* NEW: no CATCH UP row there: the room's default (ON), which nothing reads */
    a.is_private = g_cpriv;
    a.region = ONLINE_REGION_US_EAST;
    snprintf(a.text, sizeof a.text, "%s", g_cname);
    post(&a);
    if (g_edit_room) go(SC_LOBBY);
    else enter_lobby_when_seated(SC_CREATE);
}
static void browse_refresh(void)
{
    OnlineAction a;
    memset(&a, 0, sizeof a);
    a.kind = ONLINE_ACT_BROWSE;
    a.filter_mode = g_fmode;
    a.filter_region = g_fregion;
    post(&a);
    g_bsel = g_btop = 0;
}
static void browse_open(void)
{
    g_bfocus = 0;
    browse_refresh();
    go(SC_BROWSE);
}
static void quick_match(void)
{
    OnlineAction a;
    memset(&a, 0, sizeof a);
    a.kind = ONLINE_ACT_QUICK;
    a.filter_mode = a.filter_region = -1;
    post(&a);
    enter_lobby_when_seated(SC_ONLINE);
}
static void join_room(const OnlineRoomSummary *r)
{
    OnlineAction a;
    memset(&a, 0, sizeof a);
    a.kind = ONLINE_ACT_JOIN;
    snprintf(a.room_id, sizeof a.room_id, "%s", r->id);
    post(&a);
    enter_lobby_when_seated(SC_BROWSE);
}
static void leave_room(int to)
{
    post_kind(ONLINE_ACT_LEAVE, 0, 0);
    go(to);
}
/* the host's seat pick: the human seats other than the player's */
static int pick_step(int from, int dir)
{
    for (int k = 1; k <= ONLINE_MAX_SEATS; k++) {
        int s = (from + dir * k + 2 * ONLINE_MAX_SEATS) % ONLINE_MAX_SEATS;
        if (room()->seats[s].kind == ONLINE_SEAT_HUMAN && !room()->seats[s].is_you) return s;
    }
    return -1;
}
static void pick_input(u32 b, u32 rp)
{
    if (b & (B_B | B_Z)) { snd_ok(b); g_pick = 0; return; }
    if (rp & (B_UP | B_LEFT)) { snd_move(rp); g_pick_seat = pick_step(g_pick_seat, -1); }
    else if (rp & (B_DOWN | B_RIGHT)) { snd_move(rp); g_pick_seat = pick_step(g_pick_seat, 1); }
    if (g_pick_seat < 0) { g_pick = 0; return; }
    if (b & B_A) { snd_ok(b); post_kind(ONLINE_ACT_KICK, g_pick_seat, 0); g_pick = 0; }
    else if (b & B_R) { snd_ok(b); post_kind(ONLINE_ACT_HAND_HOST, g_pick_seat, 0); g_pick = 0; }
}

static void input(void)
{
    u32 b = any_edge, rp = any_repeat | (b & (B_UP | B_DOWN | B_LEFT | B_RIGHT));
    int sel = g_sel[g_sc];
    if (g_entry != ENTRY_NONE) { entry_input(); return; }
    if (g_wait_room) {                          /* a join is in flight: B gives up on it */
        if (b & B_B) { snd_ok(b); g_wait_room = 0; }
        return;
    }
    if (g_sc == SC_BROWSE) {
        int n = g_state.room_count;
        if (b & B_B) { snd_ok(b); if (g_bfocus) g_bfocus = 0; else go(SC_ONLINE); return; }
        if (b & B_R) { snd_move(b); g_bfocus ^= 1; return; }
        if (b & B_L) { snd_ok(b); entry_open(ENTRY_CODE, ""); return; }              /* JOIN BY CODE */
        if (b & B_Z) { snd_ok(b); browse_refresh(); return; }                        /* REFRESH */
        if (g_bfocus) {
            if (rp & (B_UP | B_DOWN)) { snd_move(rp); g_bfsel ^= 1; }
            else if (rp & (B_LEFT | B_RIGHT)) {
                int d = (rp & B_LEFT) ? -1 : 1;
                snd_side(rp);
                if (g_bfsel == 0) g_fmode = wrap(g_fmode, d, -1, ONLINE_MODE_COUNT - 1);
                else g_fregion = wrap(g_fregion, d, -1, ONLINE_REGION_COUNT - 1);
                browse_refresh();
            } else if (b & (B_A | B_START)) { snd_ok(b); g_bfocus = 0; }
            return;
        }
        if (n == 0) return;
        if (g_bsel >= n) g_bsel = n - 1;
        if (b & (B_A | B_START)) { snd_ok(b); join_room(&g_state.rooms[g_bsel]); return; }
        if (rp & B_UP) { snd_move(rp); g_bsel = (g_bsel + n - 1) % n; }
        else if (rp & B_DOWN) { snd_move(rp); g_bsel = (g_bsel + 1) % n; }
        if (g_bsel < g_btop) g_btop = g_bsel;
        if (g_bsel >= g_btop + 8) g_btop = g_bsel - 7;
        return;
    }
    if (g_sc == SC_LOBBY && lobby_locked()) { g_pick = 0; return; }    /* the rows are off: no key does anything */
    if (g_sc == SC_LOBBY && g_pick) { pick_input(b, rp); return; }
    if (g_sc == SC_LOBBY && you_host() && !race_running()) {      /* the host's controls (not while the room races) */
        if (b & B_R) { snd_ok(b); create_open(1); return; }                          /* ROOM SETTINGS */
        if (b & B_Z) {                                                                 /* PLAYERS: kick / hand over host */
            int s = pick_step(room()->your_seat, 1);
            snd_ok(b);
            if (s >= 0) { g_pick = 1; g_pick_seat = s; }
            return;
        }
    }
    if (b & B_B) {
        snd_ok(b);
        if (g_sc == SC_ONLINE || g_sc == SC_TRIAL) { screen_free(); g_sc = SC_ONLINE; pp_set_next_game_state(0x10); }
        else if (g_sc == SC_LOBBY) leave_room(g_lobby_from == SC_CREATE ? SC_ONLINE : g_lobby_from);
        else if (g_sc == SC_RESULTS) go(SC_LOBBY);
        else if (g_sc == SC_CREATE && g_edit_room) go(SC_LOBBY);
        else go(SC_ONLINE);
        return;
    }
    int dirn = (rp & B_UP) ? -1 : (rp & B_DOWN) ? 1 : 0;
    if (dirn) { snd_move(rp); step_sel(dirn); return; }
    if (!g_hrow && (rp & (B_LEFT | B_RIGHT)) && g_rows[sel].kind == 1) {
        int d = (rp & B_LEFT) ? -1 : 1;
        snd_side(rp);
        if (g_sc == SC_CREATE && create_act(sel) != CR_NAME) create_change(create_act(sel), d);
        if (g_sc == SC_TRIAL) trial_change(sel, d);
        build_rows();
        return;
    }
    if (!(b & (B_A | B_START))) return;
    snd_ok(b);
    switch (g_sc) {
    case SC_ONLINE:
        if (sel == 0) browse_open();
        else if (sel == 1) create_open(0);
        else if (sel == 2) entry_open(ENTRY_CODE, "");
        else if (sel == 3) quick_match();
        else if (sel == 4) entry_open(ENTRY_NAME, g_state.player_name);
        break;
    case SC_CREATE:
        if (create_act(sel) == CR_CREATE) create_submit();
        else { create_change(create_act(sel), 1); build_rows(); }
        break;
    case SC_LOBBY:
        if (!g_rowon[sel]) break;   /* a row that is off (START RACE / READY, ROOM SETTINGS while the room races): nothing is posted */
        if (lobby_act(sel) == LB_READY) {
            if (you_host()) post_kind(ONLINE_ACT_START, 0, 0);
            else post_kind(ONLINE_ACT_READY, !you_ready(), 0);
        }
        else if (lobby_act(sel) == LB_CAR) car_change_open();
        else if (lobby_act(sel) == LB_SETTINGS) create_open(1);
        else if (lobby_act(sel) == LB_LEAVE) leave_room(g_lobby_from == SC_CREATE ? SC_ONLINE : g_lobby_from);
        else if (lobby_act(sel) == LB_WATCH) post_kind(ONLINE_ACT_WATCH, 0, 0);   /* the host takes the screen with the race (web/online) */
        break;
    case SC_TRIAL:
        if (sel == TR_START) trial_start();
        else if (sel == TR_CAR) car_change_open_for(2);
        else { trial_change(sel, 1); build_rows(); }
        break;
    case SC_RESULTS:
        if (sel == RS_NEXT) { post_kind(ONLINE_ACT_REMATCH, 0, 0); go(SC_LOBBY); }
        else if (sel == RS_CAR) car_change_open();
        else if (sel == RS_LEAVE) leave_room(SC_ONLINE);
        break;
    }
}

/* what the host's state asks of the screens: into the lobby once seated, out of it when the room is gone, the match
 * countdown and its start, the results of a finished race */
static void follow_host(void)
{
    const OnlineRoomState *r = room();
    if (g_wait_room) {
        if (r->in_room) { g_wait_room = 0; g_lobby_from = g_wait_from; g_sel[SC_LOBBY] = 0; go(SC_LOBBY); }
        else if (!g_state.busy && g_state.status[0]) g_wait_room = 0;   /* refused: the status line says why */
        return;
    }
    /* NEW: a room joined without these screens asking (the page's room link, web/online browser/online-page.ts): its lobby */
    if (r->in_room && !screens.in_room_seen && (g_sc == SC_ONLINE || g_sc == SC_BROWSE)) {
        screens.in_room_seen = 1;
        g_lobby_from = SC_ONLINE; g_sel[SC_LOBBY] = 0; go(SC_LOBBY);
        return;
    }
    screens.in_room_seen = r->in_room;
    if ((g_sc == SC_LOBBY || g_sc == SC_RESULTS) && !r->in_room) { go(SC_ONLINE); return; }
    if (g_state.match.valid && strcmp(g_state.match.match_id, g_match_seen) != 0) {
        snprintf(g_match_seen, sizeof g_match_seen, "%s", g_state.match.match_id);
        g_match_field = boot_os_field();
        g_match_started = 0;
        fprintf(stderr, "[online] match %s seat %d of %d (field %u)\n", g_state.match.match_id, g_state.match.your_seat,
                g_state.match.seat_count, g_match_field);
    }
    if (!g_state.match.valid) g_match_seen[0] = 0;
    if (g_state.match.valid && !g_match_started) {
        s32 elapsed_ms = (s32)((boot_os_field() - g_match_field) * 1000u / 60u);
        if (elapsed_ms >= g_state.match.start_in_ms) {
            g_match_started = 1;
            if (boot_online_match_start != NULL) boot_online_match_start(&g_state.match);
        }
    }
    if (g_state.results.valid && g_state.results.race_no != g_results_seen) {
        g_results_seen = g_state.results.race_no;
        if (g_sc == SC_LOBBY) { g_sel[SC_RESULTS] = 0; go(SC_RESULTS); }
    }
}

static int match_counting_down(void)
{
    if (!g_state.match.valid) return 0;
    return !g_match_started || strcmp(g_state.match.match_id, g_match_seen) != 0;   /* a new match before follow_host saw it */
}

/* NEW: the room lobby's rows are off: during the countdown, and after it until this page's race takes the screen (the match stays
 * valid for a racer until its MATCH_DONE; a page with no seat in it, a late joiner, keeps its rows) */
static int lobby_locked(void)
{
    if (match_counting_down()) return 1;
    if (!g_state.match.valid) return 0;
    for (int s = 0; s < ONLINE_MAX_SEATS; s++)
        if (g_state.match.seats[s].is_you) return 1;
    return 0;
}

/* NEW: the room races and this page's countdown (if it has one) is over: the lobby shows the race in progress, its START RACE / READY
 * off. A page that joined during the race, or came back to the lobby from it, waits for the next race. */
static int race_running(void)
{
    return g_state.room.in_room && g_state.room.phase == ONLINE_PHASE_RACING && !match_counting_down();
}

/* the running race's time (ms since its tick 0), from the host's race_ms and the fields since that state was copied; -1: unknown */
static s32 race_elapsed_ms(void)
{
    if (g_state.room.race_ms < 0) return -1;
    return g_state.room.race_ms + (s32)((boot_os_field() - screens.state_field) * 1000u / 60u);
}

void online_screens_create_settings(OnlineSettings *out) { *out = g_cs; }

int online_screens_your_place(void)
{
    for (int p = 0; p < g_state.results.count && p < ONLINE_MAX_SEATS; p++)
        if (result_is_you(&g_state.results, p)) return p;
    return -1;
}

int online_screens_car_row_kind(void)
{
    if (gstate != 0x100u || (u32)gstate_next != 0x100u) return -1;
    s32 row = ARRAY_AT(car_row_cursor, 0);
    if (row < 0 || row >= ARRAY_AT(car_row_count, 0)) return -1;
    return (int)ARRAY_AT(ARRAY_AT(car_rows, 0).kind, row);
}
int online_screens_car_team(void) { return ARRAY_AT(team_table, 0); }

int online_screens_where(void)
{
    if (gstate == 0x10u && (u32)gstate_next == 0x10u && boot_res_overlay == 1) return 512 + (int)menu_sel;   /* the MAIN MENU */
    if ((u32)gstate_next != 0x10000000u) return -1;
    return g_sc * 16 + (g_sc == SC_CREATE ? create_act(g_sel[g_sc]) : g_sel[g_sc]) + (g_entry != ENTRY_NONE ? 256 : 0);   /* CREATE: CR_* */
}

/* NEW: the host's open request (online_link_request_open: a room link the page joined, or failed to): the room lobby when the published
 * state has the player in a room, else ONLINE, whose status line says why the join failed. Waits while a name entry is open. */
static void open_on_request(void)
{
    if (g_entry != ENTRY_NONE || !online_link_take_open()) return;
    int in_room = g_state.room.in_room != 0;
    int want = in_room ? SC_LOBBY : SC_ONLINE;
    g_wait_room = 0;
    screens.in_room_seen = in_room;
    if (g_sc == want || (in_room && g_sc == SC_RESULTS)) return;
    if (g_built == -1) g_sc = want;            /* just entered (from the MAIN MENU): nothing built yet */
    else go(want);
    g_sel[want] = 0;
    if (in_room) g_lobby_from = SC_ONLINE;
    fprintf(stderr, "[online] open request: %s (field %u)\n", in_room ? "the room lobby" : "ONLINE", boot_os_field());
}

/* the online screens' per-frame handler (state 0x10000000) */
static void online_frame(void)
{
    if (gstate_latch != 1) gstate_latch = 1;
    if ((u32)gstate_next != 0x10000000u) return;   /* leaving (the main menu, the car select): the screen is already freed */
    if (online_link_read(&g_state, g_state_serial)) { g_state_serial = g_state.serial; screens.state_field = boot_os_field(); }
    records_refresh();
    if (g_sc == SC_TRIAL) trial_ask_board();
    open_on_request();
    if (g_built != g_sc) screen_build();
    input();
    if (g_built != g_sc) {                     /* left the online screens, or changed screen */
        if ((u32)gstate_next != 0x10000000u) return;
        screen_build();
    }
    follow_host();
    if (g_built != g_sc) screen_build();
    build_rows();
    update_fixed();
    update_pills();
    g_snap = 0;
}

/* ---- text layer (UI element draw callback) --------------------------------- */
/* `name` in `out` as it fits `width` pixels in the current font: whole (FIT_WHOLE); else, for a room name (`room`), without the " ROOM"
 * of the default "<NAME> ROOM" (room_name_default; FIT_NO_SUFFIX); else its longest start that fits with "..." after it, cut between two
 * letters, no space before the dots (FIT_CUT). `out` holds at least the name and the dots. */
enum { FIT_WHOLE, FIT_NO_SUFFIX, FIT_CUT };
static int fit_text(const char *name, s32 width, int room, char *out, size_t size)
{
    size_t n, suffix = strlen(ROOM_SUFFIX);

    snprintf(out, size, "%s", name);
    if (text_w(hstr(out)) <= width) return FIT_WHOLE;
    n = strlen(out);
    if (room && n > suffix && strcmp(out + n - suffix, ROOM_SUFFIX) == 0) {
        out[n -= suffix] = 0;
        if (text_w(hstr(out)) <= width) return FIT_NO_SUFFIX;
    }
    while (n > 0) {
        out[--n] = 0;
        while (n > 0 && out[n - 1] == ' ') out[--n] = 0;
        if (n + sizeof "..." > size) continue;
        memcpy(out + n, "...", sizeof "...");
        if (text_w(hstr(out)) <= width) return FIT_CUT;
        out[n] = 0;
    }
    return FIT_CUT;
}
/* the title on its pill; the room lobby's is the room's name, which stays between the pill's studs: in the title font when it fits
 * (fit_text: whole, else without " ROOM"), else in the rows' font (whole, without " ROOM", or cut with "...") */
static void draw_title(void)
{
    const OnlineRec *t = REC(R_TITLE);
    const f32 inner[3] = { t->xf.pos_x + PILL_S2_TIP - TITLE_TEXT_INSET, t->xf.pos_y, t->xf.pos_z };
    char text[ONLINE_ROOM_NAME + sizeof "..."];
    s32 x, y, right, ry;

    depth(32320.0f);
    proj(inner, &right, &ry);
    proj(&t->xf.pos_x, &x, &y);                /* the pill's own projection last: the label's y (title_pos_calc) is the pill face's */
    colour(1);
    font(13);
    if (g_sc != SC_LOBBY) { text_c(x, y, hstr(g_title)); return; }
    s32 width = 2 * (right - x);
    if (fit_text(g_title, width, 1, text, sizeof text) == FIT_CUT) {
        font(11);
        fit_text(g_title, width, 1, text, sizeof text);
    }
    text_c(x, y, hstr(text));
}
/* row i's value, in the rows' font, on its value pill (PILL_VALUE_INSET inside its tips): from x (the values' column) when it fits there,
 * else as far right as fits; a long room name (fit_text: "<NAME> ROOM" without " ROOM", or cut with "...") the same way */
static void draw_row_value(int i, s32 x, s32 y)
{
    const OnlineRec *v = REC(R_VAL + i);
    const f32 tip_l[3] = { v->xf.pos_x - PILL_S1_TIP + PILL_VALUE_INSET, v->xf.pos_y, v->xf.pos_z };
    const f32 tip_r[3] = { v->xf.pos_x + PILL_S1_TIP - PILL_VALUE_INSET, v->xf.pos_y, v->xf.pos_z };
    char text[sizeof g_rows[i].value + sizeof "..."];
    s32 left, right, ry;

    s16 ly = title_label_y;
    f32 lyf = title_label_yf;
    proj(tip_l, &left, &ry);
    proj(tip_r, &right, &ry);
    title_label_y = ly; title_label_yf = lyf;   /* the value is drawn on the label's y */
    fit_text(g_rows[i].value, right - left, g_sc == SC_CREATE && i == CR_NAME, text, sizeof text);
    s32 w = text_w(hstr(text));
    text_at(x + w <= right ? x : right - w, y, hstr(text));
}
static void draw_rows(void)
{
    if (g_entry != ENTRY_NONE) return;
    font(11);
    for (int i = 0; i < g_nrows; i++) {
        OnlineRec *r = REC(R_ROW + i);
        f32 ang = r->angle;
        if ((!g_rowon[i] && !g_hrow) || g_rowa[i] == 0) continue;   /* compact rows: an off row's text is drawn, dimmed */
        if (ang > 0.698f && ang < 2.444f) continue;            /* mid-flip: no text */
        fade((f32)g_rowa[i]);
        depth(32384.0f);
        text_shadow.shadow_color_a = text_defaults.menu_shadow_a;
        text_shadow.shadow_color_b = text_defaults.menu_shadow_b;
        colour(ang < HALF_PI ? 1 : 0x16);
        s32 x, y;
        if (g_hrow || g_rows[i].kind == 0) {          /* centred on the pill */
            const f32 at[3] = { pill_text_x(r->xf.pos_x), r->xf.pos_y, r->xf.pos_z };
            f32 face[3];
            proj(at, &x, &y);
            face_point(r, face);
            y = boot_menu_remaster ? label_y_rec(r) : label_y(face, row_dy(r));
            text_c(x, y, hstr(g_rows[i].label));
        } else {
            f32 face[3];
            proj(&r->xf.pos_x, &x, &y);
            face_point(r, face);
            y = boot_menu_remaster ? label_y_rec(r) : label_y(face, row_dy(r));
            text_at(x - 55, y, hstr(g_rows[i].label));
            draw_row_value(i, x + 90, y);
        }
    }
    fade(-1.0f);
}
/* a centred line: font 11, or the small font 12 (line_s) */
static void line_f(u32 f, s32 y, const char *s, u32 col)
{
    font(f);
    colour(col);
    text_c(160, y, hstr(s));
}
static void line_s(s32 y, const char *s, u32 col) { line_f(12, y, s, col); }
static void line_c(s32 y, const char *s, u32 col) { line_f(11, y, s, col); }
static const char *room_status_name(const OnlineRoomSummary *r)
{
    if (r->phase == ONLINE_PHASE_RACING) return "RACING";
    return r->players >= r->max_seats ? "FULL" : "OPEN";
}
static void draw_browse(void)
{
    int n = g_state.room_count;
    char b[64], t[24], name[ONLINE_ROOM_NAME + sizeof "..."];
    /* filters */
    const s32 fy = 44;
    for (int k = 0; k < 2; k++) {
        int lit = g_bfocus && g_bfsel == k;
        s32 x = k == 0 ? 20 : 164;
        cell(x, fy, 136, 14, lit ? 0x80 : 0, lit ? 0x80 : 0, lit ? 0 : 0x80, 0xC0);
    }
    depth(0.0f);
    font(11);
    for (int k = 0; k < 2; k++) {
        int lit = g_bfocus && g_bfsel == k;
        s32 x = k == 0 ? 20 : 164;
        colour(lit ? 0x16 : 1);
        text_at(x + 6, fy + 7, hstr(k == 0 ? "MODE" : "REGION"));
        const char *v = k == 0 ? (g_fmode < 0 ? "ALL" : online_mode_name(g_fmode)) : (g_fregion < 0 ? "ALL" : online_region_name(g_fregion));
        text_r(x + 130, fy + 7, hstr(v));
    }
    /* table: header + 8 rows (results-screen cells: 14 high, colour 0,0,0,C0; selection tinted) */
    static const s32 cx[] = { 6, 97, 142, 201, 244, 273 }, cw[] = { 90, 44, 58, 42, 28, 41 };   /* ROOM: a 12-letter name */
    const s32 ty = 64, rh = 14;
    for (int r = 0; r <= 8; r++) {
        int idx = g_btop + r - 1;
        if (r > 0 && idx >= n) break;
        int lit = r > 0 && idx == g_bsel && !g_bfocus;
        for (int c = 0; c < 6; c++)
            cell(cx[c], ty + r * rh, cw[c], rh - 1, 0, lit ? 0x40 : 0, lit ? 0x80 : (r == 0 ? 0x60 : 0), 0xC0);
    }
    depth(0.0f);
    font(12);
    static const char *const hdr[] = { "ROOM", "MODE", "TRACK", "PLAYERS", "PING", "STATUS" };
    colour(C_YELLOW);
    for (int c = 0; c < 6; c++)
        if (c == 4) text_r(cx[c] + cw[c] - 3, ty + 6, hstr(hdr[c])); else text_at(cx[c] + 3, ty + 6, hstr(hdr[c]));
    for (int r = 1; r <= 8; r++) {
        int idx = g_btop + r - 1;
        if (idx >= n) break;
        const OnlineRoomSummary *rm = &g_state.rooms[idx];
        int lit = idx == g_bsel && !g_bfocus;
        s32 y = ty + r * rh + 6;
        colour(lit ? 0x16 : 1);
        fit_text(rm->name, cw[0] - 6, 1, name, sizeof name);   /* whole, without " ROOM", or cut with "..." */
        text_at(cx[0] + 3, y, hstr(name));
        text_at(cx[1] + 3, y, hstr(online_mode_name(rm->mode)));
        text_at(cx[2] + 3, y, hstr(track_name(rm->mode, rm->track, t, sizeof t)));
        snprintf(b, sizeof b, "%d/%d", rm->players, rm->max_seats); text_at(cx[3] + 3, y, hstr(b));
        if (rm->ping_ms >= 0) snprintf(b, sizeof b, "%d", rm->ping_ms); else snprintf(b, sizeof b, "-");
        text_r(cx[4] + cw[4] - 3, y, hstr(b));
        const char *st = room_status_name(rm);
        colour(lit ? C_LIT : st[0] == 'O' ? C_GREEN : st[0] == 'F' ? C_RED : C_YELLOW);
        text_at(cx[5] + 3, y, hstr(st));
    }
    if (n == 0) line_s(ty + 30, g_state.busy ? "LOOKING FOR ROOMS" : "NO ROOMS FOUND", 3);
    if (g_state.status[0]) snprintf(b, sizeof b, "%s", g_state.status);
    else snprintf(b, sizeof b, "%d ROOMS  -  %s", n, g_state.region_name);
    line_s(ty + 9 * rh + 6, b, g_state.status[0] ? C_RED : 3);
    line_s(208, "A JOIN   B BACK   Z REFRESH   R FILTERS   L JOIN BY CODE", 1);
}
static void draw_lobby(void)
{
    char b[96], t[24], v[16];
    const OnlineRoomState *r = room();
    const OnlineSettings *st = &r->settings;
    int mode = st->mode;
    /* info line */
    {
        char extra[48] = "";
        if (mode == ONLINE_MODE_RACE) snprintf(extra, sizeof extra, " - %d LAPS", st->laps);
        else if (mode == ONLINE_MODE_BATTLE) snprintf(extra, sizeof extra, "%s - %d PTS - %d MIN", st->teams ? " - TEAMS" : "", st->points, st->minutes);
        else if (mode == ONLINE_MODE_STUNT) snprintf(extra, sizeof extra, " - %d MIN", st->minutes);
        char vis[40];
        /* the code has its own line (draw_room_code), unless the rows reach the foot of the screen: then it is on this line */
        if (g_nrows >= LOBBY_ROWS_FULL && r->code[0]) snprintf(vis, sizeof vis, "%s - CODE %s", r->is_private ? "PRIVATE" : "PUBLIC", r->code);
        else snprintf(vis, sizeof vis, "%s", r->is_private ? "PRIVATE" : "PUBLIC");
        if (mode_has_ai(mode)) snprintf(b, sizeof b, "%s - %s%s - AI FILL %s - %s", online_mode_name(mode), track_name(mode, st->track, t, sizeof t),
                                        extra, st->ai_fill ? "ON" : "OFF", vis);
        else snprintf(b, sizeof b, "%s - %s%s - %s", online_mode_name(mode), track_name(mode, st->track, t, sizeof t), extra, vis);
        depth(0.0f);
        line_s(40, b, 1);
    }
    /* 16 seats, two columns of 8 (results-screen cells) */
    const s32 ty = 47, rh = 10;
    font(12);
    /* a seat's columns in its cell: the number, the name, the car ("C13") and the status right-aligned at the cell's end; the car column
     * sits by the widest status the room can show now (RACING only while it races), so a name has every pixel left of it: 85 of the
     * small font, where the random names' widest measured 79 (STORMYWOMBAT). A wider typed name ends with "..." where it is cut rather
     * than run over the car. */
    s32 status_w = text_w(hstr("READY"));
    if (text_w(hstr("HOST")) > status_w) status_w = text_w(hstr("HOST"));
    if (text_w(hstr("WAIT")) > status_w) status_w = text_w(hstr("WAIT"));
    if (r->phase == ONLINE_PHASE_RACING && text_w(hstr("RACING")) > status_w) status_w = text_w(hstr("RACING"));
    if (r->phase == ONLINE_PHASE_RACING && r->race_seats != 0 && text_w(hstr("WAITING")) > status_w) status_w = text_w(hstr("WAITING"));
    const s32 status_right = 149, car_right = status_right - status_w - 2;
    /* NEW: a battle room: each player's team colour (online_battle_team: what the race gives him) as a swatch left of the car */
    const int battle = mode == ONLINE_MODE_BATTLE;
    const s32 swatch_w = 7, swatch_right = car_right - text_w(hstr("C16")) - 2;
    const s32 name_left = 16, name_right = swatch_right - (battle ? swatch_w + 3 : 0);
    for (int s = 0; s < ONLINE_MAX_SEATS; s++) {
        const OnlineSeat *seat = &r->seats[s];
        int col = s / 8, row = s % 8;
        s32 x = col == 0 ? 6 : 162;
        int picked = g_pick && s == g_pick_seat;
        int used = seat->kind == ONLINE_SEAT_HUMAN, open = seat->kind != ONLINE_SEAT_CLOSED;
        cell(x, ty + row * rh, 152, rh - 1, picked ? 0x80 : 0, seat->is_you || picked ? 0x40 : 0, used ? 0x80 : 0x30, open ? 0xC0 : 0x60);
        int team = battle && used ? online_battle_team(r->seats, ONLINE_MAX_SEATS, st->teams, s) : -1;
        if (team >= 0) {
            static const u8 team_rgb[ONLINE_TEAMS][3] = { { 0x30, 0x60, 0xFF }, { 0xF0, 0x20, 0x20 }, { 0xFF, 0xE0, 0x10 }, { 0x20, 0xD0, 0x40 } };   /* BLUE RED YELLOW GREEN */
            cell(x + swatch_right - swatch_w, ty + row * rh + 1, swatch_w, rh - 3, team_rgb[team][0], team_rgb[team][1], team_rgb[team][2], 0xFF);
        }
    }
    depth(0.0f);
    font(12);
    for (int s = 0; s < ONLINE_MAX_SEATS; s++) {
        const OnlineSeat *seat = &r->seats[s];
        int col = s / 8, row = s % 8;
        s32 x = col == 0 ? 6 : 162, y = ty + row * rh + 5;
        snprintf(v, sizeof v, "%d", s + 1);
        colour(3); text_r(x + 13, y, hstr(v));
        switch (seat->kind) {
        case ONLINE_SEAT_CLOSED: text_at(x + name_left, y, hstr("CLOSED")); break;
        case ONLINE_SEAT_OPEN: text_at(x + name_left, y, hstr("OPEN")); break;
        case ONLINE_SEAT_AI:
            text_at(x + name_left, y, hstr("AI DRIVER"));
            snprintf(v, sizeof v, "C%d", seat->car + 1); text_r(x + car_right, y, hstr(v));
            break;
        case ONLINE_SEAT_HUMAN: {
            char name[ONLINE_PLAYER_NAME + sizeof "..."];
            fit_text(seat->name, name_right - name_left, 0, name, sizeof name);   /* whole, or cut with "..." */
            colour(seat->is_you ? C_YELLOW : C_WHITE);
            text_at(x + name_left, y, hstr(name));
            snprintf(v, sizeof v, "C%d", seat->car + 1);
            colour(1); text_r(x + car_right, y, hstr(v));
            if (seat->is_host) { colour(C_YELLOW); text_r(x + status_right, y, hstr("HOST")); break; }
            if (r->phase == ONLINE_PHASE_RACING) {   /* the lobby clears ready at START */
                /* NEW: a player not in the running race (joined during it) waits for the next; race_seats 0: unknown, all racing */
                int racing = r->race_seats == 0 || ((u32)r->race_seats >> s & 1u);
                colour(racing ? C_GREEN : C_GREY); text_r(x + status_right, y, hstr(racing ? "RACING" : "WAITING"));
                break;
            }
            colour(seat->ready ? C_GREEN : C_GREY); text_r(x + status_right, y, hstr(seat->ready ? "READY" : "WAIT"));
            break; }
        }
    }
    int humans = 0, ready = 0;
    for (int s = 0; s < ONLINE_MAX_SEATS; s++)
        if (r->seats[s].kind == ONLINE_SEAT_HUMAN && !r->seats[s].is_host) { humans++; ready += r->seats[s].ready != 0; }
    if (g_state.match.valid && !g_match_started) {
        s32 left_ms = g_state.match.start_in_ms - (s32)((boot_os_field() - g_match_field) * 1000u / 60u);
        snprintf(b, sizeof b, "ALL READY - STARTING IN %d", left_ms > 0 ? (left_ms + 999) / 1000 : 0);
        line_s(133, b, C_GREEN);
    } else if (g_state.match.valid) {
        line_s(133, lobby_locked() ? "ALL READY - STARTING" : "RACE IN PROGRESS", C_GREEN);
    } else if (g_pick) {
        line_s(133, "A KICK   R HAND OVER HOST   B BACK", C_YELLOW);
    } else if (g_state.status[0]) {
        line_s(133, g_state.status, C_RED);
    } else if (race_running()) {   /* NEW: this page is not in the running race: it waits for the next, with the race's time so far */
        s32 ms = race_elapsed_ms();
        if (ms >= 0 && (mode == ONLINE_MODE_BATTLE || mode == ONLINE_MODE_STUNT) && st->minutes > 0) {
            s32 left = st->minutes * 60 - ms / 1000;
            if (left < 0) left = 0;
            snprintf(b, sizeof b, "RACE IN PROGRESS, %d:%02d LEFT - YOU'LL JOIN THE NEXT RACE", left / 60, left % 60);
        } else if (ms >= 0) {
            s32 sec = ms / 1000;
            snprintf(b, sizeof b, "RACE IN PROGRESS %d:%02d - YOU'LL JOIN THE NEXT RACE", sec / 60, sec % 60);
        } else snprintf(b, sizeof b, "RACE IN PROGRESS - YOU'LL JOIN THE NEXT RACE");
        line_s(133, b, C_GREEN);
    } else if (you_host()) {
        snprintf(b, sizeof b, "%d OF %d READY  -  Z PLAYERS", ready, humans);
        line_s(133, b, 3);
    } else {
        snprintf(b, sizeof b, "%d OF %d PLAYERS - PRESS READY WHEN YOU ARE SET", r->humans, st->max_seats);
        line_s(133, b, 3);
    }
}
/* NEW: the room's join code, on every page in the room, at the foot of the room lobby: what a friend types in JOIN BY CODE */
static void draw_room_code(void)
{
    char b[32];
    if (!room()->code[0] || g_nrows >= LOBBY_ROWS_FULL) return;   /* four rows: the code is on the info line (draw_lobby) */
    snprintf(b, sizeof b, "ROOM CODE  %s", room()->code);
    depth(0.0f);
    line_c(ROOM_CODE_Y, b, C_YELLOW);
}
/* the results row of this player: a place's seat is -1 for a drone (no seat), so only a seat in range is looked up */
static int result_is_you(const OnlineResults *res, int p)
{
    s32 seat = res->places[p].seat;
    return res->places[p].kind == ONLINE_SEAT_HUMAN && seat >= 0 && seat < ONLINE_MAX_SEATS && room()->seats[seat].is_you;
}

static void draw_results(void)
{
    char b[48], t[24];
    const OnlineResults *res = &g_state.results;
    const s32 ty = 40, rh = 10;
    const u8 *place = lang_table_string(lang_text.strs, 0x58), *time = lang_table_string(lang_text.strs, 0x340);
    int your_place = -1;
    /* battle and stunt rank by points (the kills, the stunt score), which the results carry with no time: that column shows the points */
    const int by_points = room()->settings.mode == ONLINE_MODE_BATTLE || room()->settings.mode == ONLINE_MODE_STUNT;
    /* eight places or fewer: one column, centred on the 320-wide screen; nine to sixteen: two columns of eight */
    const int ncols = res->count > 8 ? 2 : 1;
    for (int c = 0; c < ncols; c++) {
        s32 x = ncols == 1 ? (320 - 152) / 2 : c == 0 ? 6 : 162;
        cell(x, ty, 152, rh - 1, 0, 0, 0x60, 0xC0);
        for (int r = 0; r < 8; r++) {
            int p = c * 8 + r;
            int used = p < res->count, you = used && result_is_you(res, p);
            cell(x, ty + (r + 1) * rh, 152, rh - 1, 0, you ? 0x40 : 0, used && res->places[p].kind == ONLINE_SEAT_HUMAN ? 0x80 : 0x30, 0xC0);
        }
    }
    depth(0.0f);
    font(12);
    for (int c = 0; c < ncols; c++) {
        s32 x = ncols == 1 ? (320 - 152) / 2 : c == 0 ? 6 : 162;
        colour(C_YELLOW);
        text_at(x + 4, ty + 5, place);
        text_at(x + 40, ty + 5, hstr("DRIVER"));
        text_r(x + 149, ty + 5, by_points ? hstr("POINTS") : time);
        for (int r = 0; r < 8; r++) {
            int p = c * 8 + r;
            if (p >= res->count) break;
            s32 y = ty + (r + 1) * rh + 5;
            int human = res->places[p].kind == ONLINE_SEAT_HUMAN, you = result_is_you(res, p);
            if (you) your_place = p;
            /* 1ST .. 6TH are the game's strings (350..355) */
            if (p < 6) gcopy(t, sizeof t, gstr(350u + (u32)p)); else snprintf(t, sizeof t, "%dTH", p + 1);
            colour(you ? C_YELLOW : C_WHITE); text_at(x + 6, y, hstr(t));
            colour(you ? C_YELLOW : human ? C_WHITE : C_GREY); text_at(x + 40, y, hstr(res->places[p].name));
            s32 ms = res->places[p].time_ms;
            if (by_points) { snprintf(b, sizeof b, "%d", (int)res->places[p].score); text_r(x + 149, y, hstr(b)); continue; }
            /* "DNF": a player who left or dropped; a drone still racing when the last human finished has its projected time
             * (gcb_online_match.c projected_time_ms), "-" only when it never moved. The times in the game's results font (font 3, as the
             * original's standings draw them: fe10_ptres.c), whose digits are evenly spaced: font 12's are not ("3:20.10 8") */
            if (ms < 0) snprintf(b, sizeof b, human ? "DNF" : "-");
            else snprintf(b, sizeof b, "%d:%02d.%03d", ms / 60000, (ms / 1000) % 60, ms % 1000);
            if (ms >= 0) font(3);
            text_r(x + 149, y, hstr(b));
            if (ms >= 0) font(12);
        }
    }
    int mode = room()->settings.mode;
    if (your_place >= 0) {
        if (your_place < 6) gcopy(t, sizeof t, gstr(350u + (u32)your_place)); else snprintf(t, sizeof t, "%dTH", your_place + 1);
        char tn[24];
        snprintf(b, sizeof b, "%s - %s - YOU FINISHED %s", online_mode_name(mode), track_name(mode, room()->settings.track, tn, sizeof tn), t);
    } else snprintf(b, sizeof b, "%s - %s", online_mode_name(mode), track_name(mode, room()->settings.track, t, sizeof t));
    line_s(ty + 9 * rh + 3, b, 3);
}
static const char *connection_name(void)
{
    switch (g_state.connection) {
    case ONLINE_LINK_CONNECTED: return "CONNECTED";
    case ONLINE_LINK_CONNECTING: return "CONNECTING";
    case ONLINE_LINK_ERROR: return "LOBBY UNREACHABLE";
    default: return "OFFLINE";
    }
}
static void draw_hint(void)
{
    char b[64];
    depth(0.0f);
    if (g_state.status[0]) { line_c(208, g_state.status, C_RED); return; }
    snprintf(b, sizeof b, "%s - %s - %s", g_state.player_name, g_state.region_name, connection_name());
    line_c(208, b, 3);
}
/* NEW: TIME TRIAL's lines under its rows: the ghost picked (its name and result) or why there is none, the last run's posting and the
 * run against its ghost, and the keys */
static void draw_trial(void)
{
    char b[96], val[24];
    TrialGhost gh[RECORDS_ROWS + 2];
    int n = trial_ghosts(gh), gi = trial_ghost_index(gh, n);
    RecordsBoardKey k = trial_key();
    s32 y = 180;
    depth(0.0f);
    if (g_rs.status == RECORDS_BOARD_ERROR && key_same(&g_rs.key, &k)) {
        line_s(y, g_rs.message[0] ? g_rs.message : "THE BOARD CANNOT BE HAD", C_RED);
        line_s(y + 11, "RACE WITHOUT A GHOST - THE RUN MAY NOT BE POSTED", 3);
    } else if (!trial_board_ready()) {
        line_s(y, "LOADING THE BOARD", 3);
    } else if (g_rs.count == 0) {
        line_s(y, "NO ENTRIES ON THIS BOARD YET", C_YELLOW);
        line_s(y + 11, "NO GHOST TO RACE - SET THE FIRST ONE", 3);
    } else {
        const RecordsEntry *e = gh[gi].e;
        if (e) {
            records_value_text(val, sizeof val, k.metric, e->value);
            snprintf(b, sizeof b, "GHOST %s %s  -  RANK %d OF %d", gh[gi].you ? "YOUR BEST" : e->name, val, (int)e->rank, (int)g_rs.total);
            line_s(y, b, C_YELLOW);
        } else {
            records_value_text(val, sizeof val, k.metric, g_rs.entries[0].value);
            snprintf(b, sizeof b, "NO GHOST  -  BOARD BEST %s %s", g_rs.entries[0].name, val);
            line_s(y, b, 3);
        }
        if (g_rs.has_you) {
            records_value_text(val, sizeof val, k.metric, g_rs.you.value);
            snprintf(b, sizeof b, "YOUR BEST %s  -  RANK %d", val, (int)g_rs.you.rank);
        } else snprintf(b, sizeof b, "%s: NO ENTRY ON THIS BOARD YET", g_rs.player_name);
        line_s(y + 11, b, 3);
    }
    /* the last run of this screen on this board: its posting and the run against its ghost */
    if (screens.tstarted && g_rs.post.state != RECORDS_POST_NONE && key_same(&g_rs.post.key, &k)) {
        const RecordsPost *p = &g_rs.post;
        records_value_text(val, sizeof val, k.metric, p->value);
        switch (p->state) {
        case RECORDS_POST_POSTING: snprintf(b, sizeof b, "LAST RUN %s  -  POSTING", val); break;
        case RECORDS_POST_POSTED: snprintf(b, sizeof b, "LAST RUN %s  -  POSTED, RANK %d%s", val, (int)p->rank, p->improved ? "  NEW BEST" : ""); break;
        case RECORDS_POST_FAILED: snprintf(b, sizeof b, "LAST RUN %s  -  NOT POSTED", val); break;   /* why: the line below */
        default: snprintf(b, sizeof b, "LAST RUN NOT FINISHED  -  NOTHING POSTED"); break;
        }
        line_s(y - 26, b, p->state == RECORDS_POST_FAILED ? C_RED : C_GREEN);
        records_vs_ghost_text(b, sizeof b, p);
        if (b[0]) line_s(y - 15, b, C_GREEN);
    }
    line_s(y + 26, "LEFT RIGHT CHANGE   A SELECT   B BACK", 1);
}
static void draw_entry(void)
{
    static const char *const what[] = { "", "NAME", "ROOM NAME", "ROOM CODE" };
    s16 saved_nplayers = nplayers;
    cell(70, 60, 180, 120, 0, 0, 0x60, 0xC0);
    depth(0.0f);
    line_c(52, what[g_entry], C_YELLOW);
    nplayers = 1;                               /* the entry's box is the one-player results layout's */
    hs_entry_draw(0);
    nplayers = saved_nplayers;
    line_s(190, "A LETTER   B DELETE   START DONE", 1);
}
static void draw_wait(void)
{
    depth(0.0f);
    if (g_wait_room) line_s(190, g_state.status[0] ? g_state.status : "JOINING ROOM", g_state.status[0] ? C_RED : C_GREEN);
}
/* the draw function of the text layer's blit (the callback 0x807E0F00 of layout_callbacks: this screen is not in the original) */
s32 online_draw(Blit *elem)
{
    (void)elem;
    g_pool = 0;
    depth(0.0f);
    justify_v = 1;
    justify = 0;
    draw_title();
    if (g_sc == SC_BROWSE) draw_browse();
    else if (g_sc == SC_LOBBY) { draw_lobby(); draw_room_code(); }
    else if (g_sc == SC_RESULTS) draw_results();
    draw_rows();
    if (g_sc == SC_TRIAL && g_entry == ENTRY_NONE) draw_trial();
    if (g_sc == SC_ONLINE && !g_wait_room) draw_hint();
    if (g_entry != ENTRY_NONE) draw_entry();
    else draw_wait();
    justify_v = 3;
    justify = 0;
    fade(-1.0f);
    shadow_default();
    depth(-1.0f);
    return 1;
}

/* ---- dispatcher with the one extra branch ------------------------------------ */
static void main_menu_row5(void)
{
    /* row 5 enabled (as if the image's table byte were 1); its label is boot_online_row_label's */
    menu_row_enabled[5] = 1;
    /* NEW: row 8 (the ROM's hidden PATH EDITOR, an empty case like WEB SITE's) is TIME TRIAL while a records host runs trials */
    menu_row_enabled[8] = (s8)trials_on();
}
/* the label of main-menu rows 5 (ONLINE) and 8 (TIME TRIAL) while the online option is on (boot_menu.c row_label), else NULL */
static const char S_TRIAL_LABEL[] = "TIME TRIAL";
const u8 *boot_online_row_label(s32 row)
{
    if (!boot_online_on) return NULL;
    if (row == 5) return (const u8 *)S_ONLINE_LABEL;
    if (row == 8 && trials_on()) return (const u8 *)S_TRIAL_LABEL;
    return NULL;
}
static int g_init;
static void host_init(void)                 /* once the machine is powered on */
{
    for (int i = 0; i < NREC; i++) g_rec[i].handle = -1;
    if (!online_link_has_host()) online_demo_install();   /* no host: the demo provider */
    g_init = 1;
}
/* NEW: START is A on the front-end screens whose START handler ignores the highlighted row (Return is START on the keyboard; X is
 * A). Each case leaves START alone where it means something of its own: a name entry, an open dialog, a confirm.
 *   PLAYERS (0x20): a player choosing (sub-state 0) on NAME, CAR CHOICE or OPTIONS (rows 11-13): START took the car and left the row
 *     unopened; on the car rows and DEFAULT CAR it stays the quick accept it is.
 *   CIRCUIT (0x4000), no dialog and no trophy: START started the first circuit (or did nothing) whatever row was highlighted.
 *   RECORDS (0x2000), the profile list with no dialog or confirm: START left for the MAIN MENU instead of opening the profile.
 * OPTIONS, AUDIO and VIDEO keep START as B's "done" (A selects nothing there); the title, mode, track and car select and the results
 * already take START as A. */
s32 fe_players_choosing_row(s32 p);   /* boot_players.c */
static void front_end_start_is_a(u32 s)
{
    if ((u32)gstate_next != s) return;
    if (s == 0x20u) {
        for (s32 p = 0; p < num_humans && p < 4; p++) {
            PlayerRec *pl = &ARRAY_AT(players, p);
            s32 row = fe_players_choosing_row(p);
            if (row >= 11 && row <= 13 && (pl->edge & B_START)) pl->edge = (pl->edge & ~B_START) | B_A;
        }
    } else if (s == 0x4000u) {
        if (cir_spin == 0 && cir_code_dialog == 0 && cir_confirm_dialog == 0 && (any_edge & B_START))
            any_edge = (any_edge & ~B_START) | B_A;
    } else if (s == 0x2000u) {
        if (records_page == 0 && dlg_a == 0 && dlg_c == 0 && records_confirm == 0 && (any_edge & B_START))
            any_edge = (any_edge & ~B_START) | B_A;
    }
}
/* the front-end dispatcher's pre hook (game/input/fe_screen_dispatch.c): the online screens' frame, or the main menu's row 5 */
static int online_frame_pre(int *menu)
{
    if (!g_init) host_init();
    u32 s = gstate;
    /* NEW: the host's open request (online_link_request_open): the title, the after-title screen and the attract mode leave for the
     * MAIN MENU (boot_menu_request, boot.h), once their state is at rest; the MAIN MENU below takes its ONLINE row */
    int open = !g_car_select && online_link_open_requested();
    boot_menu_request = open && (u32)gstate_next == s && (s == 0x40000000u || s == 4u || s == 8u);
    if (s & 0x10000000u) {                     /* the online screens (NEW) */
        online_frame();
        pp_screen_point_lists_scroll();
        pp_pak_note_scan(0, 0);
        return 1;
    }
    *menu = s == 0x10u && boot_res_overlay == 1;
    if (*menu) {
        main_menu_row5();
        /* START is A on every row: the menu's own START handler picks row 0 (PLAYERS) whatever row is highlighted, and Return is
         * START on the keyboard, so Return on OPTIONS or ONLINE opened PLAYERS. On row 0 the two are the same confirm. */
        if (any_edge & B_START) any_edge = (any_edge & ~B_START) | B_A;
        /* NEW: the open request, once the menu is up and at rest: its ONLINE row's confirm (the post hook then opens the screens); the
         * frame's presses are the request's */
        if (open && menu_ready != 0 && gstate_latch == 1 && (u32)gstate_next == 0x10u) {
            any_edge = 0;
            menu_sel = 5u;
            menu_action = 1;
        }
    } else {
        front_end_start_is_a(s);
    }
    return 0;
}
/* the post hook: A on row 5: the ROM's case is empty, the menu tore itself down
 * ( = 0) and stays in state 0x10: go to the online screens. While CHANGE CAR runs the game's car select, its exit
 * comes back here. */
static void online_frame_post(int menu)
{
    if (g_car_select) { car_select_watch(); return; }
    if (menu && menu_ready == 0 && menu_sel == 5u &&
        gstate == 0x10u && (u32)gstate_next == 0x10u) {
        g_sc = SC_ONLINE; g_built = -1; g_sel[SC_ONLINE] = 0;
        pp_set_next_game_state(0x10000000u);
    } else if (menu && menu_ready == 0 && menu_sel == 8u && gstate == 0x10u && (u32)gstate_next == 0x10u && trials_on()) {
        /* NEW: TIME TRIAL: the ROM's case is empty as row 5's; the online screens' TIME TRIAL */
        g_sc = SC_TRIAL; g_built = -1;
        trial_open();
        pp_set_next_game_state(0x10000000u);
    }
}

void boot_online_install(void)
{
    if (!boot_online_on) return;
    fe_online_frame_pre = online_frame_pre;
    fe_online_frame_post = online_frame_post;
    fprintf(stderr, "[boot] online screens on (NEW, not original behaviour): MAIN MENU row 5 ONLINE, state 0x10000000\n");
}

/* ---- the remastered menus (NEW, not original behaviour) ------------------------------------------------------------------------
 * The hosts' high-quality look (gcb_set_view_detail; on by default with the remaster pack) turns this on; off it is the ROM's screens.
 * Every screen's labels (the ROM's and the online ones) are drawn at a pill's projected position; title_pos_calc then takes the label's
 * y from the middle of the face the pill shows (label_face) and text_draw.c centres the label's capitals on it to the quarter pixel
 * (the ROM's truncated projection of the pill's centre and the fonts' own offsets put the labels -1.5 .. +2 N64 pixels off the faces of
 * the remaster's pills, depending on the row and the screen). And the main menu's player-count coin is drawn round (boot_menu.c
 * fe_menu_update: the ROM scales its x by 0.6 and its y, z by the bar's scale, an oval the N64 coin's mottled texture hid and the
 * remaster's ringed one shows; round at the oval's height). */
#include "render/scene_native.h"
u8 boot_menu_remaster;
extern int (*title_label_face)(const f32 *node, const f32 *gfx, f32 out[3]);
extern s16 title_label_y;      /* title_pos_calc.c: the notes of the last pill label it placed (text_draw.c) */
extern f32 title_label_yf;
extern u8 title_label_back;
static int is_pill_record(u16 id)
{
    static const char *const names[] = { "BUTTONG1", "BUTTON_S0G1", "BUTTON_S1G1", "BUTTON_S2G1", "BUTTON_S3G1", "BUTTON_S4G1",
                                         "BUTTON_S5G1", "BUTTON_S6G1", "BUTTON_S7G1", "BUTTON_S8G1" };
    for (u32 k = 0; k < sizeof names / sizeof names[0]; k++) {
        s32 r = pp_res_record_find_by_name((const u8 *)names[k], (s8)(id >> 10), (s8)(id >> 10), 0);   /* the node's bank */
        if (r >= 0 && (u16)r == id) return 1;
    }
    return 0;
}
/* NEW: when `node` is the position of a pill's transform, the middle of the face the pill shows: model y 35 (the front face, 1) or -64
 * (the back face a selected pill shows after its half turn, 2), whichever is nearer the camera (the matrix's second row is the model's y,
 * in model units / 16); 0 for any other point */
static int label_face(const f32 *node, const f32 *gfx, f32 out[3])
{
    s32 i;
    SCENE_NODE_SEARCH(i) {
        const ModelRec *n = &SCENE_NODE(i);
        if (n->id == 0xFFFF || n->obj == NULL || &n->obj->pos_x != node) continue;
        if (!is_pill_record(n->id)) return 0;
        const f32 *m = n->obj->m;
        f32 best = 0.0f;
        int shown = 1;
        for (int side = 0; side < 2; side++) {
            f32 yf = (side ? -64.0f : 35.0f) / 16.0f, pt[3], d[3], p[3];
            for (int k = 0; k < 3; k++) pt[k] = node[k] + m[3 + k] * yf;
            for (int k = 0; k < 3; k++) d[k] = pt[k] - gfx[9 + k];
            mat3_mul_vec3(d, p, gfx);
            if (side == 0 || p[2] < best) { best = p[2]; memcpy(out, pt, sizeof pt); shown = side + 1; }
        }
        return shown;
    }
    return 0;
}
void boot_menu_remaster_set(int on)
{
    boot_menu_remaster = on != 0;
    title_label_face = boot_menu_remaster ? label_face : NULL;
}

/* NEW (the online version): every static of the screens, this machine's own (gcb_view_regions): the screens' state, its player's name and room,
 * the host's published state it copied, the text pool and the records of its models */
void boot_online_view_regions(void (*add)(void *user, const void *p, size_t n), void *user)
{
    add(user, &boot_online_on, sizeof boot_online_on);
    /* the remastered menus (boot_menu_remaster_set): this machine's look, set from the drawing instance's settings whenever they come (the
     * web worker takes them from the page at its own time). In the match's state they split the peers: a page whose look reached its
     * worker after the warm-up's return to the start kept 1 where the others had the start's 0 (8-page races, desync from tick 30) */
    add(user, &boot_menu_remaster, sizeof boot_menu_remaster);
    add(user, &title_label_face, sizeof title_label_face);
    add(user, &title_label_y, sizeof title_label_y);
    add(user, &title_label_yf, sizeof title_label_yf);
    add(user, &title_label_back, sizeof title_label_back);
    add(user, &boot_online_match_start, sizeof boot_online_match_start);
    add(user, g_rec, sizeof g_rec);
    add(user, g_spd, sizeof g_spd);
    add(user, g_pool_bytes, sizeof g_pool_bytes);
    add(user, &g_pool, sizeof g_pool);
    add(user, &g_state, sizeof g_state);
    add(user, &g_state_serial, sizeof g_state_serial);
    add(user, &screens, sizeof screens);
    add(user, &g_entry, sizeof g_entry);
    add(user, &g_entry_saved, sizeof g_entry_saved);
    add(user, &g_car_select, sizeof g_car_select);
    add(user, &g_car_saved_mode, sizeof g_car_saved_mode);
    add(user, &g_car_saved_profile, sizeof g_car_saved_profile);
    add(user, &g_car_saved_choice, sizeof g_car_saved_choice);
    add(user, &g_rs, sizeof g_rs);
    add(user, &g_rs_serial, sizeof g_rs_serial);
    add(user, &g_desc, sizeof g_desc);
    add(user, g_rowy, sizeof g_rowy);
    add(user, g_rowx, sizeof g_rowx);
    add(user, g_rowa, sizeof g_rowa);
    add(user, &g_init, sizeof g_init);
}
