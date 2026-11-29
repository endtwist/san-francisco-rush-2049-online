/*
 * race_load_slots_reset — resets the resource slots on a change into a race or the front end.
 *
 * Takes the loader lock queue (a message the queue still holds is drained, then the token is put back), waits for the gfx task count to reach 0
 * (the wait would spin forever on the host, so it hands time on through race_load_spin_hook, which the boot host sets), clears the
 * scene, sprite, transform and primitive counters, the full-screen viewport, the scene root and scale, releases every resource slot that holds data and
 * is not active, numbers the language slot (one past the last slot with data), compacts the heap and initialises the language strings.
 *
 * ROM: 0x800A5BB8 (372 bytes)  race_load_slots_reset
 * Native: the counters are scene_node_count, ui_sprite_list.sprite_count, xform_count and prim_pool.count; the slots are res_slots[] (ResSlot), the
 * language slot lang.language, the word scene_misc_state.bbox_slot_count after the task records and the viewport record default_view. The lock queue is the loader lock of service_queues.h.
 * The callees are direct calls.
 *
 * heap_compact=memory/heap_compact.c, lang_init=frontend/lang_init.c
 */
#include "native/layout.h"
#include "native/service_queues.h"
void scene_view_nodes_reset(void);   /* render/scene_node_create.c: the view's nodes (render/scene_native.h) */


void race_load_slots_reset(void);
void viewport_fullscreen_set(void);
void hud_obj_pool_init(void);
void res_slot_release(s32 i);
void pp_heap_compact(Heap *hint);
void pp_lang_init(void);

extern void (*race_load_spin_hook)(void);

#define RESOURCE_SLOTS 64

static void spin_gfx_count(void)
{
    while (taskcount != 0) {
        if (!race_load_spin_hook)
            pp_fault("race_load: gfx task count != 0 and no host spin hook (only the threaded boot can wait here)", (u32)taskcount);
        race_load_spin_hook();
    }
}

void race_load_slots_reset(void)
{
    OSMesg msg;
    s32 i;

    if (osRecvMesg(service_queue(SERVICE_QUEUE_LOADER_LOCK), &msg, OS_MESG_NOBLOCK) == -1)
        osRecvMesg(service_queue(SERVICE_QUEUE_LOADER_LOCK), &msg, OS_MESG_BLOCK);
    osSendMesg(service_queue(SERVICE_QUEUE_LOADER_LOCK), NULL, OS_MESG_BLOCK);
    spin_gfx_count();
    scene_node_count = 0;
    scene_misc_state.bbox_slot_count = 0;
    ui_sprite_list.sprite_count = 0;
    xform_count = 0;
    prim_pool.count = 0;
    scene.root = -1;
    scene_view_nodes_reset();
    viewport_fullscreen_set();
    scene_scale.view_scale = 1.0f;
    viewport_lights_layout = 0;
    viewport_ptr = &default_view;
    hud_obj_pool_init();
    for (i = 0; i < RESOURCE_SLOTS; i++) {
        const ResSlot *slot = &res_slots[i];

        if (slot->data != NULL && slot->active == 0)
            res_slot_release(i);
    }
    lang.language = 0;
    for (i = 0; i < RESOURCE_SLOTS; i++)
        if (res_slots[i].data != NULL)
            lang.language = (u8)(i + 1);
    pp_heap_compact(NULL);
    pp_lang_init();
}
