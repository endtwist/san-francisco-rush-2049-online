/*
 * stunt_board — the online stunt mode's live leaderboard (NEW, the online version; not original behaviour).
 *
 * In an online stunt match (game mode 4 with a view seat: race_seats.h) a compact panel in the top-right corner, below the timer's line, lists every human player:
 * rank, name and stunt score (stunt_scores[player].key, the total the stunt HUD's box and the results show), highest first. The sim is the same
 * on every peer, so the board is too. The local player's row is in the yellow the HUD uses for highlights; a score that just went up flashes;
 * when the order changes, rows slide to their new place. The panel is the game's own text (the HUD font, so the remaster's glyph cells draw it
 * crisp) on a translucent dark backing, all one screen-space element in the right third: the widescreen layout anchors it to the right edge. Its top leaves room for
 * the web page's corner buttons (fullscreen, settings), which cover the canvas's top right while the pointer moves.
 *
 * View only: it reads the sim and writes nothing of it. Its animation state (board) is this machine's own and is listed with the view state
 * (race/view_state.c: stunt_board_region), out of the sim hash.
 */
#include "race/race_seats.h"

s16 pp_text_line_height(void);
s32 pp_text_font_set(s32 selection);
void pp_text_lock_acquire(void);
void pp_text_lock_release(void);
void pp_results_cell_box_draw(s32 x, s32 width, const u8 *color, s32 y, s32 height);   /* frontend/results_cell_box_draw.c */
void pp_text_ellipsize_to_width(u8 *dst, const u8 *src, s16 maxWidth);                  /* race/text_ellipsize_to_width.c */

#define BOARD_MAX_ROWS 8          /* rows shown; past that the local player's row takes the last one */
#define BOARD_FONT 0xC            /* the HUD's small font (the stunt HUD's own with more than one view) */
#define BOARD_RIGHT 308           /* panel position in the 320 x 240 HUD space: its right edge and top */
#define BOARD_TOP 36              /* below the timer and the page's corner buttons */
#define BOARD_PAD 3
#define BOARD_RANK_W 14           /* rank column */
#define BOARD_NAME_W 78           /* name column (longer names are shortened with an ellipsis) */
#define BOARD_SCORE_W 34          /* score column, right-aligned */
#define BOARD_WIDTH (BOARD_PAD * 2 + BOARD_RANK_W + BOARD_NAME_W + BOARD_SCORE_W)
#define BOARD_LEFT (BOARD_RIGHT - BOARD_WIDTH)
#define BOARD_FLASH_FRAMES 40     /* how long a score that went up flashes */
#define BOARD_SLIDE_RATE 0.3f     /* the share of the distance to its place a row moves per frame */
enum { BOARD_WHITE = 1, BOARD_GREEN = 11, BOARD_YELLOW = 14 };   /* text colours of the game's palette (boot_online.c) */

/* this machine's animation state of the board, per player */
static struct {
    s32 shown;                    /* the board was drawn last frame (a fresh board starts with its rows in place) */
    s32 score[RACE_SEATS];        /* the score drawn last frame */
    s32 flash[RACE_SEATS];        /* frames of flashing left */
    f32 row_y[RACE_SEATS];        /* the row's drawn position, in rows from the top */
} board;

/* NEW (online, race/view_state.h): the board's animation state, this machine's own */
void stunt_board_region(const void **p, size_t *n)
{
    *p = &board;
    *n = sizeof board;
}

static s32 player_is_local(s32 player)
{
    s32 v;

    for (v = 0; v < race_local_humans(); v++)
        if (race_view_player(v) == player)
            return 1;
    return 0;
}

/* the player's name as the board shows it: upper case, at most BOARD_NAME_W wide */
static void board_name(u8 *out, s32 player)
{
    u8 upper[SEAT_NAME_LEN + 1];
    const u8 *name = race_seat_name(player);
    s32 i = 0;

    if (name != NULL)
        for (; i < SEAT_NAME_LEN && name[i] != 0; i++)
            upper[i] = (u8)(name[i] >= 'a' && name[i] <= 'z' ? name[i] - 'a' + 'A' : name[i]);
    upper[i] = 0;
    pp_text_ellipsize_to_width(out, upper, BOARD_NAME_W);
}

/* the board, drawn after the stunt HUD (battle_stunt_hud) */
static void stunt_board_draw(void)
{
    s32 order[RACE_SEATS];
    s32 count = num_humans;
    s32 rows, line, i, j, old_font, local_row = -1;
    u8 back[4] = { 0, 0, 0, 0x90 };
    u8 text[TEXT_SIZE];

    if (race_view_seat() < 0 || game_mode != 4 || count <= 0) {
        board.shown = 0;
        return;
    }
    if (count > RACE_SEATS)
        count = RACE_SEATS;
    /* the order: score, highest first; a tie keeps the player order */
    for (i = 0; i < count; i++) {
        s32 score = ARRAY_AT(stunt_scores, i).key;

        for (j = i; j > 0 && ARRAY_AT(stunt_scores, order[j - 1]).key < score; j--)
            order[j] = order[j - 1];
        order[j] = i;
    }
    rows = count < BOARD_MAX_ROWS ? count : BOARD_MAX_ROWS;
    for (i = 0; i < count; i++)
        if (player_is_local(order[i])) {
            local_row = i;
            break;
        }
    if (local_row >= rows) {   /* the local player below the rows shown: in the last row, with its own rank */
        order[rows - 1] = order[local_row];
    }

    pp_text_lock_acquire();
    old_font = pp_text_font_set(BOARD_FONT);
    pp_text_lock_release();
    line = pp_text_line_height();
    pp_text_depth_set(0.0f);
    pp_text_mode_set(0, 1);
    pp_results_cell_box_draw(BOARD_LEFT, BOARD_WIDTH, back, BOARD_TOP, BOARD_PAD * 2 + rows * line);
    for (i = 0; i < rows; i++) {
        s32 player = order[i];
        s32 score = ARRAY_AT(stunt_scores, player).key;
        s32 rank = 1;
        s32 x = BOARD_LEFT + BOARD_PAD;
        s32 y;
        s32 colour = player_is_local(player) ? BOARD_YELLOW : BOARD_WHITE;

        for (j = 0; j < count; j++)
            if (ARRAY_AT(stunt_scores, j).key > score)
                rank++;
        if (!board.shown) {
            board.row_y[player] = (f32)i;
            board.score[player] = score;
            board.flash[player] = 0;
        } else {
            board.row_y[player] += ((f32)i - board.row_y[player]) * BOARD_SLIDE_RATE;
            if (board.row_y[player] - (f32)i < 0.02f && (f32)i - board.row_y[player] < 0.02f)
                board.row_y[player] = (f32)i;
            if (score > board.score[player])
                board.flash[player] = BOARD_FLASH_FRAMES;
            board.score[player] = score;
        }
        y = BOARD_TOP + BOARD_PAD + (s32)(board.row_y[player] * (f32)line + 0.5f);
        pp_text_color_set(colour);
        {
            const RdlArg args[] = { RDL_I(rank), RDL_END };

            pp_text_sprintf(text, (const u8 *)"%i", args);
        }
        pp_text_draw((s16)x, (s16)y, text);
        board_name(text, player);
        pp_text_draw((s16)(x + BOARD_RANK_W), (s16)y, text);
        if (board.flash[player] > 0) {
            if ((board.flash[player] >> 2) & 1)
                pp_text_color_set(BOARD_GREEN);
            board.flash[player]--;
        }
        format_int(text, score);
        pp_text_draw((s16)(x + BOARD_RANK_W + BOARD_NAME_W + BOARD_SCORE_W - pp_text_width(text, -1)), (s16)y, text);
    }
    board.shown = 1;
    pp_text_color_set(BOARD_WHITE);
    pp_text_mode_set(0, 3);
    pp_text_depth_set(-1.0f);
    pp_text_lock_acquire();
    pp_text_font_set(old_font);
    pp_text_lock_release();
}
