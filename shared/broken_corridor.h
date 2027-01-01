#ifndef SIGNAL_BROKEN_CORRIDOR_H
#define SIGNAL_BROKEN_CORRIDOR_H

#include "types.h"
#include "signal_model.h"

enum { CORRIDOR_YARD = 1, CORRIDOR_WORKS = 2 };

/* Both endpoints are roots. Their outer fringes overlap even at genesis.
 * The weakest point on the straight run is where the two unboosted
 * signal strengths match. Keep that navigation fix stable after repairs. */
static inline bool corridor_fix(const station_t *stations, vec2 *fix) {
    const station_t *yard = &stations[CORRIDOR_YARD];
    const station_t *works = &stations[CORRIDOR_WORKS];
    if (!station_is_active(yard) || !station_is_active(works)) return false;
    float fraction = yard->signal_range / (yard->signal_range + works->signal_range);
    *fix = v2_add(yard->pos, v2_scale(v2_sub(works->pos, yard->pos), fraction));
    return true;
}

static inline bool corridor_in_lane(const station_t *stations, vec2 pos) {
    vec2 fix;
    return corridor_fix(stations, &fix) && v2_dist_sq(pos, fix) <= 1400.0f * 1400.0f;
}

/* A relay must provide operational coverage at the fix by itself. */
static inline bool corridor_site(const station_t *stations, vec2 pos, float range) {
    vec2 fix;
    float radius = range * (1.0f - SIGNAL_BAND_FRINGE);
    return range > 0 && corridor_fix(stations, &fix) &&
        v2_dist_sq(pos, fix) <= radius * radius;
}

static inline bool corridor_relay(const station_t *stations, int slot) {
    if (slot < SIGNAL_FIRST_OUTPOST_INDEX || slot >= MAX_STATIONS) return false;
    const station_t *st = &stations[slot];
    return station_is_active(st) && station_provides_signal(st) &&
        corridor_site(stations, st->pos, st->signal_range);
}

static inline bool corridor_open(const station_t *stations) {
    for (int i = SIGNAL_FIRST_OUTPOST_INDEX; i < MAX_STATIONS; i++)
        if (corridor_relay(stations, i)) return true;
    return false;
}

#endif
