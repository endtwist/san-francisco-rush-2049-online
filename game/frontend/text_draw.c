/*
 * text_draw — draws a string at x, y with the current justification.
 *
 * Centres or right-aligns x on the string width when the horizontal justification (justify) is 1 or 2, and centres y on half the line height (or
 * aligns it to the full line height) when the vertical justification (justify_v) is 1 (4). The position becomes text.x / text.y (-32768 keeps the
 * current coordinate) and the string is drawn.
 *
 * NEW (the remastered menus, boot_menu_remaster_set): text drawn at the y the last projection gave a pill's label (title_pos_calc.c
 * title_label_y) is moved so the middle of its capitals lands on the pill face's exact middle (title_label_yf): the rounding undone and the
 * font's own offset of its capitals from the y (label_cap_dy, quarter pixels, measured on the remaster's fonts), the whole pixels on y,
 * the quarters on the glyphs' rectangles (draw_tex_rect.c draw_rect_y_quarters).
 *
 * ROM: 0x800B71D4 (396 bytes)
 */
#include "native/types.h"
#include "frontend/text_native.h"
#include <math.h>

void pp_text_draw_string(const u8 *str, s16 len);    /* text_draw_string.c */
s16 pp_object_bytes23_sum(void);                     /* objects/object_bytes23_sum.c */

extern s16 title_label_y;      /* boot/title_pos_calc.c */
extern f32 title_label_yf;
extern u8 title_label_back;
extern s32 draw_rect_y_quarters; /* render/draw_tex_rect.c */

/* the quarter pixels the capitals' middle of font f sits below the y it is drawn at (measured on the remaster's fonts at 1920 x 1080: the
 * rows' fonts 10 and 11, the titles' 13), and the quarter pixels a selected pill's back face shows above its middle's projection */
static s32 label_cap_dy(s32 f)
{
    return f == 10 ? 4 : f == 11 ? -1 : f == 13 ? -2 : 0;
}
#define LABEL_BACK_DY 3

void pp_text_draw(s16 x, s16 y, const u8 *object)
{
    s32 quarters = 0;

    if (title_label_y != -32768 && y == title_label_y) {   /* NEW: a label on a pill's face (above) */
        f32 want = (title_label_yf - (f32)y) * 4.0f - (f32)label_cap_dy(text.font) - (title_label_back ? LABEL_BACK_DY : 0);
        s32 q = (s32)floorf(want + 0.5f);
        s32 whole = q >= 0 ? q / 4 : -((3 - q) / 4);

        y = (s16)(y + whole);
        quarters = q - whole * 4;
    }
    if (justify == 1)
        x = (s16)((u32)x - ((u32)pp_text_width(object, -1) >> 1));
    else if (justify == 2)
        x = (s16)((u32)x - (u32)pp_text_width(object, -1));
    if (justify_v == 1)
        y = (s16)(y - (s16)pp_object_bytes23_sum() / 2);
    else if (justify_v == 4)
        y = (s16)(y - (s16)pp_object_bytes23_sum());
    if (x != -32768)
        text.x = x;
    if (y != -32768)
        text.y = y;
    draw_rect_y_quarters = quarters;
    pp_text_draw_string(object, -1);
    draw_rect_y_quarters = 0;
}
