#ifndef STATION_YARD_H
#define STATION_YARD_H

/* Saved addresses stay stable when the yard snaps to the station grid. */
static inline cell_coord_t station_yard_site(int ring, int slot) {
    static const cell_coord_t sites[3][9] = {
        {{2,-4}, {2,2}, {-4,2}},
        {{-1,0}, {-2,0}, {-3,1}, {1,0}, {-1,1}, {1,-1}},
        {{0,-1}, {1,-3}, {2,-3}, {2,1}, {0,1}, {1,2}, {-3,2}, {2,0}, {0,2}},
    };
    if (ring < 1 || ring > STATION_NUM_RINGS || slot < 0 ||
        slot >= STATION_RING_SLOTS[ring]) return (cell_coord_t){0,0};
    return sites[ring - 1][slot];
}

typedef struct { int ring, slot; } station_yard_key_t;

static inline station_yard_key_t station_yard_berth_key(int arm, int berth) {
    static const station_yard_key_t keys[3][3] = {
        {{1,0}, {3,1}, {3,2}},
        {{1,1}, {3,3}, {3,5}},
        {{1,2}, {2,2}, {3,6}},
    };
    if (arm < 0 || arm >= 3 || berth < 0 || berth >= 3)
        return (station_yard_key_t){0,0};
    return keys[arm][berth];
}

static inline vec2 station_yard_berth_position(const station_t *st, int arm, int berth) {
    station_yard_key_t key = station_yard_berth_key(arm, berth);
    return module_world_pos_ring(st, key.ring, key.slot);
}

static inline bool station_yard_berth_open(const station_t *st, int arm, int berth) {
    station_yard_key_t key = station_yard_berth_key(arm, berth);
    if (!st || !key.ring) return false;
    for (int i = 0; i < st->module_count && i < MAX_MODULES_PER_STATION; i++) {
        const station_module_t *m = &st->modules[i];
        if (m->ring == key.ring && m->slot == key.slot) return false;
    }
    return true;
}

#endif
