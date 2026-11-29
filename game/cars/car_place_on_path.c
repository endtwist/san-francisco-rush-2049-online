/*
 * car_place_on_path -- places a car on the track at its start or respawn point.
 *
 * mode 0 puts the car at a start position and sets its speed to 0. With bit 3 of debug_flags set, it uses the section index: takes the car's current
 * and next section and the route point of its player. In game_mode 4 or 6 it takes the position and orientation from the start-slot record (the
 * checkpoint table, slots in the order 0, 2, 1, 3) and builds a normalised heading matrix; a seat past four of a larger match takes the record of
 * slot % 4 and a place beside it (race_seats.h arena_seat_side_offset). Otherwise it uses the track point of the car's current
 * section. mode 2 restores the saved position and saved speed. Other modes do nothing. The callbackFlag argument is not used.
 *
 * The car is a Car record; the points are read in place from road_data_load's tables (the point table and the route list of the player's path,
 * native/track_b6.h), as car_orient_on_path and path_nearest_point_set do. The members used: position resurrect_pos_x (3 floats), matrix resurrect_uvs_00
 * (9 floats), speed resurrect_velocity, saved speed clock, saved position reckonRWR, player slot, current section last_cp, next section next_cp.
 *
 * ROM: 0x800C4F68  car_place_on_path_model
 */
#include "native/track_b6.h"
#include "race/race_seats.h"
void mat3_copy(const f32 *src, f32 *dst);
f32 pp_vec3_normalize(f32 *v);
void car_path_point_from_section(s16 index);
void car_orient_on_path(s32 mode, s32 idx, s32 path, f32 (*m)[3]);   /* camera/car_orient_on_path.c */
void path_nearest_point_set(Car *state, s16 selector, s16 point);     /* track/path_nearest_point_set.c */

void car_place_on_path(s16 mode, Car *state, s32 callbackFlag);

void car_place_on_path(s16 mode, Car *state, s32 callbackFlag)
{
    f32 *position = &state->resurrect_pos_x;
    f32 *matrix = &state->resurrect_uvs_00;
    static const f32 identity[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };   /* the data table */
    s32 i;
    s32 index;

    (void)callbackFlag;
    if (mode == 0) {
        if (gstate & 8) {
            const CarData *player;
            const NlRoutePt8 *p;

            car_orient_on_path(1, (s32)debug_spawn_section, -1, (f32 (*)[3])matrix);
            for (i = cp_hdr.count - 1; i >= 0; i--) {
                if (debug_spawn_section >= checkpoints[array_idx(i, 10)].node) {
                    state->last_cp = (s16)i;
                    if (state->last_cp + 1 == cp_hdr.count)
                        index = cp_hdr.loop_checkpoint;
                    else
                        index = state->last_cp + 1;
                    state->next_cp = (s16)index;
                    break;
                }
            }
            path_nearest_point_set(state, (s16)-1, debug_spawn_section);
            player = &game_car[array_idx(state->slot, RACE_SEATS)];
            p = route_list_point((s16)((u32)player->route >> 16), (s16)((u32)player->nav_point >> 16));
            position[0] = (f32)p->x;
            position[1] = (f32)p->y;
            position[2] = (f32)p->z;
        } else if (game_mode == 6 || game_mode == 4) {
            s32 seat = state->slot >= ORIGINAL_PORTS && race_car_limit() > ORIGINAL_RACE_CARS ? state->slot % ORIGINAL_PORTS : state->slot;
            s32 slot = seat == 0 ? 0 : (seat == 1 ? 2 : (seat == 2 ? 1 : 3));
            const Checkpoint *c = &checkpoints[array_idx(slot, 10)];

            position[0] = c->pos[0];     /* the position of the start-slot record */
            position[1] = c->pos[1];
            position[2] = c->pos[2];
            mat3_copy(identity, matrix);
            matrix[6] = c->normal[0];
            matrix[7] = c->normal[1];
            matrix[8] = c->normal[2];
            matrix[6] = matrix[6] * -1.0f;
            matrix[7] = 0.0f;
            matrix[8] = matrix[8] * -1.0f;
            pp_vec3_normalize(&matrix[6]);
            matrix[0] = matrix[4] * matrix[8] - matrix[7] * matrix[5];
            matrix[1] = matrix[5] * matrix[6] - matrix[8] * matrix[3];
            matrix[2] = matrix[3] * matrix[7] - matrix[6] * matrix[4];
            pp_vec3_normalize(matrix);
            if (state->slot >= ORIGINAL_PORTS && race_car_limit() > ORIGINAL_RACE_CARS) {
                /* a seat past four (race_seats.h): the start record of slot % 4 and a place beside it along the record's right axis */
                f32 side = arena_seat_side_offset(state->slot);

                position[0] = position[0] + matrix[0] * side;
                position[1] = position[1] + matrix[1] * side;
                position[2] = position[2] + matrix[2] * side;
            }
            car_path_point_from_section(state->slot);
        } else {
            const RoadPoint *p = road_point(checkpoints[array_idx(state->last_cp, 10)].node);

            position[0] = (f32)p->x;
            position[1] = (f32)p->y;
            position[2] = (f32)p->z;
            car_orient_on_path(1, (s32)checkpoints[array_idx(state->last_cp, 10)].node, -1, (f32 (*)[3])matrix);
            car_path_point_from_section(state->slot);
        }
        state->resurrect_velocity = 0.0f;
    } else if (mode == 2) {
        position[0] = state->reckonRWR[0];
        position[1] = state->reckonRWR[1];
        position[2] = state->reckonRWR[2];
        state->resurrect_velocity = state->clock;
    }
}
