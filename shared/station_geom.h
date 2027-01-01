/*
 * station_geom.h — Unified station collision/render geometry emitter.
 *
 * One function (station_build_geom) produces all collision shapes for a
 * station. All consumers — player collision, NPC collision, asteroid
 * collision, and rendering — read from this shared geometry.
 *
 * Constants STATION_CORRIDOR_HW and STATION_MODULE_COL_RADIUS are the
 * single source of truth for corridor half-width and module collision
 * radius. No duplicates allowed.
 */
#ifndef STATION_GEOM_H
#define STATION_GEOM_H

#include <string.h>
#include "station_yard.h"
/* types.h includes this file at the bottom — don't re-include types.h.
 * All types (station_t, vec2, etc.) are available from the includer. */

/* Collision constants — single source of truth */
#define STATION_CORRIDOR_HW      10.0f   /* half-width of a straight structural arm */
#define STATION_MODULE_COL_RADIUS 34.0f  /* module collision circle radius (1.4x scaled half-size) */

enum {
    STATION_GEOM_MAX_CIRCLES   = MAX_MODULES_PER_STATION,
    STATION_GEOM_MAX_CORRIDORS = MAX_MODULES_PER_STATION,
    /* Spokes connect a producer to its cross-ring paired hopper.
     * Up to one spoke per producer; cap at the module limit. */
    /* Worst case: 16 producers × 3 input commodities = 48. Pad. */
    STATION_GEOM_MAX_SPOKES    = MAX_MODULES_PER_STATION * 3,
    STATION_GEOM_MAX_DOCKS     = 6,
    STATION_GEOM_MAX_CELLS     = CELL_GRAPH_MAX_NODES,
};

typedef struct {
    cell_node_t node;
    vec2 center;
    float build_progress;
} geom_cell_t;

typedef struct {
    vec2  center;
    float radius;
    int   ring;
    float angle;          /* angular position relative to station center */
    bool  is_scaffold;    /* true = under construction */
    float build_progress; /* 0..1 material delivery, 1..2 construction timer */
} geom_circle_t;

typedef struct {
    vec2 a, b;
    int ring;
    int inner_ring;
} geom_corridor_t;

/* Spoke: a tractor beam connecting a producer to one of its input
 * hoppers. One spoke is emitted per (producer × input commodity)
 * pair, so a SHIPYARD with three input commodities (frame, laser,
 * tractor) emits three spokes — each to its corresponding hopper.
 * Spokes are typically cross-ring (the visual signature) but may
 * run within a ring when producer + hopper share one. Purely a
 * render hint — spokes do NOT contribute to collision.
 *
 * `commodity` is the commodity flowing through this spoke, used to
 * tint it with the matching ore/ingot/product palette. `pulse` ∈
 * [0, 1] tracks the producer's activity: 1 when the producer is
 * actively consuming inputs, decays to 0 over the production sim's
 * RING_PULSE_LINGER_SEC. Mirrored multiplayer stations may only have
 * compact module diagnostics, so geometry derives a small fallback
 * pulse from those bytes when the local pulse is absent. Renderer fades
 * alpha by pulse. */
typedef struct {
    vec2    a;         /* producer module world position */
    vec2    b;         /* paired hopper world position */
    int     ring_a;    /* producer ring */
    int     ring_b;    /* hopper ring */
    uint8_t commodity; /* commodity flowing through (drives spoke tint) */
    float   pulse;     /* 0 = idle (hidden), 1 = full tractor beam */
} geom_spoke_t;

typedef struct {
    vec2  pos;
    float angle;
    int   ring;
    int   slot;
} geom_dock_t;

typedef struct {
    /* Station center (copied for convenience) */
    vec2 center;

    /* Core collision circle */
    geom_circle_t core;
    bool has_core;

    /* Module collision circles; docks get smaller passage-edge circles. */
    geom_circle_t circles[STATION_GEOM_MAX_CIRCLES];
    int circle_count;

    geom_corridor_t corridors[STATION_GEOM_MAX_CORRIDORS];
    int corridor_count;

    /* Cross-ring spokes — render-only tractor beams between a
     * producer and its paired hopper. */
    geom_spoke_t spokes[STATION_GEOM_MAX_SPOKES];
    int spoke_count;

    /* Dock positions (for rendering berths, not collision) */
    geom_dock_t docks[STATION_GEOM_MAX_DOCKS];
    int dock_count;

    /* Canonical rock-cell construction graph projected onto the station's
     * authored megastructure sites. The node keeps its compact 60-degree
     * construction coordinate and identity; center is the live world-space
     * module site so render, towing, targeting, and collision all agree. */
    geom_cell_t cells[STATION_GEOM_MAX_CELLS];
    int cell_count;
} station_geom_t;

static inline float station_geom_spoke_pulse(const station_t *st, int module_index) {
    if (!st || module_index < 0 || module_index >= MAX_MODULES_PER_STATION)
        return 0.0f;

    float pulse = st->modules[module_index].active_pulse;
    if (pulse > 0.01f) return pulse;

    switch ((station_flow_diag_t)st->modules[module_index].flow_diag) {
    case STATION_FLOW_DIAG_RUNNING:
    case STATION_FLOW_DIAG_SLOW_FEED:
        return 0.65f;
    default:
        return 0.0f;
    }
}

static inline vec2 station_corridor_closest_point(const geom_corridor_t *cor, vec2 p) {
    return v2_closest_on_segment(p, cor->a, cor->b);
}

static inline void station_build_corridors(const station_t *st, station_geom_t *out) {
    out->corridor_count = 0;
    if (station_has_yard_berths(st)) {
        for (int arm = 0; arm < 3; arm++) {
            vec2 apex = station_yard_berth_position(st, arm, 0);
            vec2 axis = v2_sub(apex, st->pos);
            /* Hub vertex to the seam between the two shoulder cells. */
            vec2 a = v2_add(st->pos, v2_scale(axis, 1.0f / 3.0f));
            vec2 b = v2_add(st->pos, v2_scale(axis, 2.0f / 3.0f));
            out->corridors[out->corridor_count++] = (geom_corridor_t){a, b, 1, 0};
        }
        return;
    }
    if (station_uses_hex_grid(st)) {
        for (int i = 0; i < st->module_count && i < MAX_MODULES_PER_STATION; i++) {
            const station_module_t *m = &st->modules[i];
            if (!m->ring) continue;
            vec2 end = module_world_pos_ring(st, m->ring, m->slot);
            vec2 start = st->pos;
            int inner = 0;
            float best = v2_dist_sq(start, end);
            for (int j = 0; j < i && best > 81.0f * 81.0f; j++) {
                const station_module_t *n = &st->modules[j];
                vec2 pos = module_world_pos_ring(st, n->ring, n->slot);
                float d = v2_dist_sq(pos, end);
                if (d >= best) continue;
                start = pos;
                inner = n->ring;
                best = d;
            }
            out->corridors[out->corridor_count++] = (geom_corridor_t){start, end, m->ring, inner};
        }
        return;
    }
    bool suspended[MAX_MODULES_PER_STATION] = {false};
    bool refinery = station_has_refinery_cluster(st);
    for (int f = 0; f < st->module_count && f < MAX_MODULES_PER_STATION; f++) {
        if (refinery && st->modules[f].ring == 1 && st->modules[f].slot == 2) continue;
        if (st->modules[f].type != MODULE_FURNACE) continue;
        int h = station_furnace_hopper(st, f);
        if (h < 0) continue;
        /* The two tractors span open space. Only the inner end needs a strut. */
        suspended[st->modules[f].ring < st->modules[h].ring ? h : f] = true;
    }
    for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
        const station_module_t *mod = &st->modules[m];
        if (suspended[m] || mod->ring < 1 || mod->ring > STATION_NUM_RINGS) continue;
        if (refinery && (mod->ring == 1 || (mod->ring == 2 && mod->slot == 4))) continue;
        geom_corridor_t *arm = &out->corridors[out->corridor_count++];
        arm->ring = mod->ring;
        arm->b = module_world_pos_ring(st, mod->ring, mod->slot);
    }
    for (int i = 0; i < out->corridor_count; i++) {
        geom_corridor_t *arm = &out->corridors[i];
        arm->a = st->pos;
        arm->inner_ring = 0;
        float best = v2_dist_sq(arm->b, st->pos);
        for (int j = 0; j < out->corridor_count; j++) {
            const geom_corridor_t *inner = &out->corridors[j];
            if (inner->ring >= arm->ring) continue;
            float distance = v2_dist_sq(arm->b, inner->b);
            if (distance < best) {
                best = distance;
                arm->a = inner->b;
                arm->inner_ring = inner->ring;
            }
        }
    }
}

static inline void station_build_geom(const station_t *st, station_geom_t *out) {
    memset(out, 0, sizeof(*out));
    out->center = st->pos;

    cell_graph_t cell_graph;
    if (station_cell_graph(st, &cell_graph)) {
        out->cell_count = cell_graph.count;
        for (int i = 0; i < out->cell_count; i++) {
            geom_cell_t *cell = &out->cells[i];
            cell->node = cell_graph.nodes[i];
            int module_index = station_cell_module_index(&cell->node);
            cell->center = module_index >= 0 && module_index < st->module_count
                ? module_world_pos_ring(st, st->modules[module_index].ring,
                                        st->modules[module_index].slot)
                : st->pos;
            cell->build_progress = module_index >= 0 &&
                    module_index < st->module_count
                ? st->modules[module_index].build_progress
                : 1.0f;
        }
    }

    /* Core */
    if (st->radius > 0.0f) {
        out->has_core = true;
        out->core.center = st->pos;
        out->core.radius = st->radius + 4.0f;
        out->core.ring = 0;
        out->core.angle = 0.0f;
    }

    station_build_corridors(st, out);
    for (int ring = 1; ring <= STATION_NUM_RINGS; ring++) {
        int idx[MAX_MODULES_PER_STATION];
        int count = 0;
        for (int m = 0; m < st->module_count; m++)
            if (st->modules[m].ring == ring) idx[count++] = m;
        if (count == 0) continue;

        /* Insertion sort by slot */
        for (int i = 1; i < count; i++) {
            int tmp = idx[i]; int j = i - 1;
            while (j >= 0 && st->modules[idx[j]].slot > st->modules[tmp].slot)
                { idx[j+1] = idx[j]; j--; }
            idx[j+1] = tmp;
        }

        /* Emit circles and dock positions */
        for (int ci = 0; ci < count; ci++) {
            const station_module_t *mod = &st->modules[idx[ci]];
            vec2 mpos = module_world_pos_ring(st, ring, mod->slot);
            float mang = module_angle_ring(st, ring, mod->slot);

            if (mod->type == MODULE_DOCK) {
                if (out->dock_count < STATION_GEOM_MAX_DOCKS) {
                    out->docks[out->dock_count].pos = mpos;
                    out->docks[out->dock_count].angle = mang;
                    out->docks[out->dock_count].ring = ring;
                    out->docks[out->dock_count].slot = mod->slot;
                    out->dock_count++;
                }
                /* Dock gets a smaller collision circle — narrow passage, not wide hole */
                if (out->circle_count < STATION_GEOM_MAX_CIRCLES) {
                    geom_circle_t *c = &out->circles[out->circle_count++];
                    c->center = mpos;
                    c->radius = STATION_MODULE_COL_RADIUS * 0.5f;
                    c->ring = ring;
                    c->angle = mang;
                    c->is_scaffold = mod->scaffold;
                    c->build_progress = mod->build_progress;
                }
            } else {
                if (out->circle_count < STATION_GEOM_MAX_CIRCLES) {
                    geom_circle_t *c = &out->circles[out->circle_count++];
                    c->center = mpos;
                    c->radius = STATION_MODULE_COL_RADIUS;
                    c->ring = ring;
                    c->angle = mang;
                    c->is_scaffold = mod->scaffold;
                    c->build_progress = mod->build_progress;
                }
            }
        }

    }

    /* Spokes — one per (producer × input commodity) pair. For each
     * required input commodity, find the hopper tagged with that
     * commodity and draw a tractor beam to it.
     *
     * Furnace↔ore beams represent physical rock-pulling — they need
     * clear line-of-sight to look right, otherwise the beam visibly
     * cuts through other modules at off-radial rotation phases. We
     * still emit the spoke (so the ring dynamics keeps applying
     * spring torque to pull furnace + hopper into alignment), but
     * the pulse is gated by a line-segment-vs-module-circle test:
     * if any other module's collision circle intersects the beam
     * line, pulse drops to 0 → the renderer hides it and dynamics
     * stops contributing torque from this spoke. As the ring
     * dynamics rotates the hopper into alignment, obstruction
     * clears and the beam relights.
     *
     * Other supply lines (ingots, frames, laser/tractor modules)
     * are abstract digital flow — they can cross rings freely. */
    for (int m = 0; m < st->module_count; m++) {
        const station_module_t *prod = &st->modules[m];
        if (prod->scaffold) continue;
        module_inputs_t req = module_instance_required_inputs(prod);
        commodity_t out_commodity = module_instance_output(prod);
        if (req.count == 0 && out_commodity == COMMODITY_COUNT) continue;
        /* Build the per-producer spoke list: one per declared input
         * commodity, plus one for the producer's output (if any —
         * SHIPYARD has none). Each spoke renders + drives ring physics
         * (Slice 1.5a — output spokes contribute torque too). */
        for (int i = 0; i <= req.count; i++) {
            commodity_t c;
            int hop;
            if (i < req.count) {
                c = req.commodities[i];
                hop = prod->type == MODULE_FURNACE && c == module_instance_input_ore(prod)
                    ? station_furnace_hopper(st, m) : station_find_hopper_for(st, c);
            } else {
                /* Output spoke. */
                if (out_commodity == COMMODITY_COUNT) break;
                c = out_commodity;
                hop = station_find_output_hopper_for_module(st, prod);
            }
            if (hop < 0) continue;
            if (out->spoke_count >= STATION_GEOM_MAX_SPOKES) break;
            const station_module_t *hm = &st->modules[hop];
            /* Same-ring spokes contribute zero net torque (Newton's
             * third cancels) and step_station_ring_dynamics skips
             * them. Skip in the renderer too so visible beams match
             * the physics — otherwise a producer-and-hopper on the
             * same ring would render a beam promising torque the
             * dynamics doesn't apply. */
            if ((int)hm->ring == (int)prod->ring) continue;
            geom_spoke_t *sp = &out->spokes[out->spoke_count++];
            sp->a = module_world_pos_ring(st, prod->ring, prod->slot);
            sp->b = module_world_pos_ring(st, hm->ring, hm->slot);
            sp->ring_a = prod->ring;
            sp->ring_b = hm->ring;
            sp->commodity = (uint8_t)c;
            sp->pulse = station_geom_spoke_pulse(st, m);

            /* LoS gate for FURNACE → ore-hopper beams only. */
            bool furnace_ore = (prod->type == MODULE_FURNACE) &&
                (c == COMMODITY_FERRITE_ORE || c == COMMODITY_CUPRITE_ORE ||
                 c == COMMODITY_CRYSTAL_ORE);
            if (!furnace_ore) continue;

            /* Walk other module circles on this station; if any
             * intersects the segment ab, kill the pulse. The two
             * endpoints (producer + hopper) are excluded since the
             * beam naturally starts/ends inside their circles. */
            for (int oi = 0; oi < st->module_count; oi++) {
                if (oi == m || oi == hop) continue;
                if (st->modules[oi].scaffold) continue;
                vec2 mp = module_world_pos_ring(st,
                    st->modules[oi].ring, st->modules[oi].slot);
                vec2 ab = v2_sub(sp->b, sp->a);
                float ab_sq = v2_len_sq(ab);
                if (ab_sq < 0.0001f) continue;
                vec2 ap = v2_sub(mp, sp->a);
                float t = v2_dot(ap, ab) / ab_sq;
                if (t < 0.0f) t = 0.0f;
                if (t > 1.0f) t = 1.0f;
                vec2 closest = v2_add(sp->a, v2_scale(ab, t));
                float d_sq = v2_len_sq(v2_sub(mp, closest));
                float r = STATION_MODULE_COL_RADIUS;
                if (d_sq < r * r) {
                    sp->pulse = 0.0f;
                    break;
                }
            }
        }
    }
}

#endif /* STATION_GEOM_H */
