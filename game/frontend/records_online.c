/*
 * records_online — the online leaderboards inside the game's own records screens (NEW, not original behaviour;
 * references/front-end-screens.md "Online records"). The boards come from a host through records_link.h.
 *
 * RECORDS (fe10_ptrec.c fe_rec_screen, fe10_ptpg.c fe_records_page) opens on the online board (records_online_open): the
 * record pages of every record on the paks, online. R switches between the Controller Pak's records (the original page) and the
 * online board of the selected track; B on the online board leaves RECORDS. Online:
 *   - the TRACK row steps over the tracks that have boards (race tracks 1-6, stunt arenas 1-4);
 *   - the second row (BOARD) steps over the track's boards: race time and best lap, forward, mirrored and backward; a
 *     stunt arena has its score board;
 *   - the page shows the board's top 10, the player's own best and rank, LOADING while the host fetches and the
 *     host's message when the board cannot be had;
 *   - down from the BOARD row walks the entries; A on one opens RACE GHOST, and A again posts RECORDS_ACT_RACE_GHOST
 *     (the host starts the solo run with that entry's ghost, then gives the screen back with the posting's outcome).
 * The post-race top-5 table (postrace_screen_draw.c) of a run of the boards shows the online board with the run's
 * posting instead of the pak's table; R switches back to the pak's.
 *
 * With no host installed every entry point answers "not active" and the screens run exactly as the original.
 *
 * ROM: none (C helper)
 */
#include "fe10_pt_text.h"
#include "records_link.h"
#include "native/mutexes.h"
#include <stdio.h>

void fe_rec_page_kind(void);                 /* fe10_ptrec.c */
void fe_rec_leave(void);
void pp_set_next_game_state(s32 arg0);
void pp_ui_box_move_record(const UiBox *box, s32 x1, s32 y1, s32 x2, s32 y2);   /* frontend/ui_box_move.c */
void menu_input_sound_leftright(s32 arg0);
void menu_input_sound_updown(s32 arg0);
void pp_menu_input_sound_play(s32 arg0);
void pp_text_ellipsize_to_width(u8 *dst, const u8 *src, s16 maxWidth);

/* the game's button bits (references/input-and-controls.md) */
enum {
    BUTTON_START = 0x1, BUTTON_A = 0x2, BUTTON_B = 0x4, BUTTON_R = 0x200,
    BUTTON_UP = 0x400, BUTTON_DOWN = 0x800, BUTTON_LEFT = 0x1000, BUTTON_RIGHT = 0x2000
};
/* the records screen's track values (fe_rec_page_kind): 0-11 race tracks (even forward, odd mirrored), 20-23 stunt arenas */
enum { TRACK_VALUE_RACE_LAST = 11, TRACK_VALUE_STUNT_FIRST = 20, TRACK_VALUE_STUNT_LAST = 23 };
/* the text colours of the menus: 1 the normal one, 0x16 the selected row's */
enum { COLOUR_TEXT = 1, COLOUR_SELECTED = 0x16 };
/* NEW: the prompt, the hints and the posting in a steady yellow (the selected colour pulses dark: a prompt drawn in it can be all but
 * unreadable for a moment) */
enum { COLOUR_PROMPT = 14 };
enum { FONT_LABEL = 0xB, FONT_SMALL = 12 };   /* 12: the small letter font of the tables */
#define NO_ENTRY (-1)

/* the boards of a race track in the order the BOARD row steps over them */
static const struct { int32_t metric, direction; const char *label; } race_boards[] = {
    { RECORDS_METRIC_TIME, RECORDS_DIR_FORWARD, "RACE TIME" },
    { RECORDS_METRIC_LAP, RECORDS_DIR_FORWARD, "BEST LAP" },
    { RECORDS_METRIC_TIME, RECORDS_DIR_MIRROR, "MIRROR TIME" },
    { RECORDS_METRIC_LAP, RECORDS_DIR_MIRROR, "MIRROR LAP" },
    { RECORDS_METRIC_TIME, RECORDS_DIR_BACKWARD, "BACKWARD TIME" },
    { RECORDS_METRIC_LAP, RECORDS_DIR_BACKWARD, "BACKWARD LAP" },
};
#define RACE_BOARDS ((s32)(sizeof race_boards / sizeof race_boards[0]))

/* the online view of the RECORDS screen: this machine's own (a view region) */
static struct {
    int active;               /* the record pages show the online board */
    int board;                /* index into race_boards (race tracks) */
    int entry;                /* the selected entry, NO_ENTRY: the header rows */
    int prompt;               /* the RACE GHOST prompt is open on `entry` */
    int key_asked;            /* `asked` was posted to the host */
    RecordsBoardKey asked;
    uint32_t serial;
    RecordsState state;       /* the host's latest */
    int postrace_local;       /* the post-race table shows the pak's table (R) */
} view;

/* the host's latest state, when it published since the last read */
static void refresh(void)
{
    if (records_link_read(&view.state, view.serial))
        view.serial = view.state.serial;
}

/* ---- the board of the screen's selection ---------------------------------------------------------------------- */
static int is_stunt_value(s32 v) { return v >= TRACK_VALUE_STUNT_FIRST && v <= TRACK_VALUE_STUNT_LAST; }
static int has_board(s32 v) { return (v >= 0 && v <= TRACK_VALUE_RACE_LAST && !(v & 1)) || is_stunt_value(v); }

static RecordsBoardKey selected_key(void)
{
    RecordsBoardKey k;
    s32 v = track;

    if (is_stunt_value(v)) {
        k.metric = RECORDS_METRIC_STUNT;
        k.track = v - TRACK_VALUE_STUNT_FIRST;
        k.direction = RECORDS_DIR_FORWARD;
    } else {
        k.metric = race_boards[view.board].metric;
        k.track = v / 2;
        k.direction = race_boards[view.board].direction;
    }
    return k;
}

static int key_equal(const RecordsBoardKey *a, const RecordsBoardKey *b)
{
    return a->metric == b->metric && a->track == b->track && a->direction == b->direction;
}

/* ask the host for the selected board when it is not the one asked for last */
static void ask_board(void)
{
    RecordsBoardKey k = selected_key();
    RecordsAction a;

    if (view.key_asked && key_equal(&k, &view.asked))
        return;
    memset(&a, 0, sizeof a);
    a.kind = RECORDS_ACT_SHOW_BOARD;
    a.key = k;
    records_link_post(&a);
    view.asked = k;
    view.key_asked = 1;
    view.entry = NO_ENTRY;
    view.prompt = 0;
}

/* the board on screen is the one asked for, and the host has it */
static int board_ready(void)
{
    return view.state.status == RECORDS_BOARD_READY && key_equal(&view.state.key, &view.asked);
}

/* the track value steps to the next one that has a board */
static void track_step(s32 dir)
{
    s32 v = track;
    s32 n;

    for (n = 0; n < 30; n++) {
        v += dir;
        if (v < 0) v = TRACK_VALUE_STUNT_LAST;
        if (v > TRACK_VALUE_STUNT_LAST) v = 0;
        if (has_board(v)) break;
    }
    track = (s8)v;
    fe_rec_page_kind();
}

static void enter_online(void)
{
    s32 v = track;

    if (v >= 0 && v <= TRACK_VALUE_RACE_LAST && (v & 1)) {   /* a mirrored track's records: its mirrored board */
        track = (s8)(v - 1);
        view.board = 2;
    } else if (!has_board(v)) {
        track = 0;
    }
    fe_rec_page_kind();
    view.active = 1;
    view.entry = NO_ENTRY;
    view.prompt = 0;
    view.key_asked = 0;
    ask_board();
}

/* RECORDS opens on the online board (fe_rec_screen, with the record pages of every record open): 1 when a host is installed */
int records_online_open(void)
{
    if (!records_link_has_host())
        return 0;
    refresh();
    enter_online();
    return 1;
}

/* ---- RECORDS: input ------------------------------------------------------------------------------------------ */
int records_online_active(void) { return view.active && records_link_has_host(); }

int records_online_where(void)
{
    if (!records_online_active() || records_page != 1)
        return -1;
    return (view.entry == NO_ENTRY ? 0 : 1 + view.entry) + (view.prompt ? 16 : 0);
}

static void post_race_ghost(const RecordsEntry *e)
{
    RecordsAction a;

    memset(&a, 0, sizeof a);
    a.kind = RECORDS_ACT_RACE_GHOST;
    a.key = view.asked;
    a.value = e->car;
    memcpy(a.run_id, e->run_id, sizeof a.run_id);
    a.run_id[RECORDS_RUN_ID_LEN - 1] = 0;
    records_link_post(&a);
}

static void entries_input(u32 edge, u32 repeat)
{
    const RecordsEntry *e = &view.state.entries[view.entry];

    if (view.prompt) {
        if (edge & BUTTON_A) {
            pp_menu_input_sound_play((s32)edge);
            view.prompt = 0;
            post_race_ghost(e);
        } else if (edge & (BUTTON_B | BUTTON_START)) {
            pp_menu_input_sound_play((s32)edge);
            view.prompt = 0;
        }
        return;
    }
    if (edge & BUTTON_A) {
        pp_menu_input_sound_play((s32)edge);
        view.prompt = e->ghost != 0;   /* an entry whose ghost does not replay on this build keeps its row only */
    } else if (edge & (BUTTON_B | BUTTON_START)) {
        pp_menu_input_sound_play((s32)edge);
        view.entry = NO_ENTRY;
    } else if (repeat & BUTTON_UP) {
        menu_input_sound_updown((s32)repeat);
        view.entry--;
    } else if (repeat & BUTTON_DOWN) {
        if (view.entry + 1 < view.state.count) {
            menu_input_sound_updown((s32)repeat);
            view.entry++;
        }
    }
}

/* the record pages' input while a host is installed; 1 when it took the field's input (the original page's input is then
 * skipped), 0 when the original page handles it */
int records_online_page_input(void)
{
    u32 edge = any_edge;
    u32 repeat = any_repeat;

    if (!records_link_has_host())
        return 0;
    refresh();
    if (edge & BUTTON_R) {
        pp_menu_input_sound_play((s32)edge);
        if (view.active)
            view.active = 0;
        else
            enter_online();
        return 1;
    }
    if (!view.active)
        return 0;
    if (view.entry != NO_ENTRY) {
        if (!board_ready() || view.entry >= view.state.count) {
            view.entry = NO_ENTRY;
            view.prompt = 0;
        } else {
            entries_input(edge, repeat);
            return 1;
        }
    }
    if (edge & (BUTTON_B | BUTTON_START)) {         /* the online board is where RECORDS opens: B leaves RECORDS (MAIN MENU) */
        pp_menu_input_sound_play((s32)edge);
        fe_rec_leave();
        pp_set_next_game_state(0x10);
        return 1;
    }
    if (repeat & BUTTON_UP) {
        menu_input_sound_updown((s32)repeat);
        curt = curt == 0 ? 1 : 0;
    } else if (repeat & BUTTON_DOWN) {
        menu_input_sound_updown((s32)repeat);
        if (curt == 1 && board_ready() && view.state.count > 0)
            view.entry = 0;
        else
            curt = curt == 0 ? 1 : 0;
    } else if (repeat & (BUTTON_LEFT | BUTTON_RIGHT)) {
        s32 dir = (repeat & BUTTON_LEFT) ? -1 : 1;

        menu_input_sound_leftright((s32)repeat);
        if (curt == 0)
            track_step(dir);
        else if (!is_stunt_value(track))
            view.board = (view.board + dir + RACE_BOARDS) % RACE_BOARDS;
    }
    ask_board();
    return 1;
}

/* ---- drawing -------------------------------------------------------------------------------------------------- */
static void draw_at(s32 x, s32 y, const char *s) { pp_text_draw((s16)x, (s16)y, (const u8 *)s); }
static void draw_right(s32 x, s32 y, const char *s) { pp_text_draw(text_right_align_x((const u8 *)s, (s16)x), (s16)y, (const u8 *)s); }
static void draw_centred(s32 x, s32 y, const char *s) { text_centred(x, y, (const u8 *)s); }

/* a board's value as the game prints a time (FMT_TIME of fe10_ptpg.c), or a stunt score */
void records_value_text(char *out, size_t size, int32_t metric, int32_t value)
{
    if (metric == RECORDS_METRIC_STUNT)
        snprintf(out, size, "%d", (int)value);
    else if (value < 0)
        snprintf(out, size, "--:--.---");
    else
        snprintf(out, size, "%.2d:%.2d.%.3d", (int)(value / 60000 % 100), (int)(value / 1000 % 60), (int)(value % 1000));
}

/* the run against the ghost it raced, as one line ("" when it raced none or has no result): the ghost's name and result, and
 * by how much the run beat it or fell short (a time: lower is better; a stunt score: higher) */
void records_vs_ghost_text(char *out, size_t size, const RecordsPost *p)
{
    char ghost[24], diff[24];
    int32_t d;
    int stunt = p->key.metric == RECORDS_METRIC_STUNT;

    out[0] = 0;
    if (!p->has_ghost || p->ghost_value < 0 || (p->state != RECORDS_POST_POSTING && p->state != RECORDS_POST_POSTED &&
                                                p->state != RECORDS_POST_FAILED) || (!stunt && p->value < 0))
        return;
    records_value_text(ghost, sizeof ghost, p->key.metric, p->ghost_value);
    d = stunt ? p->value - p->ghost_value : p->ghost_value - p->value;   /* > 0: the run beat the ghost */
    if (d == 0) {
        snprintf(out, size, "GHOST %s %s  -  DEAD EVEN", p->ghost_name, ghost);
        return;
    }
    if (stunt) snprintf(diff, sizeof diff, "%d", (int)(d < 0 ? -d : d));
    else snprintf(diff, sizeof diff, "%d.%.3d", (int)((d < 0 ? -d : d) / 1000), (int)((d < 0 ? -d : d) % 1000));
    snprintf(out, size, "GHOST %s %s  -  %s BY %s", p->ghost_name, ghost, d > 0 ? "YOU BEAT IT" : "IT WON", diff);
}

static const char *metric_label(const RecordsBoardKey *k)
{
    s32 i;

    if (k->metric == RECORDS_METRIC_STUNT)
        return "STUNT SCORE";
    for (i = 0; i < RACE_BOARDS; i++)
        if (race_boards[i].metric == k->metric && race_boards[i].direction == k->direction)
            return race_boards[i].label;
    return "?";
}

/* the label the BOARD row shows on the record pages (fe_records_page, column 1) */
const u8 *records_online_board_label(void) { return (const u8 *)metric_label(&view.asked); }

/* the posting of the last run, as one line */
static void post_text(char *out, size_t size, const RecordsPost *p)
{
    char value[24];

    records_value_text(value, sizeof value, p->key.metric, p->value);
    switch (p->state) {
    case RECORDS_POST_POSTING: snprintf(out, size, "POSTING %s ...", value); break;
    case RECORDS_POST_POSTED:
        if (p->improved)
            snprintf(out, size, "POSTED %s  NEW BEST  RANK %d", value, (int)p->rank);
        else
            snprintf(out, size, "POSTED %s  RANK %d", value, (int)p->rank);
        break;
    case RECORDS_POST_FAILED: snprintf(out, size, "NOT POSTED: %s", p->message); break;
    case RECORDS_POST_NOT_RANKED: snprintf(out, size, "RUN NOT FINISHED: NOTHING POSTED"); break;
    default: out[0] = 0; break;
    }
}

/* the rows of a board from y on, `rows` of them; the selected entry (or NO_ENTRY) in the selected colour */
static s32 rows_draw(s32 x1, s32 x2, s32 y, s32 rows, s32 selected)
{
    char text[48];
    u8 name[48];
    s32 h;
    s32 i;

    pp_font_size_set(FONT_SMALL);
    h = pp_text_line_height();
    for (i = 0; i < view.state.count && i < rows; i++) {
        const RecordsEntry *e = &view.state.entries[i];
        int own = view.state.has_you && e->rank == view.state.you.rank;

        pp_text_color_set(i == selected ? COLOUR_SELECTED : own ? COLOUR_SELECTED : COLOUR_TEXT);
        if (i == selected)
            draw_at(x1, y, ">");
        snprintf(text, sizeof text, "%d", (int)e->rank);
        draw_right(x1 + 24, y, text);
        pp_text_ellipsize_to_width(name, (const u8 *)e->name, (s16)((x2 - x1) / 2));
        pp_text_draw((s16)(x1 + 32), (s16)y, name);
        records_value_text(text, sizeof text, view.state.key.metric, e->value);
        draw_right(x2 - 4, y, text);
        if (!e->ghost)
            draw_right(x2 - 76, y, "NO GHOST");   /* played on another build: its ghost does not replay here */
        y += h;
    }
    return y;
}

static void your_line(char *out, size_t size)
{
    char value[24];

    if (!view.state.has_you) {
        snprintf(out, size, "%s: NO ENTRY  (%d ON BOARD)", view.state.player_name, (int)view.state.total);
        return;
    }
    records_value_text(value, sizeof value, view.state.key.metric, view.state.you.value);
    snprintf(out, size, "%s: %s  RANK %d OF %d", view.state.player_name, value, (int)view.state.you.rank, (int)view.state.total);
}

/* the record page while the online board is shown (fe_records_page, in place of the page's drawer) */
void records_online_page_draw(void)
{
    char text[96];
    s32 x1 = 0x14, x2 = 0x12C, y = 0x5A, top = 0x56;
    s32 h;

    refresh();
    pp_text_mode_set(0, 3);
    pp_font_size_set(FONT_LABEL);
    pp_text_color_set(COLOUR_TEXT);
    snprintf(text, sizeof text, "ONLINE  %s", metric_label(&view.asked));
    draw_centred(0xA0, y, text);
    y += pp_text_line_height();
    pp_font_size_set(FONT_SMALL);
    h = pp_text_line_height();
    if (view.state.connection != RECORDS_LINK_CONNECTED && view.state.status != RECORDS_BOARD_LOADING) {
        draw_centred(0xA0, y + h, view.state.message[0] ? view.state.message : "ONLINE RECORDS NOT AVAILABLE");
        y += 3 * h;
    } else if (!key_equal(&view.state.key, &view.asked) || view.state.status == RECORDS_BOARD_LOADING ||
               view.state.status == RECORDS_BOARD_NONE) {
        draw_centred(0xA0, y + h, "LOADING ...");
        y += 3 * h;
    } else if (view.state.status == RECORDS_BOARD_ERROR) {
        draw_centred(0xA0, y + h, view.state.message);
        y += 3 * h;
    } else if (view.state.count == 0) {
        draw_centred(0xA0, y + h, "NO ENTRIES YET");
        y += 3 * h;
    } else {
        y = rows_draw(x1 + 8, x2 - 4, y, RECORDS_ROWS, view.entry);
    }
    if (board_ready()) {
        pp_text_color_set(COLOUR_TEXT);
        your_line(text, sizeof text);
        draw_centred(0xA0, y + 2, text);
        y += h + 2;
    }
    pp_text_color_set(COLOUR_PROMPT);
    if (view.prompt && board_ready() && view.entry >= 0 && view.entry < view.state.count) {
        snprintf(text, sizeof text, "RACE %s'S GHOST?  A: RACE GHOST  B: BACK", view.state.entries[view.entry].name);
        draw_centred(0xA0, y + 2, text);
        y += h + 4;
        pp_ui_box_move_record(records_box, x1, top, x2, y);
        return;
    }
    if (view.state.post.state != RECORDS_POST_NONE && key_equal(&view.state.post.key, &view.asked)) {   /* the posting, then the hint */
        post_text(text, sizeof text, &view.state.post);
        draw_centred(0xA0, y + 2, text);
        y += h + 2;
    }
    if (view.entry != NO_ENTRY && !view.state.entries[view.entry].ghost) {
        draw_centred(0xA0, y + 2, "THIS GHOST WAS RECORDED ON ANOTHER VERSION");
    } else if (view.entry != NO_ENTRY) {
        draw_centred(0xA0, y + 2, "A: RACE THIS GHOST   B: BACK   R: PAK RECORDS");
    } else if (board_ready() && view.state.count > 0) {
        draw_centred(0xA0, y + 2, "DOWN: PICK AN ENTRY TO RACE ITS GHOST   R: PAK");
    } else if (board_ready() && view.state.trials) {
        draw_centred(0xA0, y + 2, "SET THE FIRST TIME: MAIN MENU - TIME TRIAL");
    } else {
        draw_centred(0xA0, y + 2, "R: PAK RECORDS");
    }
    y += h + 4;
    pp_ui_box_move_record(records_box, x1, top, x2, y);
}

/* the hint on the original record pages while a host is installed */
void records_online_hint_draw(void)
{
    if (!records_link_has_host() || view.active)
        return;
    pp_text_mode_set(0, 3);
    pp_font_size_set(FONT_SMALL);
    pp_text_color_set(COLOUR_TEXT);
    draw_centred(0xA0, 0xD1, "R: ONLINE RECORDS");
}

/* ---- the post-race top-5 table ------------------------------------------------------------------------------- */
/* the online table is shown: a host is installed, this instance raced a run of the boards, and R did not switch to the pak's */
int records_online_postrace_active(void)
{
    if (!records_link_has_host())
        return 0;
    refresh();
    return view.state.board_run && !view.postrace_local;
}

/* the post-race screen's R: the table switches between the online board and the pak's; 1 when it took the press */
int records_online_postrace_input(void)
{
    if (!records_link_has_host())
        return 0;
    refresh();
    if (!view.state.board_run || !(any_edge & BUTTON_R))
        return 0;
    pp_menu_input_sound_play((s32)any_edge);
    view.postrace_local = !view.postrace_local;
    return 1;
}

/* the post-race table of a run of the boards: the run's posting, the board's top 5 and the player's line */
void records_online_postrace_draw(void)
{
    char text[96];
    s32 y;
    s32 h;

    refresh();
    pp_text_mode_set(0, 3);
    font_set_guarded(13);
    pp_text_color_set(COLOUR_TEXT);
    snprintf(text, sizeof text, "ONLINE %s", metric_label(&view.state.key));
    draw_centred(0xA0, 10, text);
    font_set_guarded(FONT_LABEL);
    h = pp_text_line_height();
    y = 0x34;
    pp_text_color_set(COLOUR_PROMPT);
    post_text(text, sizeof text, &view.state.post);
    draw_centred(0xA0, y, text[0] ? text : "");
    y += h + 2;
    records_vs_ghost_text(text, sizeof text, &view.state.post);   /* NEW (TIME TRIAL, RACE GHOST): the run against its ghost */
    if (text[0]) {
        pp_text_color_set(COLOUR_TEXT);
        draw_centred(0xA0, y, text);
        y += h + 2;
    }
    y += 4;
    if (view.state.status == RECORDS_BOARD_READY) {
        y = rows_draw(0x18, 0x128, y, 5, NO_ENTRY) + 4;
        pp_text_color_set(COLOUR_TEXT);
        your_line(text, sizeof text);
        draw_centred(0xA0, y, text);
    } else if (view.state.status == RECORDS_BOARD_LOADING) {
        draw_centred(0xA0, y + h, "LOADING ...");
    }
    font_set_guarded(2);
    pp_text_color_set(COLOUR_TEXT);
    draw_centred(0xA0, 0xD4, "R: PAK RECORDS");
}

void records_online_view_regions(void (*add)(void *user, const void *p, size_t n), void *user)
{
    add(user, &view, sizeof view);
}
