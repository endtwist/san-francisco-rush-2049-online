/*
 * race_init — race and car set-up at the start of a race.
 *
 * Rebuilds every car (cars[]) and race record (game_car[]) from the slot table slots[]: eight bytes per
 * slot (body, options, grid place, flags with 0x80 = present, owner kind). Owner
 * kind 0 is a drone (AI), 6 a local player and 7 an absent battle or stunt slot;
 * the others are driven from an input struct. Each present slot gets its start
 * point, bounds and radius from the body's box, and then the AI schedule is set.
 *
 * ROM: 0x800EC2F8 (1564 bytes)
 * Native: the part a car takes from the tables of the model is part_table (row 0 the default of the car, rows 1 to 4 what a local player chose, the
 * fifth table is car_tex_index); the bounds of a body are bounds[]; the input struct of a car is players[i]; the AI schedule words are ai_sched_row and
 * track_state_block.sched_row; the record a slot clears is game_car[i] and the 21 scene-node slots of the car (car_slot_table), which the original holds
 * inside the record. race_record_init and car_slots_clear are direct calls.
 *
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "render/car_native.h"   /* car_slot_table: the 21 scene-node slots of a car record */
#include "race/race_seats.h"

void pp_race_record_init(Car *car, CarData *rec);
void car_slots_clear(s32 car);

#define CARS 6                  /* car records */
#define PART_ROW_SIZE 13        /* one byte per car body in each part table */
#define SLOT_PRESENT 0x80       /* SlotStatus.flags_6_: the slot is in the race */
#define KIND_DRONE 0            /* SlotStatus.kind */
#define KIND_LOCAL 6
#define OWNER_AI 1              /* Car.kind */
#define OWNER_INPUT 2
#define PAD_KIND_A 1            /* padkind value and the input flags it sets */
#define PAD_KIND_B 2
#define INPUT_FLAGS_A 0x70
#define INPUT_FLAGS_B 0x10
#define GSTATE_ATTRACT 8

/* the pad kind of local player `player`: the four bytes of the original's table are padkind and padkind_1 .. padkind_3 in the model */
static s8 pad_kind(s32 player)
{
    switch (array_index(player, 4, __LINE__)) {
    case 0: return padkind[0];
    case 1: return (s8)padkind_1;
    case 2: return (s8)padkind_2;
    default: return (s8)padkind_3;
    }
}

/* a car body's byte of part table t on row `row` (row 0: the default of the body; rows 1 to 4: the part a local player chose) */
static s8 part_table(s32 t, s32 row, u32 body)
{
    const s8 *defaults;
    const s8 *chosen;

    switch (t) {
    case 0:
        defaults = car_trans.defaults;
        chosen = car_trans.current;
        break;
    case 1:
        defaults = car_engine.defaults;
        chosen = car_engine.current;
        break;
    case 2:
        defaults = car_tire.defaults;
        chosen = car_tire.current;
        break;
    case 3:
        defaults = car_frame.defaults;
        chosen = car_frame.current;
        break;
    default:
        return ARRAY_AT(car_tex_index, row * PART_ROW_SIZE + (s32)body);
    }
    if (row == 0)
        return ARRAY_AT_RUN(defaults, PART_ROW_SIZE, (s32)body);
    return chosen[array_index((row - 1) * PART_ROW_SIZE + (s32)body, 4 * PART_ROW_SIZE, __LINE__)];
}

static void set_options(Car *car, CarData *rec, const SlotStatus *slot)
{
    car->tune = (s8)slot->car_type;
    car->variant = (s8)slot->tune_3_;
    car->style = (s8)slot->variant_4_;
    car->data_valid = 1;
    rec->data_valid = 1;
}

static void init_slot(s32 i)
{
    Car *car = &ARRAY_AT(cars, i);
    CarData *rec = &ARRAY_AT(game_car, i);
    const SlotStatus *slot = &ARRAY_AT(slots, i);
    f32 keep = car->fastin_modeltime;
    s32 grid;
    s32 n;

    memset(car, 0, sizeof *car);
    car->fastin_modeltime = keep;
    memset(rec, 0, sizeof *rec);
    memset(car_slot_table(i), 0, CAR_SLOT_COUNT * sizeof(CarSlot));   /* the slots are bytes 272 .. 775 of the original's record */

    car->s7CA = (s16)(slot->kind == KIND_DRONE);
    car->tires = car_spec_table[0].spec;
    rec->saved_render_state = 2;
    rec->view_slot = -1;
    rec->render_state = rec->saved_render_state;
    grid = slot->kind == KIND_LOCAL ? race_car_limit() - i : i - num_humans + 1;   /* the humans behind the drones: 6, or the match's cars (race_seats.h) */
    rec->distance = (f32)-grid;
    car->done_b = 1;
    car->done_a = 1;
    rec->collide_count = -1;
    rec->collidable = car->done_b;
    car->drone_target = 0;
    car->drone_scale = 1.0f;
    car->time_boost = 1.0f;
    rec->last_distance = -100.0f;
    car->scale = 1.0f;
    car->path_node = 0;
    car->respawn = -1;
    rec->clear = 0;
    car->sound = -1;
    car_slots_clear(i);

    car->in_game = (s16)((slot->flags_6_ & SLOT_PRESENT) != 0);
    if (car->in_game == 0)
        return;

    n = num_cars;
    ARRAY_AT(cars, n).slot = (s16)i;
    num_cars = (s8)(n + 1);
    rec->pl_car = (s8)i;
    rec->place = (s8)slot->start_place;
    car->kind = (s8)(slot->kind < KIND_LOCAL ? OWNER_AI : OWNER_INPUT);
    if (car->kind == OWNER_INPUT) {
        s32 pad = pad_kind(race_seat_setup_player(i));   /* a remote human past the four: player 0's (race_seats.h) */

        rec->pl_input = &ARRAY_AT(players, i);
        if (pad == PAD_KIND_A) {
            rec->flags = INPUT_FLAGS_A;
            car->flags = INPUT_FLAGS_A;
        } else if (pad == PAD_KIND_B) {
            rec->flags = INPUT_FLAGS_B;
            car->flags = INPUT_FLAGS_B;
        }
    }
    if (rec->pl_input != NULL) {
        s32 row = race_seat_setup_player(car->slot) + 1;

        car->car_type = slot->model;
        car->transmission_type = (s8)rec->pl_input->active;
        car->autotrans = (s8)((car->transmission_type & 1) ^ 1);
        car->tune_type = part_table(0, row, car->car_type);
        car->category = part_table(1, row, car->car_type);
        car->traction_type = part_table(2, row, car->car_type);
        car->mass_type = part_table(3, row, car->car_type);
        car->body_type = part_table(4, row, car->car_type);
        {
            const SeatSetup *setup = race_seat_setup(car->slot);   /* a remote seat's own parts (race_seats.h) */

            if (setup != NULL) {
                car->tune_type = setup->tune;
                car->category = setup->engine;
                car->traction_type = setup->tires;
                car->mass_type = setup->frame;
                car->body_type = setup->paint;
            }
        }
        set_options(car, rec, slot);
    } else if (car->s7CA != 0) {
        car->car_type = slot->model;
        car->transmission_type = 0;
        car->autotrans = 1;
        car->tune_type = part_table(0, 0, car->car_type);
        car->category = (s8)(car->slot & 3);
        car->traction_type = part_table(2, 0, car->car_type);
        car->mass_type = part_table(3, 0, car->car_type);
        car->body_type = part_table(4, 0, car->car_type);
        set_options(car, rec, slot);
    }
    car->last_cp = 0;
    {
        s32 next = car->last_cp + 1;                    /* inlined the next-checkpoint step */

        if (next == cp_hdr.count)
            next = cp_hdr.loop_checkpoint;
        car->next_cp = (s16)next;
    }
    pp_race_record_init(car, rec);
    if (rec->pl_input == NULL && car->s7CA == 0) {
        const bounds_t *b = &ARRAY_AT(bounds, car->car_type);
        f32 v;
        f32 front;
        f32 rear;
        f32 m;
        f32 side;
        f32 h;

        v = b->side;
        car->BODYR_2_x = v;
        car->BODYR_0_x = v;
        v = -b->side;
        car->BODYR_3_x = v;
        car->BODYR_1_x = v;
        v = b->height;
        car->BODYR_1_y = v;
        car->BODYR_0_y = v;
        v = b->height;
        car->BODYR_3_y = v;
        car->BODYR_2_y = v;
        v = b->front;
        car->BODYR_1_z = v;
        car->BODYR_0_z = v;
        v = -b->rear;
        car->BODYR_3_z = v;
        car->BODYR_2_z = v;
        front = b->front;
        rear = b->rear;
        m = front > rear ? front : rear;
        side = b->side;
        h = b->height;
        car->colrad = sqrtf(m * m + side * side + h * h);
    }
}

void race_init(void);

void race_init(void)
{
    s32 i;

    num_cars = 0;
    for (i = 0; i < track_state_block.nslots; i++)
        init_slot(i);
    for (i = track_state_block.nslots; i < CARS; i++) {
        ARRAY_AT(cars, i).s7CA = (s16)(ARRAY_AT(slots, i).kind == KIND_DRONE);
        ARRAY_AT(cars, i).kind = 0;
        ARRAY_AT(cars, i).in_game = 0;
    }
    if (gstate & GSTATE_ATTRACT) {
        cars[0].transmission_type = 0;
        cars[0].autotrans = 1;
    }
    final_lap = 0;
    ai_sched_row = ai_count;
    if (local_player_count >= 2)
        ai_sched_row = (s16)(ai_sched_row + ai_schedule_multi_human_rows());   /* 7: the rows of two or more local humans (race_seats.h) */
    track_state_block.sched_row = ai_sched_row;
    ai_sched_col = -1;
    track_state_block.ai_cursor = 0;
}
