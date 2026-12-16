/*
 * station_util.c — implementations for station_util.h queries.
 *
 * Split out from the header so editing these helpers (frequent during
 * gameplay tuning — modules, primary-trade derivations, ring math)
 * doesn't recompile every TU that pulls station_t through types.h.
 */
#include <math.h>
#include <stdio.h>   /* snprintf — station_short_name */
#include <string.h>
#include "types.h"
#include "commodity.h"
#include "station_util.h"

bool station_exists(const station_t *st) {
    return st->signal_range > 0.0f || st->scaffold || st->planned || st->dock_radius > 0.0f;
}

bool station_is_active(const station_t *st) {
    return st->signal_range > 0.0f && !st->scaffold && !st->planned;
}

bool station_provides_docking(const station_t *st) {
    return st->dock_radius > 0.0f && !st->planned;
}

bool station_provides_signal(const station_t *st) {
    return st->signal_range > 0.0f && st->signal_connected && !st->planned;
}

bool station_collides(const station_t *st) {
    return st->radius > 0.0f && !st->planned;
}

static bool station_module_identity_equal(const station_module_t *a,
                                          const station_module_t *b)
{
    if (!a || !b) return false;
    return a->type == b->type &&
           a->ring == b->ring &&
           a->slot == b->slot &&
           a->scaffold == b->scaffold &&
           a->commodity == b->commodity;
}

void station_module_clear_runtime(station_module_t *module) {
    if (!module) return;
    module->input_buffer = 0.0f;
    module->output_buffer = 0.0f;
    module->active_pulse = 0.0f;
    module->craft_progress = 0.0f;
    module->flow_diag = STATION_FLOW_DIAG_NONE;
    module->processing = false;
    memset(module->_runtime_pad, 0, sizeof(module->_runtime_pad));
}

void station_modules_clear_runtime(station_t *st) {
    if (!st) return;
    for (int i = 0; i < MAX_MODULES_PER_STATION; i++)
        station_module_clear_runtime(&st->modules[i]);
}

station_module_t *station_module_append(station_t *st, module_type_t type,
                                        uint8_t ring, uint8_t slot,
                                        bool scaffold, float build_progress,
                                        commodity_t commodity) {
    if (!st || st->module_count < 0 ||
        st->module_count >= MAX_MODULES_PER_STATION) {
        return NULL;
    }
    station_module_t *module = &st->modules[st->module_count++];
    memset(module, 0, sizeof(*module));
    module->type = type;
    module->ring = ring;
    module->slot = slot;
    module->scaffold = scaffold;
    module->last_smelt_commodity = LAST_SMELT_NONE;
    module->commodity = (uint8_t)commodity;
    module->build_progress = build_progress;
    station_module_clear_runtime(module);
    return module;
}

bool station_module_remove(station_t *st, int module_index) {
    if (!st || module_index < 0 || module_index >= st->module_count ||
        st->module_count > MAX_MODULES_PER_STATION) {
        return false;
    }
    for (int i = module_index + 1; i < st->module_count; i++)
        st->modules[i - 1] = st->modules[i];
    st->module_count--;
    memset(&st->modules[st->module_count], 0,
           sizeof(st->modules[st->module_count]));
    return true;
}

void station_module_copy_identity(station_module_t *dst,
                                  const station_module_t *src) {
    if (!dst || !src) return;
    if (!station_module_identity_equal(dst, src)) {
        *dst = *src;
        station_module_clear_runtime(dst);
        return;
    }
    float input = dst->input_buffer;
    float output = dst->output_buffer;
    float pulse = dst->active_pulse;
    float craft = dst->craft_progress;
    bool processing = dst->processing;
    uint8_t diag = dst->flow_diag;
    *dst = *src;
    dst->input_buffer = input;
    dst->output_buffer = output;
    dst->active_pulse = pulse;
    dst->craft_progress = craft;
    dst->processing = processing;
    dst->flow_diag = diag;
}

bool station_has_module(const station_t *st, module_type_t type) {
    for (int i = 0; i < st->module_count; i++)
        if (st->modules[i].type == type && !st->modules[i].scaffold) return true;
    return false;
}

int station_active_module_count(const station_t *st, module_type_t type) {
    if (!st) return 0;
    int count = 0;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == type && !st->modules[i].scaffold) count++;
    }
    return count;
}

int station_active_shipyard_count(const station_t *st) {
    return station_active_module_count(st, MODULE_SHIPYARD);
}

bool station_can_order_scaffold(const station_t *st, module_type_t type) {
    int yards = station_active_shipyard_count(st);
    if (yards <= 0) return false;
    if (type != MODULE_SHIPYARD && yards < 2) return false;
    return station_has_module(st, type);
}

int station_nascent_scaffold_index(const scaffold_t *scaffolds,
                                   int scaffold_count,
                                   int station_idx) {
    if (!scaffolds || scaffold_count <= 0 || station_idx < 0) return -1;
    for (int i = 0; i < scaffold_count; i++) {
        if (!scaffolds[i].active) continue;
        if (scaffolds[i].state != SCAFFOLD_NASCENT) continue;
        if (scaffolds[i].built_at_station != station_idx) continue;
        return i;
    }
    return -1;
}

int station_construction_blocker_index(const station_t *st,
                                       const scaffold_t *scaffolds,
                                       int scaffold_count) {
    if (!st || !scaffolds || scaffold_count <= 0) return -1;
    float clear_r = STATION_RING_RADIUS[1] * 0.6f;
    float clear_r_sq = clear_r * clear_r;
    for (int i = 0; i < scaffold_count; i++) {
        if (!scaffolds[i].active) continue;
        if (scaffolds[i].state != SCAFFOLD_LOOSE) continue;
        if (v2_dist_sq(scaffolds[i].pos, st->pos) < clear_r_sq)
            return i;
    }
    return -1;
}

bool station_construction_area_blocked(const station_t *st,
                                       const scaffold_t *scaffolds,
                                       int scaffold_count) {
    return station_construction_blocker_index(st, scaffolds, scaffold_count) >= 0;
}

bool station_planned_site_abandoned(const station_t *st) {
    return st && st->planned && st->placement_plan_count <= 0;
}

bool station_construction_material_need(const station_t *st,
                                        station_construction_need_t *out) {
    if (!st || !out) return false;
    memset(out, 0, sizeof(*out));
    out->module_index = -1;

    if (st->scaffold && st->scaffold_progress < 0.999f) {
        float required = SCAFFOLD_MATERIAL_NEEDED;
        float supplied = required * st->scaffold_progress;
        if (supplied < 0.0f) supplied = 0.0f;
        if (supplied > required) supplied = required;
        *out = (station_construction_need_t){
            .station_shell = true,
            .module_index = -1,
            .module_type = MODULE_SIGNAL_RELAY,
            .material = COMMODITY_FRAME,
            .required = required,
            .supplied = supplied,
            .remaining = required - supplied,
        };
        return out->remaining > 0.001f;
    }

    for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
        const station_module_t *mod = &st->modules[m];
        if (module_build_state(mod) != MODULE_BUILD_AWAITING_SUPPLY) continue;
        float required = module_build_cost_lookup(mod->type);
        float supplied = required * module_supply_fraction(mod);
        if (supplied < 0.0f) supplied = 0.0f;
        if (supplied > required) supplied = required;
        *out = (station_construction_need_t){
            .station_shell = false,
            .module_index = m,
            .module_type = mod->type,
            .material = module_build_material_lookup(mod->type),
            .required = required,
            .supplied = supplied,
            .remaining = required - supplied,
        };
        return out->remaining > 0.001f;
    }

    return false;
}

int station_max_ring(const station_t *st) {
    int max = 1;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].scaffold) continue;
        int r = (int)st->modules[i].ring;
        if (r > max && r <= STATION_NUM_RINGS) max = r;
    }
    return max;
}

bool station_has_refinery_cluster(const station_t *st) {
    return st && st->module_count >= 4 && !station_uses_hex_grid(st) &&
           station_module_at(st, 1, 0) == MODULE_DOCK &&
           station_module_at(st, 1, 1) == MODULE_SIGNAL_RELAY &&
           station_module_at(st, 1, 2) == MODULE_FURNACE &&
           station_module_at(st, 2, 4) == MODULE_HOPPER &&
           !station_has_module(st, MODULE_SHIPYARD);
}

static vec2 hex_offset(cell_coord_t site) {
    cell_point_t p = cell_coord_world(site, 46.18802f); /* 80 units between centers */
    return v2(p.x, p.y);
}

vec2 station_hex_offset(int ring, int slot) {
    return hex_offset(station_hex_site(ring, slot));
}

static vec2 station_local_to_world(const station_t *st, vec2 local) {
    vec2 x = v2_from_angle(station_ring_rotation(st, 1));
    return v2_add(st->pos, v2_add(v2_scale(x, local.x), v2_scale(v2(-x.y, x.x), local.y)));
}

vec2 station_refinery_berth_position(const station_t *st, int berth) {
    return station_local_to_world(st, hex_offset((cell_coord_t){
        berth == REFINERY_OUTPUT_BERTH ? 1 : 0, -1}));
}

static bool fabrication_cluster(const station_t *st) {
    return st->module_count >= 9 &&
           station_module_at(st, 2, 0) == MODULE_LASER_FAB &&
           station_module_at(st, 2, 5) == MODULE_TRACTOR_FAB &&
           station_module_at(st, 3, 0) == MODULE_ENGINE_FAB;
}

static bool compact_site(const station_t *st, int ring, int slot, vec2 *offset) {
    if (station_uses_hex_grid(st)) {
        *offset = station_hex_offset(ring, slot);
        return true;
    }
    if (fabrication_cluster(st) && ring >= 1 && ring <= STATION_NUM_RINGS &&
        slot >= 0 && slot < STATION_RING_SLOTS[ring]) {
        /* Fabricators wrap the frame rack. Empty entries keep their original
         * docking and ore lanes outside the cluster. */
        static const cell_coord_t works[3][9] = {
            {{0,0}, {0,1}, {0,0}},
            {{-1,1}, {-2,1}, {-3,2}, {0,0}, {0,0}, {0,-1}},
            {{-2,0}, {-1,-2}, {-2,2}, {-1,0}, {0,0}, {-1,-1}, {0,0}, {1,-2}, {-3,0}},
        };
        cell_coord_t site = works[ring-1][slot];
        if (!site.q && !site.r) return false;
        *offset = hex_offset(site);
        return true;
    }
    if (!station_has_refinery_cluster(st)) return false;
    if (ring == 1 && slot == 0) *offset = hex_offset((cell_coord_t){1,0});
    else if (ring == 1 && slot == 1) *offset = hex_offset((cell_coord_t){-1,0});
    else if (ring == 1 && slot == 2) *offset = hex_offset((cell_coord_t){-1,1});
    else if (ring == 2 && slot == 4) *offset = hex_offset((cell_coord_t){0,1});
    else return false;
    return true;
}

bool station_has_yard_berths(const station_t *st) {
    return !station_uses_hex_grid(st) && station_active_shipyard_count(st) >= 2 &&
           station_has_module(st, MODULE_FRAME_PRESS);
}

/* Original slot IDs survive the move of the ingot intake beside the press. */
typedef struct { int arm; float radius, offset; } berth_site_t;

static berth_site_t yard_site(int ring, int slot) {
    static const berth_site_t branches[] = {
        {2, 254,  0.00f}, {2, 324,  0.10f}, {0, 228, -0.30f},
        {1, 228,  0.30f}, {2, 228,  0.30f}, {0, 228,  0.30f},
    };
    if (ring == 1) return (berth_site_t){slot, 180, 0};
    if (ring == 2 && slot >= 0 && slot < STATION_RING_SLOTS[2])
        return branches[slot];
    if (slot == 0) return (berth_site_t){2, 228, -0.30f};
    if (slot == 3) return (berth_site_t){1, 228, -0.30f};
    if (slot % 3 == 1) return (berth_site_t){slot / 3, 98, 0};
    return (berth_site_t){slot / 3, 308, (slot % 3 ? 0.22f : -0.22f)};
}

float station_collision_envelope_radius(const station_t *st) {
    if (!st) return 0.0f;
    float radius = st->radius > 0.0f ? st->radius + 4.0f : 0.0f;
    if (st->dock_radius > radius) radius = st->dock_radius;
    bool yard = station_has_yard_berths(st);
    for (int i = 0; i < st->module_count && i < MAX_MODULES_PER_STATION; i++) {
        int ring = (int)st->modules[i].ring;
        if (ring <= 0 || ring > STATION_NUM_RINGS) continue;
        float distance = yard ? yard_site(ring, st->modules[i].slot).radius
                              : STATION_RING_RADIUS[ring];
        vec2 offset;
        if (compact_site(st, ring, st->modules[i].slot, &offset))
            distance = v2_len(offset);
        radius = fmaxf(radius, distance + STATION_MODULE_COL_RADIUS);
    }
    return radius;
}

int station_spawn_fee(const station_t *st) {
    if (!st) return (int)REPAIR_KITS_PER_RESPAWN;
    float kit_price = station_sell_price(st, COMMODITY_REPAIR_KIT);
    if (kit_price <= FLOAT_EPSILON)
        kit_price = st->base_price[COMMODITY_REPAIR_KIT] > FLOAT_EPSILON
                  ? st->base_price[COMMODITY_REPAIR_KIT] : 1.0f;
    int fee = (int)ceilf(kit_price * REPAIR_KITS_PER_RESPAWN);
    return fee > 0 ? fee : (int)REPAIR_KITS_PER_RESPAWN;
}

int station_furnace_count(const station_t *st) {
    int n = 0;
    if (!st) return 0;
    for (int m = 0; m < st->module_count; m++) {
        if (st->modules[m].type != MODULE_FURNACE) continue;
        if (st->modules[m].scaffold) continue;
        n++;
    }
    return n;
}

static bool station_has_adjacent_hopper_for(const station_t *st,
                                            const station_module_t *m,
                                            commodity_t commodity);
static bool station_has_paired_hopper(const station_t *st, int ring, int slot,
                                      commodity_t commodity);

bool station_can_smelt(const station_t *st, commodity_t ore) {
    if (!st) return false;
    if (ore >= COMMODITY_RAW_ORE_COUNT) return false;

    int matching_pairs = 0;
    for (int m = 0; m < st->module_count; m++) {
        const station_module_t *f = &st->modules[m];
        if (f->type != MODULE_FURNACE || f->scaffold) continue;
        if (module_instance_input_ore(f) != ore) continue;
        if (!station_has_adjacent_hopper_for(st, f, ore)) continue;
        matching_pairs++;
    }
    if (ore == COMMODITY_CRYSTAL_ORE)
        return matching_pairs >= 2;
    return matching_pairs >= 1;
}

bool station_consumes(const station_t *st, commodity_t c) {
    /* Finished-good consumers feed demand, selling, and contracts. Frames
     * now sit in the middle of the whole ladder: fabs consume them to make
     * modules, and shipyards consume them again for repair-kit batches. */
    bool is_shipyard = station_has_module(st, MODULE_SHIPYARD);
    switch (c) {
        case COMMODITY_FERRITE_ORE:   return station_can_smelt(st, COMMODITY_FERRITE_ORE);
        case COMMODITY_CUPRITE_ORE:   return station_can_smelt(st, COMMODITY_CUPRITE_ORE);
        case COMMODITY_CRYSTAL_ORE:   return station_can_smelt(st, COMMODITY_CRYSTAL_ORE);
        case COMMODITY_FERRITE_INGOT: return station_has_module(st, MODULE_FRAME_PRESS);
        case COMMODITY_CUPRITE_INGOT:
            return station_has_module(st, MODULE_TRACTOR_FAB) ||
                   station_has_module(st, MODULE_ENGINE_FAB);
        case COMMODITY_CRYSTAL_INGOT:
            return station_has_module(st, MODULE_LASER_FAB) ||
                   station_has_module(st, MODULE_ENGINE_FAB);
        case COMMODITY_FRAME:
            /* A furnace builds every ingot pod from one frame shell. */
            return is_shipyard ||
                   station_has_module(st, MODULE_FURNACE) ||
                   station_has_module(st, MODULE_LASER_FAB) ||
                   station_has_module(st, MODULE_TRACTOR_FAB) ||
                   station_has_module(st, MODULE_ENGINE_FAB);
        case COMMODITY_LASER_MODULE:  return is_shipyard;
        case COMMODITY_TRACTOR_MODULE:return is_shipyard;
        case COMMODITY_REPAIR_KIT:
            return station_has_module(st, MODULE_DOCK) && !is_shipyard;
        case COMMODITY_ENGINE_MODULE: return is_shipyard;
        default: return false;
    }
}

bool station_produces(const station_t *st, commodity_t c) {
    switch (c) {
        case COMMODITY_FERRITE_INGOT: return station_can_smelt(st, COMMODITY_FERRITE_ORE);
        case COMMODITY_CUPRITE_INGOT: return station_can_smelt(st, COMMODITY_CUPRITE_ORE);
        case COMMODITY_CRYSTAL_INGOT: return station_can_smelt(st, COMMODITY_CRYSTAL_ORE);
        case COMMODITY_FRAME:         return station_has_module(st, MODULE_FRAME_PRESS);
        case COMMODITY_LASER_MODULE:  return station_has_module(st, MODULE_LASER_FAB);
        case COMMODITY_TRACTOR_MODULE:return station_has_module(st, MODULE_TRACTOR_FAB);
        case COMMODITY_REPAIR_KIT:    return station_has_module(st, MODULE_SHIPYARD);
        case COMMODITY_ENGINE_MODULE: return station_has_module(st, MODULE_ENGINE_FAB);
        default: return false;
    }
}

void rebuild_station_services(station_t *st) {
    st->services = 0;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].scaffold) continue;
        switch (st->modules[i].type) {
            case MODULE_REPAIR_BAY:     st->services |= STATION_SERVICE_REPAIR; break;
            case MODULE_LASER_FAB:      st->services |= STATION_SERVICE_UPGRADE_LASER; break;
            case MODULE_TRACTOR_FAB:    st->services |= STATION_SERVICE_UPGRADE_TRACTOR; break;
            case MODULE_FRAME_PRESS:    st->services |= STATION_SERVICE_UPGRADE_HOLD; break;
            default: break;
        }
    }
}

module_type_t station_dominant_module(const station_t *st) {
    static const module_type_t priority[] = {
        MODULE_FURNACE,
        MODULE_FRAME_PRESS, MODULE_LASER_FAB,
        MODULE_TRACTOR_FAB, MODULE_ENGINE_FAB,
        MODULE_SIGNAL_RELAY, MODULE_HOPPER,
    };
    for (int p = 0; p < (int)(sizeof(priority) / sizeof(priority[0])); p++) {
        for (int i = 0; i < st->module_count; i++) {
            if (st->modules[i].type == priority[p]) return priority[p];
        }
    }
    return MODULE_DOCK;
}

commodity_t station_primary_buy(const station_t *st) {
    module_type_t dom = station_dominant_module(st);
    switch (dom) {
        case MODULE_FRAME_PRESS: return COMMODITY_FERRITE_INGOT;
        case MODULE_LASER_FAB:   return COMMODITY_CRYSTAL_INGOT;
        case MODULE_TRACTOR_FAB: return COMMODITY_CUPRITE_INGOT;
        case MODULE_ENGINE_FAB:  return COMMODITY_FRAME;
        default: break;
    }
    return (commodity_t)-1;
}

commodity_t station_primary_sell(const station_t *st) {
    module_type_t dom = station_dominant_module(st);
    /* For dominant=FURNACE, infer the headline product from furnace
     * instance tags rather than station-wide count tiers. Prefer the
     * highest-tier tagged ingot present. */
    if (dom == MODULE_FURNACE) {
        bool has_fe = false, has_cu = false, has_cr = false;
        for (int i = 0; i < st->module_count; i++) {
            if (st->modules[i].type != MODULE_FURNACE ||
                st->modules[i].scaffold) {
                continue;
            }
            commodity_t out = module_instance_output(&st->modules[i]);
            if (out == COMMODITY_FERRITE_INGOT) has_fe = true;
            if (out == COMMODITY_CUPRITE_INGOT) has_cu = true;
            if (out == COMMODITY_CRYSTAL_INGOT) has_cr = true;
        }
        if (has_cr) return COMMODITY_CRYSTAL_INGOT;
        if (has_cu) return COMMODITY_CUPRITE_INGOT;
        if (has_fe) return COMMODITY_FERRITE_INGOT;
    }
    switch (dom) {
        case MODULE_FRAME_PRESS: return COMMODITY_FRAME;
        case MODULE_LASER_FAB:   return COMMODITY_LASER_MODULE;
        case MODULE_TRACTOR_FAB: return COMMODITY_TRACTOR_MODULE;
        case MODULE_ENGINE_FAB:  return COMMODITY_ENGINE_MODULE;
        default: break;
    }
    return (commodity_t)-1;
}

/* ------------------------------------------------------------------ */
/* Ring rotation / module world geometry                               */
/* ------------------------------------------------------------------ */

float station_ring_rotation(const station_t *st, int ring) {
    if (ring < 1 || ring > STATION_NUM_RINGS) return 0.0f;
    int idx = ring - 1;
    if (idx < MAX_ARMS) return st->arm_rotation[idx] + st->ring_offset[idx];
    return 0.0f;
}

vec2 module_world_pos_ring(const station_t *st, int ring, int slot) {
    if (ring < 1 || ring > STATION_NUM_RINGS) return st->pos;
    vec2 offset;
    if (compact_site(st, ring, slot, &offset))
        return station_local_to_world(st, offset);
    float angle = module_angle_ring(st, ring, slot);
    float r = station_has_yard_berths(st) ? yard_site(ring, slot).radius
                                         : STATION_RING_RADIUS[ring];
    return v2_add(st->pos, v2_scale(v2_from_angle(angle), r));
}

bool station_uses_hex_grid(const station_t *st) {
    if (!st) return false;
    if (st->planned) return true;
    for (int i = 0; i < st->module_count; i++)
        if (st->modules[i].ring == 0 && st->modules[i].type == MODULE_DOCK)
            return true;
    return false;
}

static bool station_sites_adjacent(const station_t *st,
                                   const station_module_t *left,
                                   const station_module_t *right) {
    if (station_uses_hex_grid(st))
        return cell_coord_distance(station_hex_site(left->ring, left->slot),
                                   station_hex_site(right->ring, right->slot)) == 1;
    vec2 p = module_world_pos_ring(st, left->ring, left->slot);
    vec2 q = module_world_pos_ring(st, right->ring, right->slot);
    float d2 = v2_dist_sq(p, q);
    return d2 > 0.0f && d2 <= 81.0f * 81.0f;
}

bool station_modules_adjacent(const station_t *st, int a, int b) {
    if (!st || a < 0 || b < 0 || a == b || a >= st->module_count ||
        b >= st->module_count || st->module_count > MAX_MODULES_PER_STATION)
        return false;
    const station_module_t *left = &st->modules[a], *right = &st->modules[b];
    if (left->scaffold || right->scaffold) return false;
    return station_sites_adjacent(st, left, right);
}

/* The third vertex of a touching pair must remain open for the ore. */
static bool hex_cradle_site(const station_t *st, cell_coord_t fc,
                            cell_coord_t hc, cell_coord_t blocked,
                            cell_coord_t *out) {
    if (cell_coord_distance(fc, hc) != 1) return false;
    for (int side = 0; side < 6; side++) {
        cell_coord_t site = cell_coord_neighbor(fc, side);
        if ((!site.q && !site.r) || !cell_coord_distance(site, blocked) ||
            cell_coord_distance(site, hc) != 1) continue;
        int i;
        for (i = 0; i < st->module_count; i++) {
            const station_module_t *m = &st->modules[i];
            if (!cell_coord_distance(site, station_hex_site(m->ring, m->slot))) break;
        }
        if (i < st->module_count) continue;
        if (out) *out = site;
        return true;
    }
    return false;
}

vec2 station_smelt_cradle(const station_t *st, int furnace, int hopper) {
    if (!st || furnace < 0 || hopper < 0 || furnace >= st->module_count ||
        hopper >= st->module_count || st->module_count > MAX_MODULES_PER_STATION)
        return st ? st->pos : v2(0, 0);
    const station_module_t *f = &st->modules[furnace], *h = &st->modules[hopper];
    if (station_has_refinery_cluster(st) && f->ring == 1 && f->slot == 2 &&
        h->ring == 2 && h->slot == 4)
        return station_local_to_world(st, hex_offset((cell_coord_t){-1,2}));
    vec2 a = module_world_pos_ring(st, f->ring, f->slot);
    vec2 b = module_world_pos_ring(st, h->ring, h->slot);
    vec2 mid = v2_scale(v2_add(a, b), 0.5f);
    if (!station_uses_hex_grid(st) || !station_modules_adjacent(st, furnace, hopper)) return mid;

    cell_coord_t site;
    if (!hex_cradle_site(st, station_hex_site(f->ring, f->slot),
                         station_hex_site(h->ring, h->slot),
                         (cell_coord_t){0,0}, &site)) return mid;
    return station_local_to_world(st, hex_offset(site));
}

bool station_module_surface_point_toward(const station_t *st,
                                         int module_idx,
                                         vec2 target_pos,
                                         vec2 *out_point) {
    if (!st || !out_point || !station_exists(st) || module_idx < 0 ||
        module_idx >= st->module_count) {
        return false;
    }
    const station_module_t *module = &st->modules[module_idx];
    if (module->scaffold) return false;

    vec2 module_pos = module_world_pos_ring(
        st, module->ring, module->slot);
    vec2 direction = v2_sub(target_pos, module_pos);
    float len = v2_len(direction);
    if (len > 0.001f) {
        direction = v2_scale(direction, 1.0f / len);
    } else {
        direction = v2_from_angle(module_angle_ring(
            st, module->ring, module->slot));
    }
    *out_point = v2_add(
        module_pos, v2_scale(direction, STATION_MODULE_COL_RADIUS));
    return true;
}

vec2 station_ring_point_velocity(const station_t *st, int ring, vec2 point) {
    if (!st) return v2(0.0f, 0.0f);
    if (ring < 1 || ring > STATION_NUM_RINGS)
        return st->jostle_vel;
    vec2 offset = v2_sub(point, st->pos);
    float omega = 0.0f;
    int idx = station_uses_hex_grid(st) || fabrication_cluster(st) || station_has_yard_berths(st) ||
              (ring == 2 && station_has_refinery_cluster(st))
            ? 0 : ring - 1;
    if (idx >= 0 && idx < MAX_ARMS)
        omega = st->arm_omega[idx];
    return v2_add(st->jostle_vel,
                  v2(-omega * offset.y, omega * offset.x));
}

vec2 module_world_velocity_ring(const station_t *st, int ring, int slot) {
    if (!st) return v2(0.0f, 0.0f);
    return station_ring_point_velocity(
        st, ring, module_world_pos_ring(st, ring, slot));
}

float module_angle_ring(const station_t *st, int ring, int slot) {
    if (ring < 1 || ring > STATION_NUM_RINGS) return 0.0f;
    vec2 offset;
    if (compact_site(st, ring, slot, &offset))
        return station_ring_rotation(st, 1) + fixp_atan2f(offset.y, offset.x);
    if (station_has_yard_berths(st)) {
        berth_site_t site = yard_site(ring, slot);
        return station_ring_rotation(st, 1) + TWO_PI_F * (float)site.arm / 3.0f +
               site.offset;
    }
    int slots = STATION_RING_SLOTS[ring];
    return TWO_PI_F * (float)slot / (float)slots + station_ring_rotation(st, ring);
}

float station_dock_lane_angle(const station_t *st, int ring, int slot) {
    if (ring < 1 || ring > STATION_NUM_RINGS) return 0.0f;
    int slots = STATION_RING_SLOTS[ring];
    if (slots <= 0) return module_angle_ring(st, ring, slot);
    float slot_arc = TWO_PI_F / (float)slots;
    float dir = (slot == 0) ? -1.0f : 1.0f;
    return module_angle_ring(st, ring, slot) + dir * slot_arc * 0.5f;
}

vec2 station_dock_lane_pos(const station_t *st, int ring, int slot,
                           float radius) {
    float angle = station_dock_lane_angle(st, ring, slot);
    return v2_add(st->pos, v2_scale(v2_from_angle(angle), radius));
}

bool station_ring_open_gap_lane(const station_t *st, int ring,
                                int *out_slot, float *out_offset) {
    if (!st || ring < 1 || ring > STATION_NUM_RINGS) return false;
    int slots_n = STATION_RING_SLOTS[ring];
    if (slots_n <= 0) return false;

    int slots[MAX_MODULES_PER_STATION];
    int count = 0;
    for (int i = 0; i < st->module_count && count < MAX_MODULES_PER_STATION; i++) {
        if (st->modules[i].ring != ring) continue;
        slots[count++] = st->modules[i].slot;
    }
    if (count <= 0) return false;

    for (int i = 1; i < count; i++) {
        int tmp = slots[i];
        int j = i - 1;
        while (j >= 0 && slots[j] > tmp) {
            slots[j + 1] = slots[j];
            j--;
        }
        slots[j + 1] = tmp;
    }

    int first = slots[0];
    int last = slots[count - 1];
    int gap_slots = first + slots_n - last;
    if (gap_slots <= 0) gap_slots += slots_n;

    if (out_slot) *out_slot = last;
    if (out_offset) {
        float slot_arc = TWO_PI_F / (float)slots_n;
        *out_offset = slot_arc * (float)gap_slots * 0.5f;
    }
    return true;
}

float station_ring_open_gap_angle(const station_t *st, int ring) {
    int slot = 0;
    float offset = 0.0f;
    if (!station_ring_open_gap_lane(st, ring, &slot, &offset)) return 0.0f;
    return module_angle_ring(st, ring, slot) + offset;
}

vec2 station_ring_open_gap_lane_pos(const station_t *st, int ring,
                                    float radius) {
    float angle = station_ring_open_gap_angle(st, ring);
    return v2_add(st->pos, v2_scale(v2_from_angle(angle), radius));
}

int ring_module_count(const station_t *st, int ring) {
    int count = 0;
    for (int i = 0; i < st->module_count; i++)
        if (st->modules[i].ring == ring) count++;
    return count;
}

bool station_has_ring(const station_t *st, int ring) {
    for (int i = 0; i < st->module_count; i++)
        if (st->modules[i].ring == ring) return true;
    return false;
}

bool ring_has_dock(const station_t *st, int ring) {
    for (int i = 0; i < st->module_count; i++)
        if (st->modules[i].ring == ring && st->modules[i].type == MODULE_DOCK && !st->modules[i].scaffold)
            return true;
    return false;
}

int station_ring_free_slot(const station_t *st, int ring, int port_count) {
    for (int slot = 0; slot < port_count; slot++) {
        bool taken = false;
        for (int i = 0; i < st->module_count; i++)
            if (st->modules[i].ring == ring && st->modules[i].slot == slot) { taken = true; break; }
        if (!taken) return slot;
    }
    return -1;
}

int station_placement_plan_at(const station_t *st, int ring, int slot) {
    if (!st) return -1;
    for (int p = 0; p < st->placement_plan_count; p++) {
        if ((int)st->placement_plans[p].ring == ring &&
            (int)st->placement_plans[p].slot == slot) {
            return p;
        }
    }
    return -1;
}

station_placement_status_t station_placement_validate(
    const station_t *st, module_type_t type, int ring, int slot,
    station_placement_mode_t mode) {
    if (!st || !station_exists(st))
        return STATION_PLACEMENT_INVALID_STATION;
    if ((unsigned)type >= MODULE_COUNT || module_is_dead(type))
        return STATION_PLACEMENT_INVALID_MODULE;
    if (st->module_count < 0 || st->module_count >= MAX_MODULES_PER_STATION)
        return STATION_PLACEMENT_STATION_FULL;
    if (ring < 1 || ring > STATION_NUM_RINGS ||
        !module_valid_on_ring(type, ring)) {
        return STATION_PLACEMENT_INVALID_RING;
    }
    if (slot < 0 || slot >= STATION_RING_SLOTS[ring])
        return STATION_PLACEMENT_INVALID_SLOT;

    for (int i = 0; i < st->module_count; i++) {
        if ((int)st->modules[i].ring == ring &&
            (int)st->modules[i].slot == slot) {
            return STATION_PLACEMENT_SLOT_OCCUPIED;
        }
    }

    if (station_uses_hex_grid(st)) {
        cell_coord_t site = station_hex_site(ring, slot);
        bool connected = cell_coord_distance(site, (cell_coord_t){0,0}) == 1;
        for (int i = 0; i < st->module_count && !connected; i++) {
            const station_module_t *m = &st->modules[i];
            connected = cell_coord_distance(site, station_hex_site(m->ring, m->slot)) == 1;
        }
        if (mode == STATION_PLACEMENT_PLAN) {
            for (int i = 0; i < st->placement_plan_count && !connected; i++)
                connected = cell_coord_distance(site, station_hex_site(
                    st->placement_plans[i].ring, st->placement_plans[i].slot)) == 1;
        }
        if (!connected) return STATION_PLACEMENT_INVALID_SLOT;
        for (int i = 0; i < st->module_count; i++) {
            const station_module_t *f = &st->modules[i];
            if (f->type != MODULE_FURNACE) continue;
            int hopper = station_furnace_hopper(st, i);
            if (hopper < 0) continue;
            const station_module_t *h = &st->modules[hopper];
            if (!hex_cradle_site(st, station_hex_site(f->ring, f->slot),
                                 station_hex_site(h->ring, h->slot), site, NULL))
                return STATION_PLACEMENT_SLOT_OCCUPIED;
        }
    }
    int planned = station_placement_plan_at(st, ring, slot);
    if (mode != STATION_PLACEMENT_PLAN) {
        if (planned >= 0 && st->placement_plans[planned].type != type)
            return STATION_PLACEMENT_RESERVED_FOR_OTHER;
    }
    if (mode == STATION_PLACEMENT_PHYSICAL) {
        if (module_requires_pair(type) &&
            !station_pair_satisfied(st, ring, slot, type)) {
            return STATION_PLACEMENT_MISSING_INPUT_PAIR;
        }
    }
    return STATION_PLACEMENT_OK;
}

const char *station_placement_status_label(station_placement_status_t status) {
    switch (status) {
    case STATION_PLACEMENT_OK:                 return "valid";
    case STATION_PLACEMENT_INVALID_STATION:    return "invalid station";
    case STATION_PLACEMENT_INVALID_MODULE:     return "invalid module";
    case STATION_PLACEMENT_STATION_FULL:       return "station full";
    case STATION_PLACEMENT_INVALID_RING:       return "invalid ring";
    case STATION_PLACEMENT_INVALID_SLOT:       return "invalid slot";
    case STATION_PLACEMENT_SLOT_OCCUPIED:      return "slot occupied";
    case STATION_PLACEMENT_RESERVED_FOR_OTHER: return "reserved for another module";
    case STATION_PLACEMENT_MISSING_INPUT_PAIR: return "missing input hopper";
    default:                                   return "invalid placement";
    }
}

int station_max_plannable_ring(const station_t *st) {
    if (!st) return 1;
    if (station_uses_hex_grid(st)) return STATION_NUM_RINGS;
    int counts[STATION_NUM_RINGS + 1] = {0};
    for (int m = 0; m < st->module_count; m++) {
        int ring = (int)st->modules[m].ring;
        if (ring >= 1 && ring <= STATION_NUM_RINGS) counts[ring]++;
    }
    for (int p = 0; p < st->placement_plan_count; p++) {
        int ring = (int)st->placement_plans[p].ring;
        if (ring >= 1 && ring <= STATION_NUM_RINGS) counts[ring]++;
    }
    int unlocked = 1;
    if (STATION_NUM_RINGS >= 2 && counts[1] >= 2) unlocked = 2;
    if (STATION_NUM_RINGS >= 3 && counts[2] >= 4) unlocked = 3;
    if (unlocked > STATION_NUM_RINGS) unlocked = STATION_NUM_RINGS;
    return unlocked;
}

/* ------------------------------------------------------------------ */
/* Slot pairing — cross-ring                                           */
/* ------------------------------------------------------------------ */

/* Closest-slot search on a target ring for a given canonical angle.
 * Ring rotations don't enter here: pairing is defined statically on
 * canonical (zero-rotation) slot angles so the rule is verifiable at
 * construction time, not at runtime ring-spin time. */
static int closest_slot_on_ring(int ring, float angle) {
    int slots = STATION_RING_SLOTS[ring];
    int best = 0;
    float best_d = 1e9f;
    for (int j = 0; j < slots; j++) {
        float aj = TWO_PI_F * (float)j / (float)slots;
        float d = fabsf(aj - angle);
        if (d > PI_F) d = TWO_PI_F - d;
        if (d < best_d) { best_d = d; best = j; }
    }
    return best;
}

int station_pair_neighbors(int ring, int slot, station_slot_pair_t out[2]) {
    if (ring < 1 || ring > STATION_NUM_RINGS) return 0;
    int slots = STATION_RING_SLOTS[ring];
    if (slot < 0 || slot >= slots) return 0;
    float angle = TWO_PI_F * (float)slot / (float)slots;
    int n = 0;
    /* Outer first (ring+1), then inner (ring-1). The smelt path
     * already prefers same-ordering for cross-ring beams, so this
     * keeps validator and renderer in agreement when a producer's
     * intake exists on both flanks. */
    int adj[] = { ring + 1, ring - 1 };
    for (int ri = 0; ri < 2; ri++) {
        int a = adj[ri];
        if (a < 1 || a > STATION_NUM_RINGS) continue;
        out[n].ring = a;
        out[n].slot = closest_slot_on_ring(a, angle);
        n++;
    }
    return n;
}

module_type_t station_module_at(const station_t *st, int ring, int slot) {
    if (!st || ring < 1 || ring > STATION_NUM_RINGS) return MODULE_COUNT;
    if (slot < 0 || slot >= STATION_RING_SLOTS[ring]) return MODULE_COUNT;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].ring != ring) continue;
        if (st->modules[i].slot != slot) continue;
        if (st->modules[i].scaffold) return MODULE_COUNT; /* not yet a real intake */
        return st->modules[i].type;
    }
    return MODULE_COUNT;
}

bool station_pair_satisfied(const station_t *st, int ring, int slot,
                            module_type_t type) {
    module_inputs_t req = module_required_inputs(type);
    if (req.count == 0) return true;
    if (req.any_satisfies) {
        for (int i = 0; i < req.count; i++) {
            if (type == MODULE_FURNACE) {
                if (station_has_paired_hopper(st, ring, slot, req.commodities[i]))
                    return true;
            } else if (station_find_hopper_for(st, req.commodities[i]) >= 0) {
                return true;
            }
        }
        return false;
    }
    /* All commodities must have a tagged hopper. */
    for (int i = 0; i < req.count; i++) {
        if (station_find_hopper_for(st, req.commodities[i]) < 0) return false;
    }
    return true;
}

int station_furnace_hopper(const station_t *st, int furnace) {
    if (!st || furnace < 0 || furnace >= st->module_count) return -1;
    const station_module_t *f = &st->modules[furnace];
    if (f->scaffold || f->type != MODULE_FURNACE) return -1;
    commodity_t ore = module_instance_input_ore(f);
    if (ore >= COMMODITY_RAW_ORE_COUNT) return -1;
    if (station_uses_hex_grid(st)) {
        for (int i = 0; i < st->module_count; i++) {
            const station_module_t *h = &st->modules[i];
            if (h->type == MODULE_HOPPER && h->commodity == ore && !h->scaffold &&
                hex_cradle_site(st, station_hex_site(f->ring, f->slot),
                                station_hex_site(h->ring, h->slot),
                                (cell_coord_t){0,0}, NULL)) return i;
        }
        return -1;
    }
    vec2 origin = module_world_pos_ring(st, f->ring, f->slot);
    float nearest = 1e18f;
    int best = -1;
    for (int offset = 1; offset >= -1; offset -= 2) {
        int ring = f->ring + offset;
        if (ring < 1 || ring > STATION_NUM_RINGS) continue;
        for (int i = 0; i < st->module_count; i++) {
            const station_module_t *h = &st->modules[i];
            if (h->ring != ring || h->scaffold || h->type != MODULE_HOPPER ||
                h->commodity != ore) continue;
            float d = v2_dist_sq(origin, module_world_pos_ring(st, ring, h->slot));
            if (d >= nearest) continue;
            nearest = d;
            best = i;
        }
    }
    return best;
}

int station_find_hopper_for(const station_t *st, commodity_t commodity) {
    if (!st) return -1;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type != MODULE_HOPPER) continue;
        if (st->modules[i].scaffold) continue;
        if ((commodity_t)st->modules[i].commodity == commodity) return i;
    }
    return -1;
}

int station_find_output_hopper_for_module(const station_t *st, const station_module_t *m) {
    if (!st || !m) return -1;
    commodity_t out = module_instance_output(m);
    if (out == COMMODITY_COUNT) return -1; /* services / hoppers / shipyard */
    return station_find_hopper_for(st, out);
}

/* ------------------------------------------------------------------ */
/* Demand: top shortage, severity, recommended pay multiplier.         */
/* ------------------------------------------------------------------ */

station_demand_t station_demand_for(const station_t *st, commodity_t c) {
    station_demand_t out = {
        .commodity  = COMMODITY_COUNT,
        .severity   = 0.0f,
        .price_mult = 1.0f,
    };
    station_supply_need_t need = station_supply_need_for(st, c);
    if (!need.should_open) return out;
    out.commodity = c;
    out.severity = need.severity;
    out.price_mult = need.price_mult;
    return out;
}

static float shortage01(float stock, float target) {
    if (target <= 0.0f) return 0.0f;
    float deficit = target - stock;
    if (deficit <= 0.0f) return 0.0f;
    float score = deficit / target;
    return score > 1.0f ? 1.0f : score;
}

float station_raw_ore_chain_need_score(const station_t *st, commodity_t ore) {
    if (!st || !station_is_active(st)) return 0.0f;
    if (ore >= COMMODITY_RAW_ORE_COUNT) return 0.0f;
    if (!station_can_smelt(st, ore)) return 0.0f;

    commodity_t ingot = commodity_refined_form(ore);
    if (ingot == ore || ingot >= COMMODITY_COUNT) return 0.0f;

    float ingot_room = MAX_PRODUCT_STOCK - station_inventory_amount(st, ingot);
    if (ingot_room <= FLOAT_EPSILON) return 0.0f;

    float score = shortage01(station_inventory_amount(st, ingot), MAX_PRODUCT_STOCK);
    switch (ore) {
    case COMMODITY_FERRITE_ORE:
        if (station_has_module(st, MODULE_FRAME_PRESS)) {
            score = fmaxf(shortage01(station_inventory_amount(st, COMMODITY_FRAME),
                                      MAX_PRODUCT_STOCK),
                          shortage01(station_inventory_amount(st, ingot), 12.0f) * 0.5f);
        }
        break;
    case COMMODITY_CRYSTAL_ORE:
        if (station_has_module(st, MODULE_LASER_FAB)) {
            score = fmaxf(shortage01(station_inventory_amount(st, COMMODITY_LASER_MODULE),
                                      12.0f),
                          shortage01(station_inventory_amount(st, ingot), 12.0f) * 0.5f);
        }
        break;
    case COMMODITY_CUPRITE_ORE:
        if (station_has_module(st, MODULE_TRACTOR_FAB)) {
            score = fmaxf(shortage01(station_inventory_amount(st, COMMODITY_TRACTOR_MODULE),
                                      12.0f),
                          shortage01(station_inventory_amount(st, ingot), 12.0f) * 0.5f);
        }
        break;
    default:
        break;
    }

    return score;
}

float station_raw_ore_need_score(const station_t *st, commodity_t ore) {
    float chain_need = station_raw_ore_chain_need_score(st, ore);
    if (chain_need <= 0.0f) return 0.0f;
    float raw_gate = shortage01(st->_inventory_cache[ore],
                                REFINERY_HOPPER_CAPACITY * 0.5f);
    return chain_need * raw_gate;
}

station_supply_need_t station_supply_need_for(const station_t *st,
                                              commodity_t c) {
    station_supply_need_t out = {
        .commodity = COMMODITY_COUNT,
        .price_mult = 1.0f,
        .should_close = true,
    };
    if (!st || !station_is_active(st) || c >= COMMODITY_COUNT) return out;

    out.commodity = c;
    out.stock = station_inventory_amount(st, c);
    /* Frames sealed as other pods' shells are spent; only free frames
     * meet a frame need. */
    if (c == COMMODITY_FRAME)
        out.stock = fmaxf(0.0f, out.stock - st->_physical_frame_shell_cache);
    out.eligible = station_consumes(st, c);
    out.locally_produced = station_produces(st, c);

    if (c < COMMODITY_RAW_ORE_COUNT) {
        out.eligible = station_can_smelt(st, c);
        out.open_target = REFINERY_HOPPER_CAPACITY * 0.5f;
        out.target = REFINERY_HOPPER_CAPACITY * 0.95f;
        out.close_target = REFINERY_HOPPER_CAPACITY * 0.95f;
        out.severity = station_raw_ore_need_score(st, c);
        out.deficit = fmaxf(0.0f, out.target - out.stock);
        out.should_open = out.eligible && out.severity > 0.0f;
        out.should_close = !out.eligible ||
                           station_raw_ore_chain_need_score(st, c) <= 0.0f ||
                           out.stock >= out.close_target;
    } else if (c == COMMODITY_FERRITE_INGOT ||
               c == COMMODITY_CUPRITE_INGOT ||
               c == COMMODITY_CRYSTAL_INGOT) {
        out.open_target = MAX_PRODUCT_STOCK * 0.9f;
        out.target = MAX_PRODUCT_STOCK * 0.9f;
        out.close_target = MAX_PRODUCT_STOCK * 0.95f;
    } else if (c == COMMODITY_FRAME ||
               c == COMMODITY_LASER_MODULE ||
               c == COMMODITY_TRACTOR_MODULE ||
               c == COMMODITY_ENGINE_MODULE) {
        out.open_target = 12.0f;
        out.target = 12.0f;
        out.close_target = 12.0f;
    } else if (c == COMMODITY_REPAIR_KIT &&
               station_has_module(st, MODULE_DOCK) &&
               !station_has_module(st, MODULE_SHIPYARD)) {
        out.eligible = true;
        out.open_target = REPAIR_KIT_STOCK_CAP * 0.25f;
        out.target = REPAIR_KIT_STOCK_CAP;
        out.close_target = REPAIR_KIT_STOCK_CAP * 0.95f;
    } else {
        out.eligible = false;
    }

    if (c >= COMMODITY_RAW_ORE_COUNT) {
        out.deficit = fmaxf(0.0f, out.target - out.stock);
        if (out.open_target > 0.0f)
            out.severity = fminf(1.0f,
                                 fmaxf(0.0f, out.open_target - out.stock) /
                                     out.open_target);
        out.should_open = out.eligible && !out.locally_produced &&
                          out.stock < out.open_target;
        out.should_close = out.stock >= out.close_target;
    }
    out.price_mult = 1.0f + 0.5f * out.severity;
    return out;
}

station_demand_t station_top_demand(const station_t *st) {
    station_demand_t out = {
        .commodity  = COMMODITY_COUNT,
        .severity   = 0.0f,
        .price_mult = 1.0f,
    };
    if (!st || !station_is_active(st)) return out;

    for (int c = 0; c < COMMODITY_COUNT; c++) {
        station_demand_t d = station_demand_for(st, (commodity_t)c);
        if (d.severity > out.severity) out = d;
    }
    return out;
}

static bool station_has_adjacent_hopper_for(const station_t *st,
                                            const station_module_t *m,
                                            commodity_t commodity) {
    if (!m) return false;
    return station_has_paired_hopper(st, m->ring, m->slot, commodity);
}

static bool station_has_paired_hopper(const station_t *st, int ring, int slot,
                                      commodity_t commodity) {
    if (!st || commodity == COMMODITY_COUNT) return false;
    for (int i = 0; i < st->module_count; i++) {
        const station_module_t *h = &st->modules[i];
        if (h->scaffold) continue;
        if (h->type != MODULE_HOPPER) continue;
        if ((commodity_t)h->commodity != commodity) continue;
        if (station_uses_hex_grid(st)) {
            if (hex_cradle_site(st, station_hex_site(ring, slot),
                                station_hex_site(h->ring, h->slot),
                                (cell_coord_t){0,0}, NULL)) return true;
            continue;
        }
        int dr = (int)h->ring - ring;
        if (dr == 1 || dr == -1) return true;
    }
    return false;
}

commodity_t station_default_module_commodity(const station_t *st,
                                             module_type_t type) {
    if (type == MODULE_FURNACE)
        return module_furnace_default_output();
    if (type != MODULE_HOPPER)
        return COMMODITY_COUNT;

    if (st) {
        for (int m = 0; m < st->module_count; m++) {
            if (st->modules[m].scaffold) continue;
            module_inputs_t req = module_instance_required_inputs(&st->modules[m]);
            for (int i = 0; i < req.count; i++) {
                commodity_t c = req.commodities[i];
                bool covered = false;
                for (int n = 0; n < st->module_count; n++) {
                    if (st->modules[n].scaffold) continue;
                    if (st->modules[n].type != MODULE_HOPPER) continue;
                    if ((commodity_t)st->modules[n].commodity == c) {
                        covered = true;
                        break;
                    }
                }
                if (!covered) return c;
            }
        }
    }
    return COMMODITY_FERRITE_ORE;
}

station_layout_status_t station_module_layout_status(const station_t *st,
                                                     const station_module_t *m) {
    if (!st || !m) return STATION_LAYOUT_OK;
    if (m->scaffold) return STATION_LAYOUT_OK;
    if (!module_is_producer(m->type) && !module_is_shipyard(m->type)) return STATION_LAYOUT_OK;

    /* Inputs: every required input commodity must have a matching hopper.
     * For FURNACE the schema says any_satisfies; under per-instance tagging
     * the actual input is the one ore that matches the furnace's tag. */
    if (m->type == MODULE_FURNACE) {
        commodity_t ore = module_instance_input_ore(m);
        if (ore != COMMODITY_COUNT && !station_has_adjacent_hopper_for(st, m, ore)) {
            return STATION_LAYOUT_MISSING_INPUT_HOPPER;
        }
    } else {
        module_inputs_t req = module_required_inputs(m->type);
        if (req.any_satisfies) {
            bool ok = false;
            for (int i = 0; i < req.count; i++) {
                if (station_find_hopper_for(st, req.commodities[i]) >= 0) { ok = true; break; }
            }
            if (req.count > 0 && !ok) return STATION_LAYOUT_MISSING_INPUT_HOPPER;
        } else {
            for (int i = 0; i < req.count; i++) {
                if (station_find_hopper_for(st, req.commodities[i]) < 0)
                    return STATION_LAYOUT_MISSING_INPUT_HOPPER;
            }
        }
    }

    /* Output hopper: required only when a different on-station producer
     * declares the same commodity as one of its inputs. If nothing
     * locally consumes this output, the smelt/fab pipeline writes
     * straight to station inventory and a hauler picks it up — no
     * staging hopper needed. SHIPYARD's output is a physical scaffold
     * body and falls through the COMMODITY_COUNT branch naturally. */
    commodity_t out = module_instance_output(m);
    if (out != COMMODITY_COUNT) {
        bool has_local_consumer = false;
        for (int j = 0; j < st->module_count && !has_local_consumer; j++) {
            if (j == (int)(m - st->modules)) continue;
            if (st->modules[j].scaffold) continue;
            module_inputs_t cons = module_instance_required_inputs(&st->modules[j]);
            for (int k = 0; k < cons.count; k++) {
                if (cons.commodities[k] == out) { has_local_consumer = true; break; }
            }
        }
        if (has_local_consumer && station_find_hopper_for(st, out) < 0) {
            return STATION_LAYOUT_MISSING_OUTPUT_HOPPER;
        }
    }
    return STATION_LAYOUT_OK;
}

/* ------------------------------------------------------------------ */
/* Module-flow diagnostics                                             */
/* ------------------------------------------------------------------ */

#define STATION_FLOW_DIAG_EPS 0.01f
#define STATION_FLOW_DIAG_SLOW_RATE 1.0f

static float station_flow_rate_between_modules(const station_t *st,
                                                const station_module_t *p,
                                                const station_module_t *c) {
    return station_sites_adjacent(st, p, c) ? 5.0f : 0.0f;
}

static bool station_flow_accepts_input(const station_module_t *consumer,
                                       commodity_t commodity) {
    const module_schema_t *cs = module_schema(consumer->type);
    if (cs->kind == MODULE_KIND_PRODUCER) {
        commodity_t input = consumer->type == MODULE_FURNACE
                          ? module_instance_input_ore(consumer)
                          : cs->input;
        if (input == commodity) return true;
    }
    if (cs->kind == MODULE_KIND_STORAGE) {
        if ((commodity_t)consumer->commodity == commodity) return true;
    }
    return false;
}

typedef struct {
    bool any;
    bool any_space;
    float best_rate;
} station_flow_consumer_status_t;

static station_flow_consumer_status_t
station_flow_consumer_status(const station_t *st, int producer_idx,
                             commodity_t commodity) {
    station_flow_consumer_status_t status = {0};
    for (int c = 0; c < st->module_count; c++) {
        if (c == producer_idx) continue;
        if (st->modules[c].scaffold) continue;
        if (!station_flow_accepts_input(&st->modules[c], commodity)) continue;
        float cap = module_buffer_capacity(st->modules[c].type);
        if (cap <= 0.0f) continue;
        if (!station_modules_adjacent(st, producer_idx, c)) continue;
        status.any = true;
        if (st->modules[c].input_buffer + STATION_FLOW_DIAG_EPS >= cap) continue;
        status.any_space = true;
        status.best_rate = 5.0f;
    }
    return status;
}

static commodity_t station_flow_storage_tag(const station_module_t *m) {
    commodity_t tag = (commodity_t)m->commodity;
    if (tag >= COMMODITY_COUNT) return COMMODITY_COUNT;
    /* Raw-ore hoppers are physical fragment-smelt anchors. Finished
     * goods hoppers participate in module flow. */
    if (tag < COMMODITY_RAW_ORE_COUNT) return COMMODITY_COUNT;
    return tag;
}

station_flow_diag_t station_module_flow_diag(const station_t *st,
                                             int module_index) {
    if (!st) return STATION_FLOW_DIAG_NONE;
    if (!station_is_active(st)) return STATION_FLOW_DIAG_NONE;
    if (module_index < 0 || module_index >= st->module_count ||
        module_index >= MAX_MODULES_PER_STATION)
        return STATION_FLOW_DIAG_NONE;

    const station_module_t *m = &st->modules[module_index];
    if (m->scaffold) {
        return m->build_progress < 1.0f
             ? STATION_FLOW_DIAG_AWAITING_SUPPLY
             : STATION_FLOW_DIAG_NONE;
    }

    module_kind_t kind = module_kind(m->type);
    if (kind == MODULE_KIND_SERVICE || kind == MODULE_KIND_NONE)
        return STATION_FLOW_DIAG_NONE;

    if (kind == MODULE_KIND_STORAGE) {
        commodity_t tag = station_flow_storage_tag(m);
        if (tag == COMMODITY_COUNT) return STATION_FLOW_DIAG_NONE;
        float cap = module_buffer_capacity(m->type);
        if (cap > 0.0f && st->modules[module_index].output_buffer + STATION_FLOW_DIAG_EPS >= cap)
            return STATION_FLOW_DIAG_OUTPUT_FULL;
        station_flow_consumer_status_t downstream =
            station_flow_consumer_status(st, module_index, tag);
        if (st->modules[module_index].output_buffer > STATION_FLOW_DIAG_EPS) {
            if (!downstream.any) return STATION_FLOW_DIAG_NO_CONSUMER;
            if (!downstream.any_space) return STATION_FLOW_DIAG_CONSUMER_FULL;
            if (downstream.best_rate <= STATION_FLOW_DIAG_SLOW_RATE)
                return STATION_FLOW_DIAG_SLOW_FEED;
            return STATION_FLOW_DIAG_RUNNING;
        }
        if (downstream.any && !downstream.any_space)
            return STATION_FLOW_DIAG_CONSUMER_FULL;
        if (downstream.any && station_inventory_amount(st, tag) <= STATION_FLOW_DIAG_EPS)
            return STATION_FLOW_DIAG_NO_INPUT;
        return downstream.any_space ? STATION_FLOW_DIAG_RUNNING
                                    : STATION_FLOW_DIAG_NONE;
    }

    if (kind == MODULE_KIND_SHIPYARD) {
        if (st->pending_scaffold_count <= 0) return STATION_FLOW_DIAG_NONE;
        return st->modules[module_index].input_buffer > STATION_FLOW_DIAG_EPS
             ? STATION_FLOW_DIAG_RUNNING
             : STATION_FLOW_DIAG_NO_INPUT;
    }

    commodity_t output = module_instance_output(m);
    float cap = module_buffer_capacity(m->type);
    if (cap > 0.0f && st->modules[module_index].output_buffer + STATION_FLOW_DIAG_EPS >= cap)
        return STATION_FLOW_DIAG_OUTPUT_FULL;

    if (output != COMMODITY_COUNT &&
        st->modules[module_index].output_buffer > STATION_FLOW_DIAG_EPS) {
        station_flow_consumer_status_t downstream =
            station_flow_consumer_status(st, module_index, output);
        if (!downstream.any) return STATION_FLOW_DIAG_NO_CONSUMER;
        if (!downstream.any_space) return STATION_FLOW_DIAG_CONSUMER_FULL;
        if (downstream.best_rate <= STATION_FLOW_DIAG_SLOW_RATE)
            return STATION_FLOW_DIAG_SLOW_FEED;
    }

    if (m->processing) return STATION_FLOW_DIAG_RUNNING;
    commodity_t input = m->type == MODULE_FURNACE
                      ? module_instance_input_ore(m)
                      : module_schema_input(m->type);
    if (input != COMMODITY_COUNT &&
        st->modules[module_index].input_buffer <= STATION_FLOW_DIAG_EPS)
        return STATION_FLOW_DIAG_NO_INPUT;

    if (st->modules[module_index].input_buffer > STATION_FLOW_DIAG_EPS ||
        st->modules[module_index].output_buffer > STATION_FLOW_DIAG_EPS ||
        st->modules[module_index].craft_progress > STATION_FLOW_DIAG_EPS)
        return STATION_FLOW_DIAG_RUNNING;

    return STATION_FLOW_DIAG_NONE;
}

const char *station_flow_diag_label(station_flow_diag_t diag) {
    switch (diag) {
    case STATION_FLOW_DIAG_RUNNING:         return "running";
    case STATION_FLOW_DIAG_NO_INPUT:        return "missing input";
    case STATION_FLOW_DIAG_OUTPUT_FULL:     return "output full";
    case STATION_FLOW_DIAG_NO_CONSUMER:     return "no valid consumer";
    case STATION_FLOW_DIAG_CONSUMER_FULL:   return "consumer full";
    case STATION_FLOW_DIAG_SLOW_FEED:       return "slow route";
    case STATION_FLOW_DIAG_AWAITING_SUPPLY: return "scaffold needs supply";
    case STATION_FLOW_DIAG_NONE:
    default:                                return "idle";
    }
}

static int station_clamped_module_count(int module_count)
{
    if (module_count < 0) return 0;
    if (module_count > MAX_MODULES_PER_STATION) return MAX_MODULES_PER_STATION;
    return module_count;
}

void station_reconcile_module_diag_for_identity(station_t *st,
                                                const station_module_t *modules,
                                                int module_count)
{
    if (!st) return;
    int old_count = station_clamped_module_count(st->module_count);
    int new_count = station_clamped_module_count(module_count);
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        bool same_live_slot = modules &&
            m < old_count &&
            m < new_count &&
            station_module_identity_equal(&st->modules[m], &modules[m]);
        if (!same_live_slot)
            st->modules[m].flow_diag = STATION_FLOW_DIAG_NONE;
    }
}

station_flow_diag_t station_module_flow_diag_view(const station_t *st,
                                                  int module_index,
                                                  bool mirrored_authoritative)
{
    if (!st || module_index < 0 || module_index >= st->module_count ||
        module_index >= MAX_MODULES_PER_STATION) {
        return STATION_FLOW_DIAG_NONE;
    }
    if (mirrored_authoritative)
        return (station_flow_diag_t)st->modules[module_index].flow_diag;
    if (st->modules[module_index].flow_diag != STATION_FLOW_DIAG_NONE)
        return (station_flow_diag_t)st->modules[module_index].flow_diag;
    return station_module_flow_diag(st, module_index);
}

static int station_flow_diag_rank(station_flow_diag_t diag)
{
    switch (diag) {
    case STATION_FLOW_DIAG_AWAITING_SUPPLY: return 60;
    case STATION_FLOW_DIAG_OUTPUT_FULL:     return 50;
    case STATION_FLOW_DIAG_CONSUMER_FULL:   return 49;
    case STATION_FLOW_DIAG_NO_CONSUMER:     return 48;
    case STATION_FLOW_DIAG_NO_INPUT:        return 47;
    case STATION_FLOW_DIAG_SLOW_FEED:       return 30;
    case STATION_FLOW_DIAG_RUNNING:         return 10;
    case STATION_FLOW_DIAG_NONE:
    default:                                return 0;
    }
}

bool station_flow_summary(const station_t *st, bool mirrored_authoritative,
                          station_flow_summary_t *out)
{
    if (!out) return false;
    *out = (station_flow_summary_t){
        .diag = STATION_FLOW_DIAG_NONE,
        .module_index = -1,
        .module_type = MODULE_COUNT,
        .active_count = 0,
    };
    if (!st) return false;

    int best_rank = 0;
    for (int i = 0; i < st->module_count && i < MAX_MODULES_PER_STATION; i++) {
        station_flow_diag_t diag =
            station_module_flow_diag_view(st, i, mirrored_authoritative);
        if (diag == STATION_FLOW_DIAG_NONE) continue;
        if (diag == STATION_FLOW_DIAG_RUNNING) out->active_count++;
        int rank = station_flow_diag_rank(diag);
        if (rank > best_rank) {
            best_rank = rank;
            out->diag = diag;
            out->module_index = i;
            out->module_type = st->modules[i].type;
        }
    }

    if (out->module_index >= 0 && out->diag != STATION_FLOW_DIAG_RUNNING)
        return true;
    if (out->active_count > 0) {
        out->diag = STATION_FLOW_DIAG_RUNNING;
        out->module_index = -1;
        out->module_type = MODULE_COUNT;
        return true;
    }
    *out = (station_flow_summary_t){
        .diag = STATION_FLOW_DIAG_NONE,
        .module_index = -1,
        .module_type = MODULE_COUNT,
        .active_count = 0,
    };
    return false;
}

bool station_flow_summary_format(const station_flow_summary_t *summary,
                                 char *out, size_t cap)
{
    if (!summary || !out || cap == 0) return false;
    out[0] = '\0';
    if (summary->diag == STATION_FLOW_DIAG_NONE) return false;

    if (summary->diag == STATION_FLOW_DIAG_RUNNING) {
        int active = summary->active_count > 0 ? summary->active_count : 1;
        snprintf(out, cap, "FLOW %d module%s active", active,
                 active == 1 ? "" : "s");
        return true;
    }

    const char *module = "module";
    if ((int)summary->module_type >= 0 && summary->module_type < MODULE_COUNT)
        module = module_type_name(summary->module_type);
    snprintf(out, cap, "FLOW %s: %s", module,
             station_flow_diag_label(summary->diag));
    return true;
}

#define STATION_PLAN_CANDIDATE_CAP (MAX_MODULES_PER_STATION + 8)

static station_module_t station_plan_make_module(const station_t *st,
                                                 module_type_t type,
                                                 int ring,
                                                 int slot)
{
    station_module_t m = {0};
    m.type = type;
    m.ring = (uint8_t)ring;
    m.slot = (uint8_t)slot;
    m.build_progress = 1.0f;
    m.last_smelt_commodity = LAST_SMELT_NONE;
    m.commodity = (uint8_t)station_default_module_commodity(st, type);
    return m;
}

static bool station_plan_same_slot(const station_module_t *m, int ring, int slot)
{
    return m && (int)m->ring == ring && (int)m->slot == slot;
}

static int station_plan_collect_candidates(const station_t *st,
                                           int skip_ring,
                                           int skip_slot,
                                           station_module_t *out,
                                           int cap)
{
    int count = 0;
    if (!st || !out || cap <= 0) return 0;
    for (int i = 0; i < st->module_count && count < cap; i++) {
        const station_module_t *m = &st->modules[i];
        if (m->scaffold) continue;
        if (station_plan_same_slot(m, skip_ring, skip_slot)) continue;
        out[count++] = *m;
    }
    for (int p = 0; p < st->placement_plan_count && count < cap; p++) {
        int ring = (int)st->placement_plans[p].ring;
        int slot = (int)st->placement_plans[p].slot;
        if (ring == skip_ring && slot == skip_slot) continue;
        out[count++] = station_plan_make_module(
            st, st->placement_plans[p].type, ring, slot);
    }
    return count;
}

static commodity_t station_plan_module_output(const station_module_t *m)
{
    if (!m) return COMMODITY_COUNT;
    if (module_kind(m->type) == MODULE_KIND_STORAGE) {
        commodity_t tag = (commodity_t)m->commodity;
        return tag < COMMODITY_COUNT ? tag : COMMODITY_COUNT;
    }
    return module_instance_output(m);
}

static bool station_plan_best_output_peer(const station_t *st,
                                          const station_module_t *producer,
                                          commodity_t commodity,
                                          const station_module_t *mods,
                                          int mod_count,
                                          const station_module_t **out_peer,
                                          float *out_rate)
{
    const station_module_t *best = NULL;
    float best_rate = 0.0f;
    if (!producer || commodity == COMMODITY_COUNT) return false;
    for (int i = 0; i < mod_count; i++) {
        const station_module_t *peer = &mods[i];
        if (!station_flow_accepts_input(peer, commodity)) continue;
        if (module_buffer_capacity(peer->type) <= 0.0f) continue;
        float rate = station_flow_rate_between_modules(st, producer, peer);
        if (rate > best_rate) {
            best_rate = rate;
            best = peer;
        }
    }
    if (!best) return false;
    if (out_peer) *out_peer = best;
    if (out_rate) *out_rate = best_rate;
    return true;
}

static bool station_plan_best_input_peer(const station_t *st,
                                         const station_module_t *consumer,
                                         commodity_t commodity,
                                         const station_module_t *mods,
                                         int mod_count,
                                         const station_module_t **out_peer,
                                         float *out_rate)
{
    const station_module_t *best = NULL;
    float best_rate = 0.0f;
    if (!consumer || commodity == COMMODITY_COUNT) return false;
    for (int i = 0; i < mod_count; i++) {
        const station_module_t *peer = &mods[i];
        if (station_plan_module_output(peer) != commodity) continue;
        if (module_buffer_capacity(peer->type) <= 0.0f) continue;
        float rate = station_flow_rate_between_modules(st, peer, consumer);
        if (rate > best_rate) {
            best_rate = rate;
            best = peer;
        }
    }
    if (!best) return false;
    if (out_peer) *out_peer = best;
    if (out_rate) *out_rate = best_rate;
    return true;
}

static void station_plan_consider_hint(station_plan_flow_hint_t *out,
                                       station_flow_diag_t diag,
                                       station_plan_flow_role_t role,
                                       const station_module_t *peer,
                                       commodity_t commodity,
                                       float rate)
{
    int rank = station_flow_diag_rank(diag);
    int old_rank = station_flow_diag_rank(out->diag);
    if (rank < old_rank) return;
    if (rank == old_rank &&
        !(out->role == STATION_PLAN_FLOW_ROLE_INPUT &&
          role == STATION_PLAN_FLOW_ROLE_OUTPUT))
        return;
    out->diag = diag;
    out->role = role;
    out->peer_type = peer ? peer->type : MODULE_COUNT;
    out->commodity = commodity;
    out->rate = rate;
}

bool station_plan_flow_hint(const station_t *st, module_type_t type,
                            int ring, int slot,
                            station_plan_flow_hint_t *out)
{
    station_module_t planned;
    station_module_t candidates[STATION_PLAN_CANDIDATE_CAP];
    int candidate_count;
    module_kind_t kind;

    if (!out) return false;
    *out = (station_plan_flow_hint_t){
        .diag = STATION_FLOW_DIAG_NONE,
        .role = STATION_PLAN_FLOW_ROLE_NONE,
        .peer_type = MODULE_COUNT,
        .commodity = COMMODITY_COUNT,
        .rate = 0.0f,
    };
    if (!st || !station_exists(st) || ring < 1 || ring > STATION_NUM_RINGS)
        return false;

    planned = station_plan_make_module(st, type, ring, slot);
    kind = module_kind(type);
    if (kind == MODULE_KIND_NONE || kind == MODULE_KIND_SERVICE)
        return false;

    candidate_count = station_plan_collect_candidates(
        st, ring, slot, candidates, STATION_PLAN_CANDIDATE_CAP);

    if (kind == MODULE_KIND_STORAGE) {
        const station_module_t *peer = NULL;
        float rate = 0.0f;
        commodity_t tag = station_plan_module_output(&planned);
        if (tag == COMMODITY_COUNT) return false;
        if (!station_plan_best_output_peer(st, &planned, tag, candidates,
                                           candidate_count, &peer, &rate)) {
            station_plan_consider_hint(out, STATION_FLOW_DIAG_NO_CONSUMER,
                                       STATION_PLAN_FLOW_ROLE_OUTPUT, NULL,
                                       tag, 0.0f);
        } else if (rate <= STATION_FLOW_DIAG_SLOW_RATE) {
            station_plan_consider_hint(out, STATION_FLOW_DIAG_SLOW_FEED,
                                       STATION_PLAN_FLOW_ROLE_OUTPUT, peer,
                                       tag, rate);
        } else {
            station_plan_consider_hint(out, STATION_FLOW_DIAG_RUNNING,
                                       STATION_PLAN_FLOW_ROLE_OUTPUT, peer,
                                       tag, rate);
        }
        return out->diag != STATION_FLOW_DIAG_NONE;
    }

    if (kind == MODULE_KIND_PRODUCER || kind == MODULE_KIND_SHIPYARD) {
        module_inputs_t req = module_instance_required_inputs(&planned);
        bool any_input_source = false;
        for (int i = 0; i < req.count; i++) {
            const station_module_t *peer = NULL;
            float rate = 0.0f;
            commodity_t input = req.commodities[i];
            if (station_plan_best_input_peer(st, &planned, input, candidates,
                                             candidate_count, &peer, &rate)) {
                any_input_source = true;
                station_plan_consider_hint(
                    out,
                    rate <= STATION_FLOW_DIAG_SLOW_RATE
                        ? STATION_FLOW_DIAG_SLOW_FEED
                        : STATION_FLOW_DIAG_RUNNING,
                    STATION_PLAN_FLOW_ROLE_INPUT, peer, input, rate);
            } else if (!req.any_satisfies) {
                station_plan_consider_hint(out, STATION_FLOW_DIAG_NO_INPUT,
                                           STATION_PLAN_FLOW_ROLE_INPUT, NULL,
                                           input, 0.0f);
                break;
            }
        }
        if (req.any_satisfies && req.count > 0 && !any_input_source) {
            station_plan_consider_hint(out, STATION_FLOW_DIAG_NO_INPUT,
                                       STATION_PLAN_FLOW_ROLE_INPUT, NULL,
                                       req.commodities[0], 0.0f);
        }

        commodity_t output = module_instance_output(&planned);
        if (output != COMMODITY_COUNT) {
            const station_module_t *peer = NULL;
            float rate = 0.0f;
            if (!station_plan_best_output_peer(st, &planned, output, candidates,
                                               candidate_count, &peer, &rate)) {
                station_plan_consider_hint(out, STATION_FLOW_DIAG_NO_CONSUMER,
                                           STATION_PLAN_FLOW_ROLE_OUTPUT,
                                           NULL, output, 0.0f);
            } else if (rate <= STATION_FLOW_DIAG_SLOW_RATE) {
                station_plan_consider_hint(out, STATION_FLOW_DIAG_SLOW_FEED,
                                           STATION_PLAN_FLOW_ROLE_OUTPUT,
                                           peer, output, rate);
            } else {
                station_plan_consider_hint(out, STATION_FLOW_DIAG_RUNNING,
                                           STATION_PLAN_FLOW_ROLE_OUTPUT,
                                           peer, output, rate);
            }
        }
    }

    return out->diag != STATION_FLOW_DIAG_NONE;
}

bool station_plan_flow_hint_format(const station_plan_flow_hint_t *hint,
                                   char *out, size_t cap)
{
    const char *peer = "module";
    const char *commodity = NULL;
    if (!hint || !out || cap == 0) return false;
    out[0] = '\0';
    if (hint->diag == STATION_FLOW_DIAG_NONE) return false;
    if ((int)hint->peer_type >= 0 && hint->peer_type < MODULE_COUNT)
        peer = module_type_name(hint->peer_type);
    if (hint->commodity >= 0 && hint->commodity < COMMODITY_COUNT)
        commodity = commodity_name(hint->commodity);

    switch (hint->diag) {
    case STATION_FLOW_DIAG_RUNNING:
        if (hint->role == STATION_PLAN_FLOW_ROLE_INPUT)
            snprintf(out, cap, "flow: well-connected input from %s", peer);
        else if (hint->role == STATION_PLAN_FLOW_ROLE_OUTPUT)
            snprintf(out, cap, "flow: well-connected output to %s", peer);
        else
            snprintf(out, cap, "flow: well-connected");
        return true;
    case STATION_FLOW_DIAG_SLOW_FEED:
        if (hint->role == STATION_PLAN_FLOW_ROLE_INPUT)
            snprintf(out, cap, "flow: slow input from %s", peer);
        else
            snprintf(out, cap, "flow: slow route to %s", peer);
        return true;
    case STATION_FLOW_DIAG_NO_INPUT:
        if (commodity)
            snprintf(out, cap, "flow: missing %s input", commodity);
        else
            snprintf(out, cap, "flow: missing input");
        return true;
    case STATION_FLOW_DIAG_NO_CONSUMER:
        if (commodity)
            snprintf(out, cap, "flow: no valid consumer for %s", commodity);
        else
            snprintf(out, cap, "flow: no valid local consumer");
        return true;
    default:
        snprintf(out, cap, "flow: %s", station_flow_diag_label(hint->diag));
        return true;
    }
}

float station_clamp_operator_price(float requested, float baseline)
{
    if (!(requested > 0.0f)) return 0.0f;
    if (!(baseline > 0.0f)) return requested;
    float lo = baseline * 0.5f;
    float hi = baseline * 2.0f;
    if (requested < lo) return lo;
    if (requested > hi) return hi;
    return requested;
}

const char *station_short_name(int station_idx) {
    /* Founding stations have stable, well-known short names that match
     * the in-fiction station identities. Anything beyond the three
     * founders is a player-built outpost — return a generic short tag
     * with the index so distinct outposts read distinctly in the UI.
     *
     * Helper is shared/station_util so both the docked trade UI and any
     * test or server-side code that wants to render lineage can use the
     * same names. The 16-byte static buffer for outposts caps at
     * MAX_STATIONS = 128, so "Outpost 127" still fits. */
    static char outpost_buf[16];
    switch (station_idx) {
    case 0: return "Prospect";
    case 1: return "Kepler";
    case 2: return "Helios";
    case SIGNAL_FREEPORT_STATION_INDEX: return "Blackglass";
    default:
        if (station_idx < 0 || station_idx >= MAX_STATIONS) return "?";
        snprintf(outpost_buf, sizeof(outpost_buf), "Outpost %d", station_idx);
        return outpost_buf;
    }
}
