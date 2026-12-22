#ifndef SIGNAL_IMPACT_FEEDBACK_H
#define SIGNAL_IMPACT_FEEDBACK_H

#include "game_sim.h"
#include <math.h>

/* Presentation only. No impulse, damage or death is applied here. */
typedef struct {
    vec2 direction;
    float seconds;
    float damage;
    uint8_t cause;
    bool lethal;
} collision_warning_t;

typedef struct {
    vec2 direction;
    float age, strength;
    bool confirmed;
    uint8_t fatal_cause;
    float fatal_damage;
    collision_warning_t warning;
} impact_feedback_t;

#define IMPACT_LOOKAHEAD 0.90f
#define IMPACT_PULSE_SEC 0.32f

/* Sweep the relative trajectory against the combined radii. At entry
 * only the normal component can cause hull loss. A fast fly-by is safe. */
static inline void impact_consider_circle(collision_warning_t *best,
                                         vec2 offset, vec2 closing_velocity,
                                         float radius, float threshold_scale,
                                         float hull, uint8_t cause) {
    float approach = v2_dot(offset, closing_velocity);
    if (!(approach > 0.0f) || !(radius > 0.0f)) return;
    float speed_sq = v2_len_sq(closing_velocity);
    float threshold = SHIP_COLLISION_DAMAGE_THRESHOLD * threshold_scale;
    if (speed_sq <= threshold * threshold) return;
    float gap = v2_len_sq(offset) - radius * radius;
    if (gap > 2.0f * approach * IMPACT_LOOKAHEAD) return;
    float discriminant = approach * approach - speed_sq * gap;
    if (!(discriminant > 0.0f)) return;
    float time = gap > 0 ? gap / (approach + sqrtf(discriminant)) : 0;
    if (!(time <= IMPACT_LOOKAHEAD)) return;
    vec2 normal = v2_norm(v2_sub(offset, v2_scale(closing_velocity, time)));
    float damage = collision_damage_for(v2_dot(closing_velocity, normal), threshold_scale);
    if (!(damage > 0.0f)) return;
    bool lethal = damage >= hull - 0.01f;
    if (best->damage > 0 && (best->lethal != lethal ? best->lethal : time >= best->seconds))
        return;
    *best = (collision_warning_t){normal, time, damage, cause, lethal};
}

/* A corridor is a capsule. End caps alone miss a broadside collision
 * with the middle of a long arm. Use the wall pose from this frame. */
static inline void impact_consider_corridor(collision_warning_t *best, vec2 pos,
                                             vec2 vel, float radius, float hull,
                                             const geom_corridor_t *arm) {
    float reach = radius + STATION_CORRIDOR_HW;
    impact_consider_circle(best, v2_sub(arm->a, pos), vel, reach, 1, hull, DEATH_CAUSE_STATION);
    impact_consider_circle(best, v2_sub(arm->b, pos), vel, reach, 1, hull, DEATH_CAUSE_STATION);
    vec2 axis = v2_sub(arm->b, arm->a);
    float length_sq = v2_len_sq(axis);
    if (length_sq < 0.001f) return;
    vec2 normal = v2_norm(v2_perp(axis));
    float distance = v2_dot(v2_sub(arm->a, pos), normal);
    if (distance < 0) normal = v2_scale(normal, -1);
    float speed = v2_dot(vel, normal);
    if (speed <= SHIP_COLLISION_DAMAGE_THRESHOLD) return;
    float time = fmaxf(0, (fabsf(distance) - reach) / speed);
    if (time > IMPACT_LOOKAHEAD) return;
    float along = v2_dot(v2_add(v2_sub(pos, arm->a), v2_scale(vel, time)), axis) / length_sq;
    if (along < 0 || along > 1) return;
    impact_consider_circle(best, v2_scale(normal, fabsf(distance)), v2_scale(normal, speed),
                           reach, 1, hull, DEATH_CAUSE_STATION);
}

/* A predicted tap and its later confirmation are one mechanical knock.
 * The server can upgrade a tap to a damaging hit even during cooldown. */
static inline bool impact_pulse(impact_feedback_t *fx, vec2 direction,
                                float strength, bool confirmed) {
    bool recent = fx->strength > 0 && fx->age < IMPACT_PULSE_SEC;
    bool same = recent && v2_dot(direction, fx->direction) > 0.65f;
    if (!confirmed && recent && (same || fx->confirmed || fx->age < 0.065f))
        return false;
    bool play = !same && (!recent || fx->age >= 0.065f);
    if (!same) fx->age = 0.0f;
    fx->strength = same ? fmaxf(fx->strength, strength) : strength;
    fx->direction = direction;
    fx->confirmed = confirmed;
    return play;
}

static inline const char *impact_cause_name(uint8_t cause) {
    switch (cause) {
    case DEATH_CAUSE_RAM: return "SHIP COLLISION";
    case DEATH_CAUSE_THROWN_ROCK: return "THROWN ROCK";
    case DEATH_CAUSE_ASTEROID: return "ASTEROID";
    case DEATH_CAUSE_STATION: return "STATION IMPACT";
    case DEATH_CAUSE_CRUSH: return "HULL CRUSH";
    case DEATH_CAUSE_SELF: return "SELF DESTRUCT";
    default: return NULL;
    }
}

#endif
