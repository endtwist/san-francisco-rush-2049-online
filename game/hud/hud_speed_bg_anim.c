/*
 * hud_speed_bg_anim — visibility and layout of the speed background blit.
 *
 * The blit's anim_id holds the player slot in its low nibble and a mode in its high nibble: mode 1 shows the blit only with two or more players,
 * mode 2 only with fewer than two. Sets its hide byte and position accordingly, calling UpdateBlit on a change, and returns 1.
 *
 * ROM: 0x800EFEA8 (600 bytes)
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "frontend/text_native.h"
#include "race/race_seats.h"
void pp_UpdateBlit(Blit *spr);
s32 pp_font_char_width(u16 id);

s32 pp_text_font_set(s32 selection);

#define APPLY(o) pp_UpdateBlit(o)

s32 pp_hud_speed_bg_anim(Blit *obj)
{
    u32 w = obj->anim_id;                      /* the player slot in the low nibble, the mode in the high nibble */
    u32 kind = (w & 0xF0) >> 4;
    s32 idx = (s32)(w & 0xF);
    s32 n = nplayers;
    s32 hide;
    s32 cur;
    s32 sh;

    if (kind == 1 && n >= 2) hide = 1;
    else if (kind == 2 && n < 2) hide = 1;
    else hide = !(idx < n);
    cur = obj->hide;
    if (hide != cur) { obj->hide = (s8)hide; APPLY(obj); cur = obj->hide; }
    if (cur != 0) { obj->anim_func = NULL; return 1; }
    if (speedo_on == 0) hide = 1;
    else {
        s32 pl = race_view_listed_car(idx);   /* the view's car (race_seats.h view seat) */
        hide = ARRAY_AT(game_car, pl).place_locked == 1;
    }
    if (hide != cur) { obj->hide = (s8)hide; APPLY(obj); cur = obj->hide; }
    if (cur != 0) return 1;
    pp_text_font_set_locked(nplayers == 1 ? 4 : 1);
    sh = pp_font_char_width(0x38);
    n = nplayers;
    /* the entry of player idx among n players: 4 entries per player count (flat index (n - 1) * 4 + idx) */
    obj->x = (s16)(u16)((u32)ARRAY_AT(speedo_pos, (n - 1) * 4 + idx).x - (u32)sh * 2u - 2u);
    n = nplayers;
    obj->y = (s16)(u16)((u32)(n == 1) + (u32)ARRAY_AT(speedo_pos, (n - 1) * 4 + idx).y);
    obj->state = 100;
    obj->alpha = hud_bg_alpha;
    APPLY(obj);
    return 1;
}
