/*
 * hud_place_counter_draw — draws the "place/total" position counter for each car. Despite its name it is a position display for the whole race, not a
 * finish handler. For each tracked car (race_car_tracked) whose place is not locked it draws three characters: the car's place as a digit (place +
 * '1'), a "/" and the entrant count (track_state_block.nslots, plus '0'), for example "2/4" (a place or count of 10 .. 16 in a larger match:
 * two digits, "12/16"). The first digit is drawn in the car's colour (table at
 * place_counter_color, 4 bytes per car) and the others in colour 1, each twice: first a shadow one pixel right and down in colour 0. The font is 8 for one car and 5
 * for more (the last character 5 or 6). Positions come from the layout table at place_layout. It always returns 1, and draws nothing in attract mode
 * (game state bit 8), with fewer than two entrants, in game mode 1, or while the byte at hud_options is 0.
 *
 * ROM: 0x80107AF4 (1000 bytes)
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "native/mutex_ids.h"
#include "race/race_seats.h"
s32 pp_text_font_set(s32 selection);
void pp_text_depth_set(f32 value);
s32 pp_font_char_width(u16 id);
s32 race_car_tracked(s32 slot);
void pp_text_color_set(s32 mode);
void pp_set_text_rgba(u8 a, u8 b, u8 c, u8 d);

s32 hud_place_counter_draw(void);
void pp_text_draw(s16 x, s16 y, const u8 *object);

static void font(s32 n)
{
    mutex_take(MUTEX_FONT);
    pp_text_font_set(n);
    mutex_give(MUTEX_FONT);
}

/* a number as its digits: one for 0 .. 9 (the original's single character), two for the places and entrants 10 .. 16 of a larger match
 * (race_seats.h: the digits of the larger count, NEW) */
static s32 number_digits(s32 n, u8 *out)
{
    if (n < 10) {
        out[0] = (u8)(n + 48);
        return 1;
    }
    out[0] = (u8)(n / 10 + 48);
    out[1] = (u8)(n % 10 + 48);
    return 2;
}

s32 hud_place_counter_draw(void)
{
    s32 step;
    s32 p;
    s32 s6;
    s32 y0;
    s32 y1;
    s32 c;
    u8 text[5];     /* the place's digits, "/", the entrants' digits */
    u8 total[2];
    s32 total_len;
    s32 place_len;
    s32 len;
    u8 ch[2];       /* one character and its terminator */

    if ((gstate & 8) || track_state_block.nslots < 2 || game_mode == 1 || hud_options.show_lap_place_counters == 0)
        return 1;
    pp_text_depth_set(0.0f);
    justify_v = 3;
    justify = 1;
    font(nplayers == 1 ? 8 : 5);
    step = pp_font_char_width(56);
    total_len = number_digits(track_state_block.nslots, total);
    for (p = 0; p < nplayers; p++) {
        const CarData *car = &game_car[ARRAY_IDX(race_view_car(p), RACE_SEATS)];   /* the view's car (race_seats.h view seat) */
        s32 col = ARRAY_IDX(p, 7);

        if (race_car_tracked((s16)p) == 0)
            continue;
        if (car->place_locked == 1)
            continue;
        y0 = place_layout.w[ARRAY_IDX(nplayers * 8 + p * 2 - 8 + 1, 32)];
        place_len = number_digits(car->place + 1, text);
        /* a two-digit place starts one character further left, so the "/" stays where the original draws it */
        s6 = place_layout.w[ARRAY_IDX(nplayers * 8 + p * 2 - 8, 32)] - step * place_len;
        text[place_len] = 47;
        for (c = 0; c < total_len; c++)
            text[place_len + 1 + c] = total[c];
        len = place_len + 1 + total_len;
        y1 = (s16)(y0 + 1);
        y0 = (s16)y0;
        for (c = 0; c != len; c++) {
            ch[0] = text[c];
            ch[1] = 0;
            if (c <= place_len)
                font(nplayers == 1 ? 8 : 5);
            else
                font(nplayers == 1 ? 5 : 6);
            pp_text_color_set(0);
            pp_text_draw((s16)(s6 + 1), (s16)y1, ch);
            if (c < place_len)
                pp_set_text_rgba(place_counter_color[col].r, place_counter_color[col].g, place_counter_color[col].b, 255);
            else
                pp_text_color_set(1);
            pp_text_draw((s16)s6, (s16)y0, ch);
            s6 = s6 + step;
        }
    }
    justify_v = 3;
    justify = 0;
    pp_text_depth_set(-1.0f);
    return 1;
}
