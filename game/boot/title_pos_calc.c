/*
 * title_pos_calc — projects a 3D UI point to screen coordinates.
 *
 * The camera-space point is p = M (node - pos), with the 3x3 matrix M at the start of `gfx` and the camera position pos behind it
 * (twelve floats). The depth is clamped to at least 2.5. For the screen record idx: x = p.x / d * invx * w + nearz and
 * y = farz - p.y / d * invy * h, each stored as an s16 in xy (below -32768.0 gives 0x8000, above the float limit of its axis
 * gives 0x7FFF, else the truncated value). p goes to cam when cam is not NULL.
 *
 *
 * NEW (the remastered menus, boot_menu_remaster_set): with title_label_face set, a point that is a menu pill's position gets its y from the middle of
 * the face the pill shows (title_label_face: the front face, or a selected pill's back face after its half turn), rounded, and title_label_y / title_label_yf note that y for the text drawn there (text_draw.c). Unset (the game, the ROM oracle tests) it is the ROM's function.
 *
 * ROM: 0x800A6244
 */
#include "native/types.h"
#include "native/array_idx.h"

void mat3_mul_vec3(const f32 *vec, f32 *out, const f32 *mat);
int (*title_label_face)(const f32 *node, const f32 *gfx, f32 out[3]);
s16 title_label_y = -32768;   /* NEW: the y the last projection gave a pill's label (-32768: it was no pill's), and its exact value */
f32 title_label_yf;
u8 title_label_back;          /* NEW: ... on a selected pill's back face */
void title_pos_calc(s32 idx, const f32 *node, const f32 *gfx, f32 *cam, s16 *xy)
{
    f32 d[3], p[3], inv, x, y, label_yf = 0.0f;
    const ViewDesc *rec;
    int label = 0;

    d[0] = node[0] - gfx[9];
    d[1] = node[1] - gfx[10];
    d[2] = node[2] - gfx[11];
    mat3_mul_vec3(d, p, gfx);
    if (p[2] < 2.5f)
        p[2] = 2.5f;
    inv = 1.0f / p[2];
    ARRAY_IDX(idx, 4);
    rec = &view_projections[idx];
    x = p[0] * inv * rec->invx * rec->w + rec->nearz;
    y = rec->farz - p[1] * inv * rec->invy * rec->h;
    {
        f32 face[3], fd[3], fp[3];

        if (title_label_face != NULL && (label = title_label_face(node, gfx, face)) != 0) {   /* NEW: the remastered menus (above) */
            fd[0] = face[0] - gfx[9];
            fd[1] = face[1] - gfx[10];
            fd[2] = face[2] - gfx[11];
            mat3_mul_vec3(fd, fp, gfx);
            if (fp[2] < 2.5f)
                fp[2] = 2.5f;
            label_yf = rec->farz - fp[1] / fp[2] * rec->invy * rec->h;
            y = label_yf + 0.5f;
        }
    }
    if (x < -32768.0f)
        xy[0] = (s16)0x8000;
    else if (screen_x_limit < x)
        xy[0] = 0x7FFF;
    else
        xy[0] = (s16)pp_f2i_s32(x);
    if (y < -32768.0f)
        xy[1] = (s16)0x8000;
    else if (screen_y_limit < y)
        xy[1] = 0x7FFF;
    else
        xy[1] = (s16)pp_f2i_s32(y);
    if (title_label_face != NULL) {
        title_label_y = label && xy[1] != (s16)0x8000 && xy[1] != 0x7FFF ? xy[1] : -32768;
        title_label_yf = label_yf;
        title_label_back = label == 2;
    }
    if (cam != NULL) {
        cam[0] = p[0];
        cam[1] = p[1];
        cam[2] = p[2];
    }
}
