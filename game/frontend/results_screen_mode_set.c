/*
 * results_screen_mode_set — switches the post-race screen to a new mode.
 *
 * Does nothing when mode equals results_screen_mode. Otherwise it removes the looping blit (results_loop_blit), tears down the old mode (modes 1 and 3
 * release each player's box, 2 the sound box, 4 and 5 their boxes), stores the new mode and sets it up: 0 frees the results boxes, 1 and 3 create the
 * per-player boxes, 2 creates the sound box, 4 the title and two panel boxes (and runs ghost_record_match for each ghost), 5 prepares the standings
 * text (results_standings_text) and creates the title and table boxes. It ends by creating a multi-blit from results_blit and keeping its handle.
 *
 * ROM: 0x800F1210 (1816 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/array_idx.h"
#include "native/lang_table.h"
#include "native/mutexes.h"
#include "frontend/text_native.h"
void RemoveBlit(Blit *blit);
void bv_deadline_set(f32 secs);   /* boot/boot_vi.c: the frame deadline */
Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);
void pp_results_standings_text(void);
void pp_results_boxes_free(void);
void pp_ghost_record_match(s32 idx);

/* the box rectangles table has four player counts of four rectangles */
#define RESULTS_BOX_ROWS 16

/* a registered box handle: released and cleared when set */
static void box_clear(UiBox **handle)
{
    if (*handle != NULL) {
        ui_box_release(*handle);
        *handle = NULL;
    }
}

static UiBox *box_create(s32 x, s32 y, s32 right, s32 bottom, u32 colour)
{
    return pp_ui_box_create(x, y, right, bottom, colour, 0, 0, 0);
}

/* a box for each human player's rectangle of the current player count (0xB0 is the panel colour) */
static void player_boxes_make(void)
{
    s32 i;

    for (i = 0; i < race_local_humans(); i++) {   /* the panels of the players on this machine (race_seats.h) */
        UiBox **handle = &results_boxes[array_idx(i, 4)].handle;
        const ResultsBox *rect;

        if (*handle != NULL)
            continue;
        rect = &results_player_boxes[array_idx((nplayers - 1) * 4 + i, RESULTS_BOX_ROWS)];
        *handle = box_create(rect->x, rect->y, rect->w + rect->x, rect->h + rect->y, 0xB0u);
    }
    bv_deadline_set(600.0f);
}

/* the title box: centred on the width of the string `obj` */
static UiBox *title_box_make(const u8 *obj)
{
    s32 width = pp_text_width(obj, -1);
    s32 line = pp_text_line_height();
    s32 half = width / 2;

    return box_create(0x98 - half, 6, half + 0xA8, line + 0xE, 0xB0u);
}

void pp_results_screen_mode_set(s32 mode)
{
    s32 cur = results_screen_mode;
    s32 shown;
    s32 i;

    if (mode == cur)
        return;
    if (results_loop_blit != NULL) {
        RemoveBlit(results_loop_blit);
        results_loop_blit = NULL;
        cur = results_screen_mode;
    }
    switch (cur) {                                   /* tear down the old mode */
    case 1:
    case 3:
        for (i = 0; i < race_local_humans(); i++)
            box_clear(&results_boxes[array_idx(i, 4)].handle);
        break;
    case 2:
        box_clear(&results_sound_box.sound_handles);
        break;
    case 4:
        for (i = 0; i < 3; i++)
            box_clear(&results_menu_boxes[i].handle);
        break;
    case 5:
        for (i = 0; i < 2; i++)
            box_clear(&results_title_boxes[i].handle);
        break;
    }
    results_screen_mode = mode;
    shown = mode;
    switch (mode) {                                  /* set up the new mode */
    case 0:
        pp_results_boxes_free();
        shown = results_screen_mode;
        break;
    case 1:
    case 3:
        player_boxes_make();
        shown = results_screen_mode;
        break;
    case 2:
        results_sound_box.sound_handles = box_create(0x53, 0x46, 0xED, 0x88, 0xC0u);
        bv_deadline_set(600.0f);
        shown = results_screen_mode;
        break;
    case 4:
        if (results_menu_boxes[0].handle == NULL) {
            font_set_guarded(0xD);
            results_menu_boxes[0].handle = title_box_make(results_title_text);
        }
        if (results_menu_boxes[1].handle == NULL) {
            s32 line;

            font_set_guarded(0xA);
            line = pp_text_line_height();
            results_menu_boxes[1].handle = box_create(0x5B, 0x33, 0xE5, line * 3 + 0x3B, 0xB0u);
        }
        if (results_menu_boxes[2].handle == NULL) {
            s32 line;

            font_set_guarded(0xA);
            line = pp_text_line_height();
            results_menu_boxes[2].handle = box_create(0x5B, 0x6A, 0xE5, line * 5 + 0x72, 0xB0u);
        }
        bv_deadline_set(600.0f);
        ghost_save_row = 0;
        ghost.save_port = 0;
        for (i = 0; i != 4; i++)
            pp_ghost_record_match(i);
        shown = results_screen_mode;
        break;
    case 5:
        results.record_kind = game_mode == 2 ? 2 : 0;
        pp_results_standings_text();
        if (results_title_boxes[0].handle == NULL) {
            const u8 *obj;

            font_set_guarded(0xD);
            obj = lang_table_string(lang_text.strings, (u32)bytes_be16(lang_text.header, 0x36) * 4u + (u32)(results.record_kind * 4));
            results_title_boxes[0].handle = title_box_make(obj);
        }
        if (results_title_boxes[1].handle == NULL)
            results_title_boxes[1].handle = box_create(8, 0x4B, 0x138, 0xC8, 0xB0u);
        bv_deadline_set(game_mode == 2 ? 30.0f : 15.0f);
        shown = results_screen_mode;
        break;
    }
    if (shown != 0)
        results_loop_blit = pp_NewMultiBlit(0, 0, &results_blit, 1);
}
