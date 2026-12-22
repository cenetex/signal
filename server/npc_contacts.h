#ifndef SIGNAL_NPC_CONTACTS_H
#define SIGNAL_NPC_CONTACTS_H

#include "game_sim.h"
#include <math.h>
#include <string.h>

/* The world grid predates station push-outs and smelting. Take one lazy
 * snapshot of actual rock centres at the NPC phase instead. Bounces and
 * towing change velocity only. A fracture invalidates this index.
 *
 * A wrapped cell can contain distant rocks. They cost an extra distance
 * test but cannot hide a neighbour. No heap or per-cell occupancy limit. */
enum { NPC_CONTACT_SIDE = 32, NPC_CONTACT_CELL = 512 };
_Static_assert(MAX_ASTEROIDS <= UINT16_MAX, "contact links use slot + 1");

typedef struct {
    uint16_t head[NPC_CONTACT_SIDE][NPC_CONTACT_SIDE];
    uint16_t next[MAX_ASTEROIDS];
    float max_radius;
    bool ready;
    bool fallback;
#ifdef SIGNAL_SPATIAL_GRID_TESTING
    unsigned probes;
#endif
} npc_contacts_t;

static inline bool npc_contact_cell(vec2 p, unsigned *x, unsigned *y) {
    /* Stay inside the signed conversion range even for corrupted positions. */
    if (!(fabsf(p.x) < 1.0e11f && fabsf(p.y) < 1.0e11f)) return false;
    *x = (unsigned)(int)floorf(p.x / NPC_CONTACT_CELL);
    *y = (unsigned)(int)floorf(p.y / NPC_CONTACT_CELL);
    return true;
}

static inline void npc_contacts_build(npc_contacts_t *index, const asteroid_t *rocks) {
    memset(index->head, 0, sizeof(index->head));
    index->max_radius = 0;
    index->fallback = false;
    index->ready = true;
#ifdef SIGNAL_SPATIAL_GRID_TESTING
    index->probes = 0;
#endif
    /* Prepend backwards so each chain visits lower original slots first. */
    for (int i = MAX_ASTEROIDS - 1; i >= 0; i--) {
        const asteroid_t *a = &rocks[i];
        if (!a->active) continue;
        unsigned x, y;
        if (!npc_contact_cell(a->pos, &x, &y) || !(a->radius >= 0)) {
            index->fallback = true;
            return;
        }
        if (a->radius > index->max_radius) index->max_radius = a->radius;
        uint16_t *head = &index->head[y % NPC_CONTACT_SIDE][x % NPC_CONTACT_SIDE];
        index->next[i] = *head;
        *head = (uint16_t)(i + 1);
    }
}

/* Skip only the provably empty prefix. The first contact can move a ship
 * into another cell, so the caller resolves the remaining slots in order. */
static inline int npc_contacts_first(npc_contacts_t *index, const asteroid_t *rocks,
                                     vec2 pos, float radius, int towed) {
    if (!index->ready) npc_contacts_build(index, rocks);
    unsigned x, y;
    if (index->fallback || !(index->max_radius + radius <= NPC_CONTACT_CELL) ||
        !npc_contact_cell(pos, &x, &y)) return 0;
    int first = MAX_ASTEROIDS;
    for (unsigned dy = 0; dy < 3; dy++) {
        for (unsigned dx = 0; dx < 3; dx++) {
            int i = index->head[(y + dy - 1u) % NPC_CONTACT_SIDE]
                               [(x + dx - 1u) % NPC_CONTACT_SIDE] - 1;
            for (; i >= 0 && i < first; i = index->next[i] - 1) {
                if (i == towed) continue;
#ifdef SIGNAL_SPATIAL_GRID_TESTING
                index->probes++;
#endif
                float reach = rocks[i].radius + radius;
                if (v2_dist_sq(pos, rocks[i].pos) < reach * reach) {
                    first = i;
                    break;
                }
            }
        }
    }
    return first;
}

#endif
