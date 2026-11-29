/*
 * carsetup -- sets up a car's physics record from its car type.
 *
 * Fills the vehicle record for the car type: car and tune pointers (Car.tires, a CarSpec of car_spec_table, and Car.params, car_tunes[tune_type_B]), mass
 * scale (car_mass_scale_calc), mass, spring and damping rates (from the type tables and the mass part), drag, rolling resistance (the traction-type
 * factor of the vehicle's traction type), torque curve, wheelbase, the four body corners and collision radius from the type's size entry. For each of
 * the four tyres copies the tyre description (tire_desc_copy), computes the tyre constants (tire_constants) and clears the compression and tyre
 * velocity. Then sets the brake gains and drive inertia, calls steer_constants, sets gravity to -mass along y and zeroes the dynamic state (gears,
 * forces, velocities, clutch, brake, engine torque).
 *
 * The tire records are the members tire0_* .. tire3_* (car_tire.h).
 *
 * ROM: 0x800D0BA0
 */
#include "native/car_tire.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"
f32 car_mass_scale_calc(const Car *car);
f32 tire_slip_factor_get(const Car *car);
f32 antispin_gain_get(const Car *car);
void tire_desc_copy(const TireDesc *src, Car *m, s32 tire);
void tire_constants(Car *m, s32 tire, f32 otw);
void steer_constants(Car *m);

static f32 traction_type_factor_get(const Car *m);
void carsetup(Car *m);

/* the traction-type factor: the table entry of the vehicle's traction type */
static f32 traction_type_factor_get(const Car *m)
{
    return ARRAY_AT(traction_rolling_resistance, m->traction_type);
}

void carsetup(Car *m)
{
    CarTireRef tire[4] = { car_tire_ref(m, 0), car_tire_ref(m, 1), car_tire_ref(m, 2), car_tire_ref(m, 3) };
    f32 *const brake_gain[4] = { &m->brakegain_0, &m->brakegain_1, &m->brakegain_2, &m->brakegain_3 };
    f32 *const compression[4] = { &m->suscomp_0, &m->suscomp_1, &m->suscomp_2, &m->suscomp_3 };
    f32 *const tire_velocity[4][3] = {
        { &m->TIREV_0_x, &m->TIREV_0_y, &m->TIREV_0_z }, { &m->TIREV_1_x, &m->TIREV_1_y, &m->TIREV_1_z },
        { &m->TIREV_2_x, &m->TIREV_2_y, &m->TIREV_2_z }, { &m->TIREV_3_x, &m->TIREV_3_y, &m->TIREV_3_z } };
    f32 *const tire_force[3][3] = {
        { &m->TIREFORCE_1_x, &m->TIREFORCE_1_y, &m->TIREFORCE_1_z }, { &m->TIREFORCE_2_x, &m->TIREFORCE_2_y, &m->TIREFORCE_2_z },
        { &m->TIREFORCE_3_x, &m->TIREFORCE_3_y, &m->TIREFORCE_3_z } };
    const CarSpec *car;
    const bounds_t *size;
    f32 mass_delta;
    f32 max_length;
    f32 resistance;
    s32 mode;
    s32 type;
    s32 i;

    if (m->kind == 2)
        mode = race_seat_setup_player(m->slot) + 1;   /* a remote human past the four: player 0's row (race_seats.h) */
    else
        mode = 0;
    type = m->car_type;
    car = ARRAY_AT(car_spec_table, type).spec;
    m->params = &ARRAY_AT(car_tunes, m->tune_type);
    m->tires = (CarSpec *)car;
    if (m->kind == 2 && race_seat_setup(m->slot) != NULL)   /* a remote seat's own wing (race_seats.h) */
        m->wing_torque_gain = ARRAY_AT(car_param_vals.v, race_seat_setup(m->slot)->wing);
    else
        m->wing_torque_gain = ARRAY_AT(car_param_vals.v, ARRAY_AT(car_param_idx.v, mode * 13 + type));
    m->mass_scale = car_mass_scale_calc(m);
    mass_delta = ARRAY_AT(mass_part_value, m->mass_type).value - k_car_mass.part_reference_spring;
    type = m->car_type;
    m->spring = ARRAY_AT(car_type_spring_base, type).rate + mass_delta * 1.0e3f;
    m->crashthreshold = ARRAY_AT(car_type_damping_base, type).rate + mass_delta * k_car_mass.damping_per_mass_delta;
    m->mass = m->mass_scale * force_scale;
    m->magicdif = (u8)(ARRAY_AT(car_type_drive_flags, type).flags & 1);
    m->nothrusttorque = (u8)(ARRAY_AT(car_type_drive_flags, type).flags & 2);
    m->torquecurve = &torque_curve;
    m->torque_scale = tire_slip_factor_get(m);
    resistance = antispin_gain_get(m);
    m->drag = resistance;
    m->rolling_resistance = traction_type_factor_get(m);
    m->wheelbase = car->tire_positions[0] - car->tire_positions[2];
    size = &ARRAY_AT(bounds, type);
    m->BODYR_0_x = m->BODYR_2_x = size->side;
    m->BODYR_1_x = m->BODYR_3_x = -size->side;
    m->BODYR_0_y = m->BODYR_1_y = size->height;
    m->BODYR_2_y = m->BODYR_3_y = size->height;
    m->BODYR_0_z = m->BODYR_1_z = size->front;
    m->BODYR_2_z = m->BODYR_3_z = -size->rear;
    max_length = size->rear < size->front ? size->front : size->rear;
    m->colrad = sqrtf((max_length * max_length + size->side * size->side) + size->height * size->height);
    for (i = 0; i < 4; i++) {
        const TireDesc *desc = i == 0 ? car->tire_info_0 : i == 1 ? car->tire_info_1 : i == 2 ? car->tire_info_2 : car->tire_info_3;

        tire_desc_copy(desc, m, i);
        if (i < 2)
            tire_constants(m, i, -car->tire_positions[i + 2]);
        else
            tire_constants(m, i, car->tire_positions[i - 2]);
        *tire[i].angvel = m->V_z / *tire[i].tradius;
        *compression[i] = 0.0f;
        *tire_velocity[i][0] = 0.0f;
        *tire_velocity[i][1] = 0.0f;
        *tire_velocity[i][2] = 0.0f;
    }
    for (i = 0; i < 4; i++)
        *brake_gain[i] = (m->mass * *tire[i].cfmax) * ARRAY_AT(car_type_brake_gain_scale, m->car_type).scale;
    m->dwinvmi = *tire[2].invmi / (f32)2;
    steer_constants(m);
    m->GRW_z = 0.0f;
    m->GRW_x = 0.0f;
    m->GRW_y = -m->mass;
    m->mainin_gear = 0;
    m->commandgear = 0;
    m->wing_deployed = 0;
    m->idt = 0.0f;
    m->D_x = 0.0f;
    m->D_y = 0.0f;
    m->D_z = 0.0f;
    m->G_x = 0.0f;
    m->G_y = 0.0f;
    m->G_z = 0.0f;
    m->CENTERMOMENT_x = 0.0f;
    m->CENTERMOMENT_y = 0.0f;
    m->CENTERMOMENT_z = 0.0f;
    for (i = 0; i < 3; i++) {
        *tire_force[i][0] = 0.0f;
        *tire_force[i][1] = 0.0f;
        *tire_force[i][2] = 0.0f;
    }
    m->TIREFORCE_0_x = 0.0f;
    m->TIREFORCE_0_y = 0.0f;
    m->TIREFORCE_0_z = 0.0f;
    m->brake = 0.0f;
    m->engtorque = 0.0f;
    m->clutchtorque = 0.0f;
    m->clutchangvel = 0.0f;
    m->transratio = 0.0f;
    m->totalratio = 0.0f;
    m->dwtorque = 0.0f;
    m->efdwinvmi = 0.0f;
    m->dwangvel = 0.0f;
}
