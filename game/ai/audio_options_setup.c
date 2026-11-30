/*
 * audio_options_setup -- builds the audio options screen and starts its sound.
 *
 * Measures the layout (audio_options_layout_measure). When any of the debug_flags bits of the full-screen mask is set it also creates the scene nodes
 * for the twelve option records that do not have one yet, sets their textures, prepares three 3x3 matrices (tilted by a constant angle and scaled) with
 * fixed positions, resets the particle state, and builds the multi-blit descriptor; with no flag set it builds a different two-element blit instead.
 * Then it clears the race state, copies the current selection and, when the selected row is 1 or 2, sends a sound command, sets the playback speed from
 * the music volume option / 10 and registers the sync entry for the selected value (value 12 registers entry 6 with debug flags, otherwise starts the
 * selected music). Finally marks the screen open.
 *
 * The twelve records are audio_options_row_data[] (64 bytes each: scene node handle, angle, matrix and position, the Xform the node draws with);
 * record 8 is the selector. The blit descriptors are audio_options_blits.
 * A scene node that scene_node_create could not make (-1) takes no node tag.
 *
 * ROM: 0x800D71D0
 */
#include "native/mutexes.h"
#include "native/array_bounds.h"
void pp_view_records_reset_all(void);
void pp_audio_options_layout_measure(void);
SndCmdSlot *snd_cmd_alloc(void);   /* audio/snd_cmd_alloc.c */
void *pp_MBOX_FindTexture_Err(const char *name, s16 *out, s8 lo, s8 hi, s32 err);
s32 scene_node_create(s32 id, void *object, s16 parent, s32 flags);
s32 pp_res_record_find_by_name(const u8 *name, s8 first, s8 last, s8 complain);   /* frontend/res_record_find_by_name.c */
void controller_and_player_input_clear(void);
void pp_sync_entry_register(s32 arg0, s32 arg1);
void music_start_selected(s32 mode);
void mat3_scale(const f32 (*src)[3], f32 (*dst)[3], f32 scale);
void mat3_tilt_x(f32 angle, f32 (*uv)[3]);
void pp_snd_master_volume_queue(f32 blend, f32 amount, s32 first, s32 second);
void pp_scene_node_tex_set(s16 node_index, const NlTexture *texture, s32 word);

static const f32 identity[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };   /* the 3x3 identity matrix */

Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);
void pp_view_frame_quads_create(void);

/* the resource name of each entry of audio_options_res_names */
static const char *const res_name_text[9] = {
    "BUTTON_S3G1", "BUTTON_S1G1", "BUTTON_S2G1", "CURSORG1", "AB_BUTTONG1", "ARROW_BGG1", "ARROW_FGG1", "BAR_BGG1", "BAR_FGG1",
};
/* the names of the textures of records 8, 9 and 11 */
#define TEX_NAME_SELECTOR "CURSOR"
#define TEX_NAME_ROW_9 "B1"
#define TEX_NAME_ROW_11 "BUTTON_TITLE"

#define AUDIO_DEBUG_MASK 0x7C03FFFEu   /* the debug flag bits that select the full screen */
#define AUDIO_ROWS 12
#define AUDIO_BLIT_FULL 0              /* audio_options_blits[0]: the one-element group of the full screen */
#define AUDIO_BLIT_SMALL 1             /* audio_options_blits[1..2]: the two-element group of the small screen */

void pp_audio_options_setup(void);

/* the texture record of the named texture in the loaded banks (its id word is not used) */
static const NlTexture *texture_find(const char *name)
{
    s16 id;

    return (const NlTexture *)pp_MBOX_FindTexture_Err(name, &id, 0, (s8)(lang.language - 1), 1);
}

/* the 3x3 matrix of record k */
static f32 *row_mat(int k)
{
    return ARRAY_AT(audio_options_row_data, k).mat;
}

/* the scene node handle of record k */
static s32 row_node(int k)
{
    return ARRAY_AT(audio_options_row_data, k).handle;
}

static void row_node_set(int k, s32 id)
{
    ARRAY_AT(audio_options_row_data, k).handle = id;
}

void pp_audio_options_setup(void)
{
    s32 k;
    u32 keep;
    s32 id;
    s32 flags;
    s32 name;
    f32 ang;
    s32 n;
    SndCmdSlot *cmd;

    options_sync.synced = 1;
    pp_audio_options_layout_measure();
    if (gstate & AUDIO_DEBUG_MASK) {
        pp_view_frame_quads_create();
        keep = audio_options_row_color;
        for (k = 0; k < AUDIO_ROWS; k++) {
            if (row_node(k) == -1) {
                memcpy(row_mat(k), identity, sizeof identity);
                name = pp_res_record_find_by_name((const u8 *)ARRAY_AT(res_name_text, ARRAY_AT(audio_options_rows, k).res_name_index), 0,
                                                  (s8)(lang.language - 1), 1);
                flags = ARRAY_AT(audio_options_rows, k).res_name_index == 0 || ARRAY_AT(audio_options_rows, k).res_name_index == 1 ||
                        ARRAY_AT(audio_options_rows, k).res_name_index == 2 ? 270336 : 0;
                id = scene_node_create(name, row_mat(k), -1, flags);
                row_node_set(k, id);
                if (id >= 0)
                    ARRAY_AT(models, id).v3C = keep;
            }
        }
        pp_scene_node_tex_set((s16)audio_options_row_data[8].handle, texture_find(TEX_NAME_SELECTOR), -1);
        pp_scene_node_tex_set((s16)audio_options_row_data[9].handle, texture_find(TEX_NAME_ROW_9), -1);
        memcpy(row_mat(9), identity, sizeof identity);
        ang = audio_options_row_tilt;
        mat3_tilt_x(ang, (f32 (*)[3])(row_mat(9)));
        audio_options_row_data[9].anchor_pos[1] = audio_options_row_y;
        audio_options_row_data[9].anchor_pos[2] = 1.0e2f;
        audio_options_row_data[9].anchor_pos[0] = audio_options_row_9_x;
        mat3_scale((const f32 (*)[3])(row_mat(9)), (f32 (*)[3])(row_mat(9)), 0.5f);
        memcpy(row_mat(10), identity, sizeof identity);
        mat3_tilt_x(ang, (f32 (*)[3])(row_mat(10)));
        audio_options_row_data[10].anchor_pos[1] = audio_options_row_y;
        audio_options_row_data[10].anchor_pos[2] = 1.0e2f;
        audio_options_row_data[10].anchor_pos[0] = audio_options_row_10_x;
        pp_scene_node_tex_set((s16)audio_options_row_data[11].handle, texture_find(TEX_NAME_ROW_11), -1);
        memcpy(row_mat(11), identity, sizeof identity);
        mat3_tilt_x(ang, (f32 (*)[3])(row_mat(11)));
        audio_options_row_data[11].anchor_pos[1] = 115.0f;
        audio_options_row_data[11].anchor_pos[0] = 0.0f;
        audio_options_row_data[11].anchor_pos[2] = 2.0e2f;
        audio_options.rows_built = 1;
        audio_options.snap = 1;
        pp_view_records_reset_all();
        audio_options.blit = pp_NewMultiBlit(0, 0, &audio_options_blits[AUDIO_BLIT_FULL], 1);
    } else {
        audio_options.blit = pp_NewMultiBlit(0, 0, &audio_options_blits[AUDIO_BLIT_SMALL], 2);
    }
    controller_and_player_input_clear();
    audio_options.leave_state = 0;
    audio_options.song = options.song;
    if (audio_options.selected_row == 1 || audio_options.selected_row == 2) {
        mutex_take(MUTEX_SOUND);
        cmd = snd_cmd_alloc();
        if (cmd != NULL)   /* NEW (online): a full command pool posts nothing (snd_cmd_send) */
            cmd->kind = 1;
        mutex_give(MUTEX_SOUND);
        snd_cmd_send(cmd);
        pp_snd_master_volume_queue((f32)options.music_volume / 1.0e1f, audio_options_music_amount, 1, 0);
        n = audio_options.song;
        if (n < 12) {
            pp_sync_entry_register(n, 1);
        } else if (n == 12) {
            if (gstate & AUDIO_DEBUG_MASK)
                pp_sync_entry_register(6, 1);
            else
                music_start_selected(0);
        }
    }
    audio_options.open = 1;
}
