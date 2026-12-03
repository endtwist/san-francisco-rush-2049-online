/*
 * view_state.c -- the state of this machine's views (view_state.h). NEW, not original behaviour.
 */
#include "race/view_state.h"
#include <string.h>
#include "native/types.h"
#include "native/layout.h"
#include "native/heap.h"
#include "native/service_queues.h"
#include "race/race_seats.h"
#include "render/scene_native.h"
#include "render/ghost_car.h"
#include "render/name_tags.h"
#include "audio/musyx/musyx_os.h"
#include "native/hw.h"

void hw_task_blocks_region(const void **p, size_t *n);   /* audio/musyx/hw_task_submit.c */
void render_vertex_buffers_region(const void **p, size_t *n);   /* render/render_view.c */
void frame_display_lists_region(const void **p, size_t *n);   /* frontend/gfx_frame_begin.c */
void frame_wide_blocks_region(const void **p, size_t *n);   /* frontend/gfx_frame_begin.c */
void scene_emit_last_region(const void **p, size_t *n);   /* frontend/ui_frame_draw.c */
void battle_hud_carried_region(const void **p, size_t *n);   /* battle/src/battle_hud2.c */
void stunt_board_region(const void **p, size_t *n);   /* battle/src/stunt_board.c */
void race_own_lead_region(const void **p, size_t *n);   /* race/race.c: the watched car's lead call */
void snd_frame_lead_region(const void **p, size_t *n);   /* audio/musyx/snd_audio_frame.c: the sound side's lead on the play position */
void snd_start_trace_region(const void **p, size_t *n);   /* audio/snd_play.c: the development trace of the sounds started */

/* the roots (native_layout.c) of the view side */
static const char *const view_roots[] = {
    /* the frame being drawn: the graphics task, the display list's cursors and the objects it draws from */
    "taskrec", "gfx_frame", "gfxp", "xform_pool", "billboard_mtx", "look_mtx", "view_mtx", "scaled_view_mtx", "track_render", "gfx_stunt_map_misc",
    "poly_vertices_0", "poly_vertices_1", "poly_vertices_2", "poly_vertices_3",
    "palette_cache",   /* the color table the display list loaded last (render/tex_tlut_load.c) */
    /* the views and their cameras */
    "views", "chase_follow_timer", "steady_cam_leg", "steady_cam_leg_time", "steady_cam_pos", "view3_blend_skip", "view3_last_lift_dir",
    "view3_last_offset_dir", "view3_lift_timer", "wheel_contact_avg", "wheel_contact_count",
    "camera_list", "camera_list_ptrs", "chase_cam", "chase_cam_axis", "rear_view_blend", "view_follow_lag", "fixed_camera_pos",
    "path_follow_covered", "path_follow_point", "path_follow_route", "path_follow_start_clock", "path_follow_start_point",
    "view_float_table_a", "view_float_table_b",
    /* the drawing's pools and their high-water marks */
    "prim_pool_high_water", "xform_peak", "ui_sprite_peak", "scene_extra", "dl_patch", "bbox_vertices", "dl_buffers", "poly_records", "vtx_cursor", "prim_pool",
    /* the skid marks: a full pool gives up the mark farthest from the camera (physics/car_skids_update.c); the pool's nodes */
    "skid_marks", "skid_pool", "effect_objs", "scorch_ring",
    /* the HUD's 2D sprites: their records and draw slots (positions, images) */
    "blits", "input_buffer", "ui_sprites",
    /* the HUD's text: its font, colour and cursor, and the palette the display list loaded last for it (frontend/ui_palette_set.c) */
    "text", "ui_palette_img",
    /* the HUD's blits and the UI's drawing state: its boxes (the finish panel's), clip, fill, loaded image and draw mode */
    "hud", "ui", "ui_boxes", "ui_clip_x0", "ui_clip_x1", "ui_clip_y0", "ui_clip_y1", "ui_draw_flags", "ui_fill_alpha", "ui_fill_rgb",
    "ui_ia_color", "ui_loaded_image", "ui_loaded_tile", "ui_prim_depth", "ui_sprite_list", "ui_textlut_state", "ui_dl_index",
    /* the HUD's animations and icons */
    "battle_hud", "battle_lock", "battle_ovl_hud_marker_state", "health_color",   /* the weapon markers over each car (battle_hud3.c, drawn by a view pass) */
    "hud_coin_icon", "hud_icons", "hud_icon_angle", "battle_status_icon", "battle_team_coin", "battle_weapon_icon", "stunt_icon_ring",
    "laptime_timer",
    /* the finish camera: the race sets a car's at its finish, the circling camera of the view that shows it runs it (camera/circle_camera_around_car.c) */
    "finished", "finish_cam",
    /* the pulsing text colour: the HUD starts it at its first pulsing text, as the table's one per-frame callback (frontend/text_color_set.c) */
    "text_pulse", "text_pulse_phase", "text_pulse_started", "frame_callbacks", "frame_callbacks_1_9",   /* the lap-time popup's timers: a split sets one, the popup of the view that shows it runs it down (hud/hud_laptime_popup_anim.c) */
    "wrong_way", "wrong_way_active", "rumble_box", "stunt_bonus_timer", "clock_seconds_left", "hint_next_time", "laptime_color",
    /* the sound driver: what the listener of the view hears */
    "midi_ctrl_channels", "midi_last_note", "synth_voice_table", "synth", "synth_channels", "synth_global_variables", "synth_porta_flags",
    "sample_cache_lines", "sample_cache_buffers", "sample_cache_oldest", "sample_cache_newest", "sample_cache_free", "sample_search_key",
    "sample_search_result", "snd_engine", "snd_rand", "snd_group_stack", "snd_group_slots", "seq_nodes", "seq_free_notes", "seq_contexts", "seq",
    "voice_pool", "voice_free_links_prev_next", "voice_free_links", "voice_priority_links", "voice_channel_head", "voice_level_links",
    "voice_group_list", "voice_handle_state", "voice_release_history", "voice_req", "voice_entity_free_list", "voice_entity_active_list",
    "stream_slots", "audio_stream_slots", "snd_manager", "snd_manager_request", "snd_manager_request_sequenced", "snd_sources",
    "snd_priority_tree", "priority_tree", "snd_cmds", "snd_serials", "snd_handle", "snd_buffers", "snd_stats", "snd_voices", "snd_voices_total",
    /* the sounds' handles the simulation keeps: the sound driver's node tags (the node pool's order is the sound side's), which only go back
     * to it (snd_free, the sound's parameters); the engine and surface sound layers with them */
    "impact_snd_handle", "horn_handle", "bog_sound_handle", "layers", "car_wheel_layers", "car_sound_sets",
    /* the sound emitters (audio/sound_emitter_schedule.c): chains of sounds the game posts, which the sound side steps and frees */
    "event_list", "event_free_list",
    "pi_list", "pi_io_message",   /* the cartridge reads the sample cache asks for (what the listener hears decides which) */
    "snd_free_list", "snd_playing_list", "snd_wait_list", "snd_listener_free_list", "snd_listener_list", "audiotime", "audio_thread_record", "snd_cmd_pool", "snd_start_queue", "snd_stop_queue", "voice_req_active_list", "voice_req_free_list",
};

/* the sound driver's statics: every root of the image's [SOUND_DRIVER_FIRST, SOUND_DRIVER_END), MusyX and its hardware layer (the voices, the
 * sequencer, the 3D sound, the sample cache and the DMA requests that fill it, the command and stream slots) */
#define SOUND_DRIVER_FIRST 0x80038000u
#define SOUND_DRIVER_END 0x80056300u

#define SAMPLE_CACHE_LINE_BYTES 1536   /* audio/musyx/hw_sample_cache_init.c */
#define CODEBOOK_NODE_BYTES 256        /* audio/musyx/hw_codebook_cache_init.c */

/* the heap record types of the sound driver */
static const s32 view_record_sids[] = { SID_AudioVoiceBlock, SID_AudioBlock, SID_VoiceReq, SID_SndNode, SID_ListenerNode, SID_SndPriorityNode,
                                        SID_SampleCacheLine, SID_VoiceSlot, SID_CodebookNode, SID_PiRequest, SID_EventNode,
                                        SID_VoiceEntity };

static const LayoutRoot *root_named(const char *name)
{
    for (unsigned i = 0; i < layout_nroots; i++)
        if (layout_roots[i].name != NULL && strcmp(layout_roots[i].name, name) == 0)
            return &layout_roots[i];
    return NULL;
}

static size_t root_bytes(const LayoutRoot *r)
{
    u32 count = r->seats > r->count ? r->seats : r->count;
    return (size_t)(count ? count : 1) * r->native_stride;
}

static void add_region(void (*add)(void *, const void *, size_t), void *user, void (*region)(const void **, size_t *))
{
    const void *p;
    size_t n;

    region(&p, &n);
    add(user, p, n);
}

void view_state_regions(void (*add)(void *user, const void *p, size_t n), void *user)
{
    static const LayoutRoot *roots[sizeof view_roots / sizeof view_roots[0]];
    static int roots_found;
    unsigned i;
    const HeapRecordEntry *r;

    if (!roots_found) {
        for (i = 0; i < sizeof view_roots / sizeof view_roots[0]; i++)
            roots[i] = root_named(view_roots[i]);
        roots_found = 1;
    }
    for (i = 0; i < sizeof view_roots / sizeof view_roots[0]; i++)
        if (roots[i] != NULL)
            add(user, roots[i]->ptr, root_bytes(roots[i]));
    for (i = 0; i < layout_nroots; i++)
        if (layout_roots[i].name != NULL && layout_roots[i].n64_base >= SOUND_DRIVER_FIRST && layout_roots[i].n64_base < SOUND_DRIVER_END)
            add(user, layout_roots[i].ptr, root_bytes(&layout_roots[i]));
    add_region(add, user, frame_display_lists_region);
    add_region(add, user, frame_wide_blocks_region);
    add_region(add, user, render_vertex_buffers_region);
    add_region(add, user, scene_emit_last_region);
    add_region(add, user, hw_task_blocks_region);
    add_region(add, user, battle_hud_carried_region);
    /* the length of the audio task's command list, in the scheduler's record of it and the RSP's copy (native/hw.h): how many subframes the
     * sound side built, which its lead decides (snd_audio_frame.c) */
    add(user, &gc_aud_sctask.data_size, sizeof gc_aud_sctask.data_size);
    add(user, &hw_rsp_task()->data_size, sizeof hw_rsp_task()->data_size);
    add_region(add, user, snd_start_trace_region);   /* a development trace this machine may have (native/snd.h) */
    add_region(add, user, snd_frame_lead_region);   /* how far the sound side runs ahead of the simulation's clock (snd_audio_frame.c) */
    add_region(add, user, race_own_lead_region);   /* the lead call of the car this machine watches (race/race.c own_calls) */
    add_region(add, user, stunt_board_region);   /* the stunt leaderboard's animation (battle/src/stunt_board.c) */
    add_region(add, user, name_tags_region);   /* the name tags over the other players' cars (render/name_tags.h) */
    add_region(add, user, ghost_car_region);   /* the ghost car this machine draws (render/ghost_car.h) */
    {   /* the sound commands' queue: how many the view's sounds posted */
        const void *p;
        size_t n;
        service_queue_region(SERVICE_QUEUE_SND_CMD, &p, &n);
        add(user, p, n);
        service_queue_slots_region(SERVICE_QUEUE_SND_CMD, &p, &n);
        add(user, p, n);
        /* the sample reads' completions: the PI's reply queue and the sound driver's (whether one is still pending at the field's end) */
        service_queue_region(SERVICE_QUEUE_DMA, &p, &n);
        add(user, p, n);
        service_queue_slots_region(SERVICE_QUEUE_DMA, &p, &n);
        add(user, p, n);
        add(user, &hw_dma_queue, sizeof hw_dma_queue);
        /* the sound side's threads (the DMA list, the audio, the audio interface and the sound command threads): where each stands among the
         * threads of its priority (kernel_seq_compact) follows the work the listener's sounds gave it */
        static const ServiceThreadId sound_threads[] = { SERVICE_THREAD_DMA, SERVICE_THREAD_AUDIO, SERVICE_THREAD_AI, SERVICE_THREAD_SND_CMD };
        for (i = 0; i < sizeof sound_threads / sizeof sound_threads[0]; i++)
            add(user, &service_thread(sound_threads[i])->seq, sizeof service_thread(sound_threads[i])->seq);
        add(user, hw_dma_queue.msg, hw_dma_queue.msg != NULL ? (size_t)hw_dma_queue.msgCount * sizeof(OSMesg) : 0);
    }
    /* the per-view hidden bits of the simulation's scene nodes (flags bits 8 to 11, scene_node_hide mode 1): set for the views of this machine
     * (a car's parts in its own cockpit view, a collected coin in the collector's views), never read by the simulation; their byte */
    for (i = 0; i < SCENE_VIEW_FIRST; i++)
        add(user, (const u8 *)&models[i].flags + 1, 1);
    /* the view's scene nodes (the HUD's icons, render/scene_native.h) */
    add(user, &models[SCENE_VIEW_FIRST], sizeof models - SCENE_VIEW_FIRST * sizeof models[0]);
    add(user, &scene_view_node_count, sizeof scene_view_node_count);
    add(user, &scene_view_root, sizeof scene_view_root);
    add(user, &scene_discard_xforms[1], sizeof scene_discard_xforms[1]);   /* the view's discard record's transform */
    add(user, &track_state_block.wrong_way_time, sizeof track_state_block.wrong_way_time);
    add(user, &track_state_block.frame_callback_0, sizeof track_state_block.frame_callback_0);   /* the per-frame callback table's first slot */   /* the HUD's wrong-way timers, one per view */
    for (i = 0; i < sizeof level_objects / sizeof level_objects[0]; i++)   /* an object's sound handle (objects/anim_object_sound_*.c) */
        add(user, &level_objects[i].handle, sizeof level_objects[i].handle);
    for (i = 0; i < RACE_SEATS; i++) {   /* a car's camera: the view that shows it and the camera's mode */
        CarData *car = &game_car[i];
        add(user, &car->view_slot, (size_t)((u8 *)&car->saved_render_state - (u8 *)&car->view_slot) + sizeof car->saved_render_state);
        add(user, &cars[i].sound, sizeof cars[i].sound);   /* the car's sound handle (render/car_visuals_update.c) */
    }
    for (i = 0; (r = heap_record_nth(i)) != NULL; i++) {
        unsigned k;
        for (k = 0; k < sizeof view_record_sids / sizeof view_record_sids[0] && r->sid != view_record_sids[k]; k++) {}
        if (k == sizeof view_record_sids / sizeof view_record_sids[0])
            continue;
        add(user, r->host, (size_t)(r->count ? r->count : 1) * layout_structs[r->sid].native_size);
        if (r->sid == SID_SampleCacheLine && sample_cache_buffers != NULL)   /* the samples the cache read in, a line's bytes each */
            add(user, sample_cache_buffers, (size_t)r->count * SAMPLE_CACHE_LINE_BYTES);
        if (r->sid == SID_CodebookNode && codebook_buffers != NULL)
            add(user, codebook_buffers, (size_t)r->count * CODEBOOK_NODE_BYTES);
        add(user, r->heap->arena + r->pos, r->bytes ? r->bytes : r->stride);
    }
}

void view_sound_handle_regions(void (*add)(void *user, const void *p, size_t n), void *user)
{
    unsigned i;

    add(user, impact_snd_handle, sizeof impact_snd_handle);
    add(user, horn_handle, sizeof horn_handle);
    add(user, bog_sound_handle, sizeof bog_sound_handle);
    for (i = 0; i < sizeof layers / sizeof layers[0]; i++)
        add(user, layers[i].handle, sizeof layers[i].handle);
    for (i = 0; i < sizeof car_wheel_layers / sizeof car_wheel_layers[0]; i++)
        add(user, &car_wheel_layers[i].handle, sizeof car_wheel_layers[i].handle);
    for (i = 0; i < sizeof car_sound_sets / sizeof car_sound_sets[0]; i++) {
        add(user, car_sound_sets[i].handle, sizeof car_sound_sets[i].handle);
        add(user, &car_sound_sets[i].extra_handle, sizeof car_sound_sets[i].extra_handle);
    }
    for (i = 0; i < RACE_SEATS; i++)
        add(user, &cars[i].sound, sizeof cars[i].sound);
    for (i = 0; i < sizeof level_objects / sizeof level_objects[0]; i++)
        add(user, &level_objects[i].handle, sizeof level_objects[i].handle);
}

void view_voice_handle_regions(void (*add)(void *user, const void *p, size_t n), void *user)
{
    unsigned i;

    for (i = 0; i < sizeof car_sound_sets / sizeof car_sound_sets[0]; i++)
        add(user, &car_sound_sets[i].extra_handle, sizeof car_sound_sets[i].extra_handle);
    for (i = 0; i < sizeof car_wheel_layers / sizeof car_wheel_layers[0] && i < RACE_SEATS; i++)
        if (cars[i].kind != 2)   /* a drone's wheel voice (audio/car_sound_update.c: voice_play_3d); a player's is snd_play's */
            add(user, &car_wheel_layers[i].handle, sizeof car_wheel_layers[i].handle);
    for (i = 0; i < sizeof level_objects / sizeof level_objects[0]; i++)
        add(user, &level_objects[i].handle, sizeof level_objects[i].handle);
}
