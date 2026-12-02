/*
 * race_spectate -- a spectator's view of an online race (NEW, the online version; race/race_spectate.h).
 *
 * The switch moves view 0's camera as the game's own viewed-car cycle does (player_update.c viewed_car_cycle: views[0].player and the cars'
 * view slots), and starts the new car's chase camera afresh (init_view3, init_steady_move_cam: the camera members of its CarData and the
 * view's chase records, all view state). The banner is drawn through the game's own text path, as the name tags are (render/name_tags.c).
 */
#include "native/types.h"
#include "race/race_spectate.h"
#include "race/race_seats.h"
#include "native/array_bounds.h"
#include "native/array_idx.h"
#include "native/view_pass.h"
#include "frontend/text_native.h"
#include <string.h>

void init_view3(CarData *gc);
void init_steady_move_cam(CarData *car);
s32 pp_text_font_set(s32 selection);
void pp_text_lock_acquire(void);
void pp_text_lock_release(void);
void pp_text_depth_set(f32 value);
void pp_text_mode_set(u32 first, u32 second);
void pp_set_text_rgba(u8 a, u8 b, u8 c, u8 d);
void pp_text_draw(s16 x, s16 y, const u8 *object);
void pp_ui_draw_flags_clear(u32 mask);
s16 pp_text_line_height(void);

#define BANNER_FONT 0xC          /* the HUD's small font (the name tags', the stunt HUD's) */
#define BANNER_TOP_SHARE 0.05f   /* the banner's first line this far down the screen, centred: clear of the speedometer and the place counter */
#define BANNER_LINE_GAP 2        /* pixels between the banner's lines */
#define HINT_BOTTOM_SHARE 0.93f  /* the switch hint's line this far down the screen */
#define DRONE_NAME "AI DRIVER"   /* a drone's car, as the room lobby names an AI seat */

s32 race_spectate_cars(void)
{
    s32 n = race_car_slots();

    return n < RACE_SEATS ? n : RACE_SEATS;
}

s32 race_spectate_car(void)
{
    return race_view_watched_car();
}

s32 race_spectate_watch(s32 car)
{
    View *view = &ARRAY_AT(views, 0);
    s32 old;

    if (car < 0) {
        race_view_car_set(-1);
        return -1;
    }
    if (car >= race_spectate_cars() || ARRAY_AT(cars, car).in_game == 0)
        return race_view_watched_car();
    view_pass_enter();   /* the camera of this machine's view (native/view_pass.h) */
    old = (u8)view->player;
    if (old != car) {
        CarData *was = &ARRAY_AT(game_car, old);
        CarData *rec = &ARRAY_AT(game_car, car);

        was->view_slot = -1;
        rec->view_slot = 0;
        view->player = (s8)car;
        init_view3(rec);
        init_steady_move_cam(rec);
    }
    view_pass_leave();
    race_view_car_set(car);
    return car;
}

s32 race_spectate_step(s32 direction)
{
    s32 n = race_spectate_cars(), car = race_view_watched_car(), k;

    if (car < 0)
        car = race_view_car(0);
    for (k = 1; k <= n; k++) {
        s32 next = ((car + (direction < 0 ? -k : k)) % n + n) % n;

        if (ARRAY_AT(cars, next).in_game != 0)
            return race_spectate_watch(next);
    }
    return race_view_watched_car();
}

static void upper(u8 *out, const u8 *in, s32 max)
{
    s32 i;

    for (i = 0; i + 1 < max && in[i] != 0; i++)
        out[i] = (u8)(in[i] >= 'a' && in[i] <= 'z' ? in[i] - 'a' + 'A' : in[i]);
    out[i] = 0;
}

s32 race_spectate_info(u8 *name, s32 name_max, s32 *place, s32 *lap, s32 *laps)
{
    s32 car = race_view_watched_car();
    s32 player;

    if (car < 0)
        return 0;
    player = race_player_of_car(car);
    if (name != NULL && name_max > 0) {
        const u8 *racer = player >= 0 ? race_seat_name(player) : NULL;

        upper(name, racer != NULL && racer[0] != 0 ? racer : (const u8 *)DRONE_NAME, name_max < SEAT_NAME_LEN + 1 ? name_max : SEAT_NAME_LEN + 1);
    }
    *place = ARRAY_AT(game_car, car).place + 1;
    *laps = total_laps > 0 ? total_laps : 0;
    *lap = ARRAY_AT(cars, car).laps + 1;
    if (*laps > 0 && *lap > *laps)
        *lap = *laps;
    return 1;
}

/* "3RD" for place 3 */
static void ordinal(char *out, s32 n)
{
    static const char *const suffix[4] = { "TH", "ST", "ND", "RD" };
    s32 k = (n % 100 >= 11 && n % 100 <= 13) || n % 10 > 3 ? 0 : n % 10;
    s32 i = 0;

    if (n >= 10)
        out[i++] = (char)('0' + n / 10 % 10);
    out[i++] = (char)('0' + n % 10);
    memcpy(out + i, suffix[k], 3);
}

static void line(s32 x, s32 y, const char *text, u8 r, u8 g, u8 b)
{
    static const s8 outline[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
    s32 k;

    pp_set_text_rgba(0, 0, 0, 192);
    for (k = 0; k < 4; k++)
        pp_text_draw((s16)(x + outline[k][0]), (s16)(y + outline[k][1]), (const u8 *)text);
    pp_set_text_rgba(r, g, b, 255);
    pp_text_draw((s16)x, (s16)y, (const u8 *)text);
}

void race_spectate_banner_draw(void)
{
    u32 old_justify = justify, old_justify_v = justify_v;
    f32 old_depth = text_depth.depth;
    u32 old_color = text.color;
    u32 old_draw_flags = ui_draw_flags;
    u8 name[SEAT_NAME_LEN + 1];
    char status[48], place_text[8];
    s32 place, lap, laps, old_font, height, x, y;

    if (!race_spectate_info(name, sizeof name, &place, &lap, &laps))
        return;
    ordinal(place_text, place);
    if (laps > 0) {
        char lap_text[16];
        s32 i = 0;

        memcpy(lap_text, "LAP ", 4);
        i = 4;
        if (lap >= 10)
            lap_text[i++] = (char)('0' + lap / 10 % 10);
        lap_text[i++] = (char)('0' + lap % 10);
        lap_text[i++] = '/';
        if (laps >= 10)
            lap_text[i++] = (char)('0' + laps / 10 % 10);
        lap_text[i++] = (char)('0' + laps % 10);
        lap_text[i] = 0;
        strcpy(status, (const char *)name);
        strcat(status, "  ");
        strcat(status, place_text);
        strcat(status, "  ");
        strcat(status, lap_text);
    } else {
        strcpy(status, (const char *)name);
        strcat(status, "  ");
        strcat(status, place_text);
    }
    pp_text_lock_acquire();
    old_font = pp_text_font_set(BANNER_FONT);
    pp_text_lock_release();
    height = pp_text_line_height();
    pp_text_mode_set(1, 0);   /* centred on x; y is the text's top */
    pp_text_depth_set(0.0f);
    x = (s32)video.width / 2;
    y = (s32)((f32)video.height * BANNER_TOP_SHARE);
    line(x, y, "SPECTATING", 255, 220, 0);
    line(x, y + height + BANNER_LINE_GAP, status, 255, 255, 255);
    line(x, (s32)((f32)video.height * HINT_BOTTOM_SHARE) - height, "LEFT / RIGHT: OTHER CAR", 200, 200, 200);
    pp_set_text_rgba((u8)(old_color >> 24), (u8)(old_color >> 16), (u8)(old_color >> 8), (u8)old_color);
    pp_text_depth_set(old_depth);
    if (!(old_draw_flags & 16))
        pp_ui_draw_flags_clear(16);
    justify = old_justify;
    justify_v = old_justify_v;
    pp_text_lock_acquire();
    pp_text_font_set(old_font);
    pp_text_lock_release();
}
