/*
 * sim_ai.c -- NPC ship subsystem.
 * Extracted from game_sim.c: target finding, steering, physics,
 * spawn, state machines (MINER / HAULER / TOW), and the per-tick
 * step_npc_ships() dispatcher.
 */
#include "sim_ai.h"
#include "npc_contacts.h"
#include "broken_corridor.h"
#include "sim_production.h"
#include "tractor.h"
#include "sim_nav.h"
#include "sim_flight.h"
#include "signal_intelligence.h"
#include "signal_connectome_brain.h"
#include "sim_scent.h"
#include "sim_ship.h"
#include "sim_physics.h"
#include "sim_mining.h"
#include "sim_construction.h"
#include "signal_model.h"
#include "manifest.h"
#include "commodity.h"
#include "contract_fit.h"
#include "ship.h"
#include "game_sim.h" /* SHIP_COLLISION_DAMAGE_THRESHOLD/_SCALE */
#include "../shared/protocol.h"
#include "../shared/npc_identity.h"
#include "cargo_receipt_issue.h"
#include "gossip.h"
#include "chain_log.h"
#include "sha256.h"
#include "station_authority.h"
#include "actor_principal_resolver.h"
#include "public_actor_resolver.h"
#include "contract_ownership.h"
#include "cargo_receipt_trust.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool station_is_hauler_logistics_node(const station_t *st);

#define FRONTIER_DIRECTOR_BASE_INTERVAL 30.0f
#define FRONTIER_DIRECTOR_MIN_INTERVAL 1.0f
#define FRONTIER_DIRECTOR_MAX_PLANNED 8
#define NPC_DELIVERY_ORIGIN_CREDIT_RATE 0.10f
#define NPC_DELIVERY_DUE_TICKS (120u * 60u * 8u)
#define NPC_PICKUP_ACTION_SCAFFOLD_TOW 0xfeu

typedef struct {
    module_type_t type;
    uint8_t ring;
    uint8_t slot;
} frontier_starter_plan_t;

static const frontier_starter_plan_t FRONTIER_STARTER_PLANS[] = {
    { MODULE_HOPPER,  1, 1 },
    { MODULE_FURNACE, 2, 2 },
};

static int frontier_planned_limit(int virtual_pilots) {
    if (virtual_pilots <= 0) return 0;
    int limit = 1 + virtual_pilots / 250;
    if (limit > FRONTIER_DIRECTOR_MAX_PLANNED)
        limit = FRONTIER_DIRECTOR_MAX_PLANNED;
    return limit;
}

static float frontier_director_interval(int virtual_pilots) {
    if (virtual_pilots <= 0) return FRONTIER_DIRECTOR_BASE_INTERVAL;
    float n = fixp_sqrtf((float)virtual_pilots);
    if (n < 1.0f) n = 1.0f;
    float interval = FRONTIER_DIRECTOR_BASE_INTERVAL / n;
    if (interval < FRONTIER_DIRECTOR_MIN_INTERVAL)
        interval = FRONTIER_DIRECTOR_MIN_INTERVAL;
    return interval;
}

static int frontier_virtual_logistics_budget(int virtual_pilots) {
    if (virtual_pilots <= 0) return 0;
    int budget = 1 + virtual_pilots / 250;
    if (budget > 8) budget = 8;
    return budget;
}

static void character_free_for_npc(world_t *w, int npc_slot);
static void npc_emit_route_danger_memory(world_t *w,
                                         npc_ship_t *npc,
                                         float damage,
                                         uint8_t cause);
static commodity_t npc_primary_finished_cargo(const npc_ship_t *npc);
static float npc_route_reputation_strength(const npc_ship_t *npc,
                                           int source_station,
                                           int dest_station,
                                           commodity_t commodity);
static float npc_route_safety_damage_multiplier(const npc_ship_t *npc);

void frontier_virtual_pilots_set(world_t *w, int count) {
    if (!w) return;
    if (count < 0) count = 0;
    if (count > SIGNAL_FRONTIER_VIRTUAL_PILOTS_MAX)
        count = SIGNAL_FRONTIER_VIRTUAL_PILOTS_MAX;
    w->frontier_virtual_pilots = count;
    if (count > 0 && w->frontier_plan_timer <= 0.0f)
        w->frontier_plan_timer = 0.1f;
}

static int frontier_count_planned_outposts(const world_t *w) {
    int count = 0;
    if (!w) return 0;
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        if (w->stations[s].planned) count++;
    }
    return count;
}

static int frontier_count_scaffold_work(const world_t *w, module_type_t type) {
    int count = 0;
    if (!w) return 0;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_exists(st)) continue;
        for (int i = 0; i < st->pending_scaffold_count; i++) {
            if (st->pending_scaffolds[i].type == type)
                count++;
        }
    }
    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        const scaffold_t *sc = &w->scaffolds[i];
        if (!sc->active || sc->module_type != type) continue;
        if (sc->state == SCAFFOLD_NASCENT ||
            sc->state == SCAFFOLD_LOOSE ||
            sc->state == SCAFFOLD_TOWING ||
            sc->state == SCAFFOLD_SNAPPING)
            count++;
    }
    return count;
}

static int frontier_count_module_plans(const world_t *w, module_type_t type) {
    int count = 0;
    if (!w) return 0;
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_exists(st)) continue;
        if (st->planned_owner != -1) continue;
        for (int p = 0; p < st->placement_plan_count; p++)
            if (st->placement_plans[p].type == type) count++;
    }
    return count;
}

static int frontier_find_free_station_slot(const world_t *w) {
    if (!w) return -1;
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        if (!station_exists(&w->stations[s])) return s;
    }
    return -1;
}

static void frontier_hash_u32(sha256_ctx_t *ctx, uint32_t v) {
    uint8_t le[4] = {
        (uint8_t)(v & 0xFFu),
        (uint8_t)((v >> 8) & 0xFFu),
        (uint8_t)((v >> 16) & 0xFFu),
        (uint8_t)((v >> 24) & 0xFFu),
    };
    sha256_update(ctx, le, sizeof(le));
}

static void frontier_founder_pubkey(const world_t *w, int slot, vec2 pos,
                                    uint8_t out[32]) {
    static const uint8_t domain[] = {
        'S','I','G','N','A','L','-','F','R','O','N','T','I','E','R',
        '-','P','I','L','O','T','-','v','1'
    };
    sha256_ctx_t ctx;
    uint32_t x_bits = 0;
    uint32_t y_bits = 0;
    memcpy(&x_bits, &pos.x, sizeof(x_bits));
    memcpy(&y_bits, &pos.y, sizeof(y_bits));
    sha256_init(&ctx);
    sha256_update(&ctx, domain, sizeof(domain));
    frontier_hash_u32(&ctx, w ? w->belt_seed : 0);
    frontier_hash_u32(&ctx, (uint32_t)slot);
    frontier_hash_u32(&ctx, w ? w->frontier_plans_created : 0);
    frontier_hash_u32(&ctx, x_bits);
    frontier_hash_u32(&ctx, y_bits);
    sha256_final(&ctx, out);
}

static bool frontier_queue_scaffold_order(world_t *w, module_type_t type) {
    if (!w) return false;
    commodity_t mat = module_build_material_lookup(type);
    int best_station = -1;
    int best_pending = 999;
    float best_stock = -1.0f;
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_sells_scaffold(st, type)) continue;
        if (st->pending_scaffold_count >= 4) continue;
        float stock = (mat < COMMODITY_COUNT)
            ? station_inventory_amount(st, mat) : 0.0f;
        if (best_station < 0 ||
            st->pending_scaffold_count < best_pending ||
            (st->pending_scaffold_count == best_pending && stock > best_stock)) {
            best_station = s;
            best_pending = st->pending_scaffold_count;
            best_stock = stock;
        }
    }
    if (best_station < 0) return false;
    station_t *st = &w->stations[best_station];
    int idx = st->pending_scaffold_count++;
    st->pending_scaffolds[idx].type = type;
    st->pending_scaffolds[idx].owner = -1;
    if (type == MODULE_SIGNAL_RELAY)
        w->frontier_scaffold_orders++;
    else
        w->frontier_module_scaffold_orders++;
    SIM_LOG("[frontier] queued %s scaffold at station %d\n",
            module_type_name(type), best_station);
    return true;
}

static void frontier_remove_pending_scaffold(station_t *st, int idx) {
    if (!st || idx < 0 || idx >= st->pending_scaffold_count) return;
    for (int i = idx; i < st->pending_scaffold_count - 1; i++)
        st->pending_scaffolds[i] = st->pending_scaffolds[i + 1];
    st->pending_scaffold_count--;
}

static bool frontier_virtual_manufacture_type(world_t *w, module_type_t type) {
    if (!w) return false;
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        for (int p = 0; p < st->pending_scaffold_count; p++) {
            if (st->pending_scaffolds[p].type != type) continue;
            int owner = st->pending_scaffolds[p].owner;
            int idx = spawn_scaffold(w, type, st->pos, owner);
            if (idx < 0) return false;
            scaffold_t *sc = &w->scaffolds[idx];
            sc->state = SCAFFOLD_LOOSE;
            sc->owner = owner;
            sc->built_at_station = -1;
            float angle = (float)((w->frontier_virtual_scaffolds_manufactured % 16u)
                                  * 0.3926990817f);
            sc->pos = v2_add(st->pos,
                             v2_scale(v2_from_angle(angle), 180.0f));
            sc->vel = v2(0.0f, 0.0f);
            frontier_remove_pending_scaffold(st, p);
            w->frontier_virtual_scaffolds_manufactured++;
            SIM_LOG("[frontier] virtual pilots manufactured %s scaffold at station %d\n",
                    module_type_name(type), s);
            return true;
        }
    }
    return false;
}

static bool frontier_virtual_manufacture_one(world_t *w) {
    static const module_type_t PRIORITY[] = {
        MODULE_SIGNAL_RELAY,
        MODULE_HOPPER,
        MODULE_FURNACE,
    };
    for (int i = 0; i < (int)(sizeof(PRIORITY) / sizeof(PRIORITY[0])); i++)
        if (frontier_virtual_manufacture_type(w, PRIORITY[i])) return true;
    return false;
}

static int frontier_find_planned_relay_destination(const world_t *w) {
    if (!w) return -1;
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (st->planned) return s;
    }
    return -1;
}

static bool frontier_slot_occupied_or_inflight(const world_t *w,
                                               int station_idx,
                                               int ring,
                                               int slot) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS) return true;
    const station_t *st = &w->stations[station_idx];
    for (int m = 0; m < st->module_count; m++) {
        if ((int)st->modules[m].ring != ring) continue;
        if ((int)st->modules[m].slot != slot) continue;
        return true;
    }
    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        const scaffold_t *sc = &w->scaffolds[i];
        if (!sc->active) continue;
        if (sc->state != SCAFFOLD_SNAPPING) continue;
        if (sc->placed_station != station_idx) continue;
        if (sc->placed_ring != ring || sc->placed_slot != slot) continue;
        return true;
    }
    return false;
}

static int frontier_find_active_module_destination(const world_t *w,
                                                  module_type_t type,
                                                  int *out_ring,
                                                  int *out_slot) {
    if (!w) return -1;
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        for (int p = 0; p < st->placement_plan_count; p++) {
            if (st->placement_plans[p].type != type) continue;
            int ring = st->placement_plans[p].ring;
            int slot = st->placement_plans[p].slot;
            if (frontier_slot_occupied_or_inflight(w, s, ring, slot))
                continue;
            if (out_ring) *out_ring = ring;
            if (out_slot) *out_slot = slot;
            return s;
        }
    }
    return -1;
}

static bool frontier_virtual_deliver_one(world_t *w) {
    if (!w) return false;
    static const module_type_t PRIORITY[] = {
        MODULE_SIGNAL_RELAY,
        MODULE_HOPPER,
        MODULE_FURNACE,
    };
    for (int pi = 0; pi < (int)(sizeof(PRIORITY) / sizeof(PRIORITY[0])); pi++) {
        module_type_t type = PRIORITY[pi];
        for (int i = 0; i < MAX_SCAFFOLDS; i++) {
            scaffold_t *sc = &w->scaffolds[i];
            if (!sc->active) continue;
            if (sc->state != SCAFFOLD_LOOSE) continue;
            if (sc->owner >= 0 || scaffold_has_tractor(sc)) continue;
            if (sc->module_type != type) continue;
            if (type == MODULE_SIGNAL_RELAY && sc->placed_station >= 0)
                continue;

            if (type == MODULE_SIGNAL_RELAY) {
                int dest = frontier_find_planned_relay_destination(w);
                if (dest < 0) continue;
                station_t *st = &w->stations[dest];
                sc->pos = st->pos;
                sc->vel = v2(0.0f, 0.0f);
                sc->placed_station = dest;
                w->frontier_virtual_scaffold_deliveries++;
                SIM_LOG("[frontier] virtual pilots delivered signal relay scaffold to station %d\n",
                        dest);
                return true;
            }

            int ring = -1, slot = -1;
            int dest = frontier_find_active_module_destination(w, type,
                                                               &ring, &slot);
            if (dest < 0) continue;
            station_t *st = &w->stations[dest];
            sc->state = SCAFFOLD_SNAPPING;
            sc->placed_station = dest;
            sc->placed_ring = ring;
            sc->placed_slot = slot;
            sc->pos = module_world_pos_ring(st, ring, slot);
            sc->vel = v2(0.0f, 0.0f);
            w->frontier_virtual_scaffold_deliveries++;
            SIM_LOG("[frontier] virtual pilots delivered %s scaffold to station %d ring %d slot %d\n",
                    module_type_name(type), dest, ring, slot);
            return true;
        }
    }
    return false;
}

static bool frontier_virtual_supply_one(world_t *w) {
    if (!w) return false;
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_exists(st) || st->planned) continue;
        if (st->scaffold && st->scaffold_progress < 1.0f) {
            st->scaffold_progress = 1.0f;
            activate_outpost(w, s, OUTPOST_COMPLETION_VIRTUAL_SUPPLY, NULL);
            w->frontier_virtual_supply_deliveries++;
            SIM_LOG("[frontier] virtual pilots supplied station scaffold at station %d\n", s);
            return true;
        }
    }
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_is_active(st) || st->scaffold) continue;
        for (int m = 0; m < st->module_count; m++) {
            station_module_t *mod = &st->modules[m];
            if (!mod->scaffold) continue;
            if (mod->build_progress >= 1.0f) continue;
            mod->build_progress = 1.0f;
            w->frontier_virtual_supply_deliveries++;
            SIM_LOG("[frontier] virtual pilots supplied %s at station %d\n",
                    module_type_name(mod->type), s);
            return true;
        }
    }
    return false;
}

static void frontier_run_virtual_logistics(world_t *w) {
    int budget = frontier_virtual_logistics_budget(w ? w->frontier_virtual_pilots : 0);
    for (int i = 0; i < budget; i++) {
        if (frontier_virtual_supply_one(w)) continue;
        if (frontier_virtual_deliver_one(w)) continue;
        if (frontier_virtual_manufacture_one(w)) continue;
        break;
    }
}

static bool frontier_plan_outpost(world_t *w) {
    if (!w) return false;
    int slot = frontier_find_free_station_slot(w);
    if (slot < 0) return false;

    const float golden_angle = 2.39996323f;
    uint32_t seed = w->frontier_plans_created * 17u + w->tick * 3u + 11u;
    for (int pass = 0; pass < MAX_STATIONS; pass++) {
        int parent_idx = (int)((seed + (uint32_t)pass) % (uint32_t)MAX_STATIONS);
        const station_t *parent = &w->stations[parent_idx];
        if (!station_is_active(parent)) continue;
        if (!station_provides_signal(parent)) continue;
        if (parent->signal_range <= OUTPOST_MIN_DISTANCE * 2.0f) continue;

        for (int a = 0; a < 24; a++) {
            uint32_t k = seed + (uint32_t)pass * 24u + (uint32_t)a;
            float angle = (float)k * golden_angle;
            float band = 0.55f + 0.30f * (float)(k % 7u) / 6.0f;
            float dist = parent->signal_range * band;
            if (dist < OUTPOST_MIN_DISTANCE * 1.25f)
                dist = OUTPOST_MIN_DISTANCE * 1.25f;
            vec2 pos = v2_add(parent->pos,
                              v2_scale(v2_from_angle(angle), dist));
            if (!can_place_outpost(w, pos)) continue;

            if (slot >= w->station_count) w->station_count = slot + 1;
            station_t *st = &w->stations[slot];
            station_cleanup(st);
            memset(st, 0, sizeof(*st));
            (void)station_manifest_bootstrap(st);
            snprintf(st->name, sizeof(st->name), "Frontier %02d", slot);
            st->pos = pos;
            st->planned = true;
            st->planned_owner = -1;

            uint8_t founder[32];
            frontier_founder_pubkey(w, slot, pos, founder);
            station_authority_init_outpost(st, founder,
                                           (uint64_t)(w->time * 128.0f));
            if (!world_ensure_station_actor_ids(w)) {
                station_cleanup(st);
                memset(st, 0, sizeof(*st));
                (void)station_manifest_bootstrap(st);
                return false;
            }
            chain_log_health_set(st, CHAIN_HEALTH_FRESH, false, 0, NULL,
                                 "virtual frontier pilot planned outpost");
            outpost_record_planted(w, st, slot, false);
            st->radius = 0.0f;
            st->dock_radius = 0.0f;
            st->signal_range = 0.0f;
            st->arm_count = 0;
            for (int r = 0; r < MAX_ARMS; r++) {
                st->arm_rotation[r] = 0.0f;
                st->ring_offset[r] = 0.0f;
                st->arm_speed[r] = 0.0f;
            }

            w->frontier_plans_created++;
            emit_event(w, (sim_event_t){
                .type = SIM_EVENT_OUTPOST_PLACED,
                .player_id = -1,
                .outpost_placed = { .slot = slot },
            });
            SIM_LOG("[frontier] virtual pilots planned outpost at slot %d\n", slot);
            return true;
        }
    }
    return false;
}

static bool frontier_station_has_module_or_plan(const station_t *st,
                                                module_type_t type) {
    if (!st) return false;
    for (int m = 0; m < st->module_count; m++) {
        if (st->modules[m].type == type) return true;
    }
    for (int p = 0; p < st->placement_plan_count; p++) {
        if (st->placement_plans[p].type == type) return true;
    }
    return false;
}

static bool frontier_slot_reserved(const station_t *st, int ring, int slot) {
    if (!st) return true;
    for (int m = 0; m < st->module_count; m++) {
        if ((int)st->modules[m].ring == ring &&
            (int)st->modules[m].slot == slot) {
            return true;
        }
    }
    for (int p = 0; p < st->placement_plan_count; p++) {
        if ((int)st->placement_plans[p].ring == ring &&
            (int)st->placement_plans[p].slot == slot) {
            return true;
        }
    }
    return false;
}

static bool frontier_add_module_plan(world_t *w, int station_idx,
                                     const frontier_starter_plan_t *plan) {
    if (!w || !plan) return false;
    if (station_idx < SIGNAL_FIRST_OUTPOST_INDEX || station_idx >= MAX_STATIONS) return false;
    station_t *st = &w->stations[station_idx];
    if (!station_exists(st)) return false;
    if (st->planned_owner != -1) return false;
    if (st->placement_plan_count >= 8) return false;
    if (frontier_station_has_module_or_plan(st, plan->type)) return false;
    if (frontier_slot_reserved(st, plan->ring, plan->slot)) return false;
    int idx = st->placement_plan_count++;
    st->placement_plans[idx].type = plan->type;
    st->placement_plans[idx].ring = plan->ring;
    st->placement_plans[idx].slot = plan->slot;
    st->placement_plans[idx].owner = -1;
    w->frontier_module_plans_created++;
    SIM_LOG("[frontier] planned %s at station %d ring %u slot %u\n",
            module_type_name(plan->type), station_idx,
            (unsigned)plan->ring, (unsigned)plan->slot);
    return true;
}

static int frontier_ensure_starter_module_plans(world_t *w) {
    int created = 0;
    if (!w) return 0;
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_exists(st)) continue;
        if (!st->planned && !station_is_active(st)) continue;
        if (st->planned_owner != -1) continue;
        for (int i = 0; i < (int)(sizeof(FRONTIER_STARTER_PLANS) /
                                  sizeof(FRONTIER_STARTER_PLANS[0])); i++) {
            if (frontier_add_module_plan(w, s, &FRONTIER_STARTER_PLANS[i]))
                created++;
        }
    }
    return created;
}

static void frontier_queue_scaffolds_for_module_plans(world_t *w) {
    if (!w) return;
    for (int i = 0; i < (int)(sizeof(FRONTIER_STARTER_PLANS) /
                              sizeof(FRONTIER_STARTER_PLANS[0])); i++) {
        module_type_t type = FRONTIER_STARTER_PLANS[i].type;
        int needed = frontier_count_module_plans(w, type);
        int work = frontier_count_scaffold_work(w, type);
        while (work < needed) {
            if (!frontier_queue_scaffold_order(w, type)) break;
            work++;
        }
    }
}

static float frontier_pressure_for_pilots(int virtual_pilots) {
    if (virtual_pilots <= 0) return 0.0f;
    return clampf((float)virtual_pilots / 1000.0f, 0.0f, 1.0f);
}

static frontier_director_decision_action_t frontier_decision_action_for(
    const frontier_director_decision_t *d) {
    if (!d) return FRONTIER_DIRECTOR_DECISION_NONE;
    if (d->planned_after > d->planned_before)
        return FRONTIER_DIRECTOR_DECISION_PLAN_OUTPOST;
    if (d->relay_orders_created > 0)
        return FRONTIER_DIRECTOR_DECISION_QUEUE_RELAY;
    if (d->module_plans_created > 0)
        return FRONTIER_DIRECTOR_DECISION_PLAN_STARTER_MODULES;
    if (d->module_scaffold_orders_created > 0)
        return FRONTIER_DIRECTOR_DECISION_QUEUE_MODULE_SCAFFOLDS;
    if (d->logistics_actions > 0)
        return FRONTIER_DIRECTOR_DECISION_VIRTUAL_LOGISTICS;
    return FRONTIER_DIRECTOR_DECISION_NONE;
}

bool frontier_director_step_with_decision(world_t *w,
                                          float dt,
                                          frontier_director_decision_t *decision) {
    if (decision) memset(decision, 0, sizeof(*decision));
    if (!w || w->frontier_virtual_pilots <= 0 || dt <= 0.0f) return false;
    w->frontier_plan_timer -= dt;
    if (w->frontier_plan_timer > 0.0f) return false;

    uint32_t manufactured_before = w->frontier_virtual_scaffolds_manufactured;
    uint32_t deliveries_before = w->frontier_virtual_scaffold_deliveries;
    uint32_t supply_before = w->frontier_virtual_supply_deliveries;
    uint32_t module_plans_before = w->frontier_module_plans_created;
    uint32_t relay_orders_before = w->frontier_scaffold_orders;
    uint32_t module_orders_before = w->frontier_module_scaffold_orders;
    int planned_before = frontier_count_planned_outposts(w);
    int relay_work_before = frontier_count_scaffold_work(w, MODULE_SIGNAL_RELAY);
    int plan_limit = frontier_planned_limit(w->frontier_virtual_pilots);

    frontier_run_virtual_logistics(w);

    int planned = planned_before;
    if (planned < plan_limit && frontier_plan_outpost(w))
        planned++;

    int relay_work = frontier_count_scaffold_work(w, MODULE_SIGNAL_RELAY);
    if (relay_work < planned)
        (void)frontier_queue_scaffold_order(w, MODULE_SIGNAL_RELAY);

    (void)frontier_ensure_starter_module_plans(w);
    frontier_queue_scaffolds_for_module_plans(w);

    w->frontier_plan_timer = frontier_director_interval(w->frontier_virtual_pilots);

    if (decision) {
        uint32_t manufactured_after = w->frontier_virtual_scaffolds_manufactured;
        uint32_t deliveries_after = w->frontier_virtual_scaffold_deliveries;
        uint32_t supply_after = w->frontier_virtual_supply_deliveries;
        decision->virtual_pilots = w->frontier_virtual_pilots;
        decision->plan_limit = plan_limit;
        decision->planned_before = planned_before;
        decision->planned_after = frontier_count_planned_outposts(w);
        decision->relay_work_before = relay_work_before;
        decision->relay_work_after =
            frontier_count_scaffold_work(w, MODULE_SIGNAL_RELAY);
        decision->logistics_actions =
            (int)((manufactured_after - manufactured_before) +
                  (deliveries_after - deliveries_before) +
                  (supply_after - supply_before));
        decision->module_plans_created =
            (int)(w->frontier_module_plans_created - module_plans_before);
        decision->relay_orders_created =
            (int)(w->frontier_scaffold_orders - relay_orders_before);
        decision->module_scaffold_orders_created =
            (int)(w->frontier_module_scaffold_orders - module_orders_before);
        decision->frontier_pressure =
            frontier_pressure_for_pilots(w->frontier_virtual_pilots);
        decision->action = frontier_decision_action_for(decision);
    }
    return true;
}

void step_frontier_director(world_t *w, float dt) {
    (void)frontier_director_step_with_decision(w, dt, NULL);
}

static int hauler_reserve_units(void) {
    return (int)ceilf(HAULER_RESERVE - 0.0001f);
}

static void npc_custody_pubkey(const npc_ship_t *npc, int npc_slot,
                               uint8_t out[32]) {
    uint8_t role = npc ? (uint8_t)npc->role : 0;
    uint8_t home = npc ? (uint8_t)npc->home_station : 0xFFu;
    npc_custody_pubkey_from_fields(npc ? npc->session_token : NULL,
                                   npc_slot, role, home, out);
}

static const cargo_receipt_chain_t *npc_cargo_store_chain_at(
    const cargo_store_t *store, uint16_t index) {
    const ship_receipts_t *receipts =
        cargo_store_receipts_const(store);
    if (!receipts || !receipts->chains ||
        index >= receipts->count) {
        return NULL;
    }
    return &receipts->chains[index];
}

typedef struct {
    int64_t ledger_delta_signed;
    uint8_t ledger_pubkey[32];
    ship_t *debit_ship;
} npc_cargo_trade_t;

static bool npc_trade_delta_from_amount(float amount, bool debit,
                                        int64_t *out_delta) {
    if (!out_delta || !isfinite(amount) || amount <= 0.0f ||
        amount > LEDGER_FLOAT_LIMIT) {
        return false;
    }
    int64_t rounded = (int64_t)llroundf(amount);
    if (rounded <= 0) return false;
    *out_delta = debit ? -rounded : rounded;
    return true;
}

static bool npc_delivery_payout_delta(
    const delivery_shipment_t *shipment,
    int64_t *out_delta) {
    if (!shipment || !out_delta ||
        shipment->quantity_total == 0 ||
        shipment->quantity_delivered >= shipment->quantity_total ||
        !isfinite(shipment->destination_payout) ||
        shipment->destination_payout <= 0.0f ||
        shipment->destination_payout > LEDGER_FLOAT_LIMIT) {
        return false;
    }

    int64_t rounded_total =
        (int64_t)llroundf(shipment->destination_payout);
    if (rounded_total <= 0) return false;

    int64_t quantity = (int64_t)shipment->quantity_total;
    int64_t ordinal = (int64_t)shipment->quantity_delivered;
    int64_t delta = rounded_total / quantity;
    int64_t remainder = rounded_total % quantity;
    if (ordinal < remainder) delta++;
    if (delta <= 0) return false;

    *out_delta = delta;
    return true;
}

/*
 * One-unit NPC custody move. Both allocation-backed cargo stores are cloned
 * and fully staged around the pre-signed receipt before the station log is
 * touched. Paid moves also stage the authoring station's ledger and the
 * spending ship's credit statistic. A rejected/failed TRANSFER or TRADE
 * append therefore leaves every gameplay domain unchanged; success only swaps
 * already-complete stores and ledger state.
 */
static bool npc_transfer_cargo_between_stores(
    world_t *w,
    int author_station,
    const uint8_t from_pubkey[32],
    const uint8_t to_pubkey[32],
    cargo_store_t *source,
    uint16_t source_index,
    cargo_store_t *destination,
    const npc_cargo_trade_t *trade,
    cargo_unit_t *out_unit,
    cargo_receipt_chain_t *out_chain) {
    static const uint8_t zero32[32] = {0};
    if (!w || !source || !destination || source == destination ||
        author_station < 0 ||
        author_station >= w->station_count ||
        author_station >= MAX_STATIONS ||
        !source->manifest.units ||
        source_index >= source->manifest.count ||
        (trade &&
         (trade->ledger_delta_signed == 0 ||
          memcmp(trade->ledger_pubkey, zero32, sizeof(zero32)) == 0))) {
        return false;
    }
    bool include_trade = trade != NULL;
    station_t *station = &w->stations[author_station];
    cargo_unit_t unit = source->manifest.units[source_index];
    cargo_receipt_chain_t incoming = {0};
    const cargo_receipt_chain_t *attached =
        npc_cargo_store_chain_at(source, source_index);
    if (attached) incoming = *attached;

    cargo_receipt_prepared_transfer_t prepared =
        cargo_receipt_prepare_transfer(
            w, author_station, from_pubkey, to_pubkey,
            &unit, &incoming, include_trade,
            include_trade ? trade->ledger_delta_signed : 0,
            include_trade ? trade->ledger_pubkey : NULL);
    if (prepared.link_status != CARGO_RECEIPT_TRANSFER_LINK_READY ||
        prepared.preflight_status != CHAIN_LOG_APPEND_OK ||
        incoming.len >= CARGO_RECEIPT_CHAIN_MAX_LEN) {
        return false;
    }
    cargo_receipt_chain_t outgoing = incoming;
    outgoing.links[outgoing.len++] = prepared.receipt;

    cargo_store_t staged_source = {0};
    cargo_store_t staged_destination = {0};
    station_t staged_ledger = {0};
    ship_t staged_debit_stats = {0};
    if (!cargo_store_clone(&staged_source, source) ||
        !cargo_store_clone(&staged_destination, destination)) {
        cargo_store_cleanup(&staged_source);
        cargo_store_cleanup(&staged_destination);
        return false;
    }
    cargo_unit_t removed = {0};
    cargo_receipt_chain_t removed_chain = {0};
    if (!cargo_store_remove_with_chain(
            &staged_source, source_index,
            &removed, &removed_chain) ||
        memcmp(&removed, &unit, sizeof(unit)) != 0 ||
        memcmp(&removed_chain, &incoming, sizeof(incoming)) != 0 ||
        !cargo_store_push_with_chain(
            &staged_destination, &unit, &outgoing)) {
        cargo_store_cleanup(&staged_source);
        cargo_store_cleanup(&staged_destination);
        return false;
    }

    if (include_trade) {
        staged_ledger.ledger_count = station->ledger_count;
        memcpy(staged_ledger.ledger, station->ledger,
               sizeof(staged_ledger.ledger));
        float before = ledger_balance_by_pubkey(
            &staged_ledger, trade->ledger_pubkey);
        float delta = (float)trade->ledger_delta_signed;
        if (delta > 0.0f) {
            ledger_earn_by_pubkey(
                &staged_ledger, trade->ledger_pubkey, delta);
        } else {
            if (trade->debit_ship) {
                staged_debit_stats.stat_credits_spent =
                    trade->debit_ship->stat_credits_spent;
            }
            ledger_force_debit_by_pubkey(
                &staged_ledger, trade->ledger_pubkey, -delta,
                trade->debit_ship ? &staged_debit_stats : NULL);
        }
        float after = ledger_balance_by_pubkey(
            &staged_ledger, trade->ledger_pubkey);
        if (fabsf((after - before) - delta) > 0.001f) {
            cargo_store_cleanup(&staged_source);
            cargo_store_cleanup(&staged_destination);
            return false;
        }
    }

    chain_log_append_result_t appended =
        cargo_receipt_commit_prepared_transfer(w, &prepared);
    if (appended.status != CHAIN_LOG_APPEND_OK) {
        cargo_store_cleanup(&staged_source);
        cargo_store_cleanup(&staged_destination);
        return false;
    }

    cargo_store_cleanup(source);
    *source = staged_source;
    memset(&staged_source, 0, sizeof(staged_source));
    cargo_store_cleanup(destination);
    *destination = staged_destination;
    memset(&staged_destination, 0, sizeof(staged_destination));
    if (include_trade) {
        station->ledger_count = staged_ledger.ledger_count;
        memcpy(station->ledger, staged_ledger.ledger,
               sizeof(station->ledger));
        if (trade->debit_ship) {
            trade->debit_ship->stat_credits_spent =
                staged_debit_stats.stat_credits_spent;
        }
    }
    if (out_unit) *out_unit = unit;
    if (out_chain) *out_chain = outgoing;
    return true;
}

static bool station_accepts_hauler_commodity(const station_t *st,
                                             commodity_t c) {
    if (!station_is_hauler_logistics_node(st)) return false;
    if (c < COMMODITY_RAW_ORE_COUNT || c >= COMMODITY_COUNT) return false;

    if (st->scaffold && c == COMMODITY_FRAME) return true;
    for (int i = 0; i < st->module_count; i++) {
        const station_module_t *m = &st->modules[i];
        if (module_build_state(m) != MODULE_BUILD_AWAITING_SUPPLY) continue;
        if (module_build_material_lookup(m->type) == c) return true;
    }
    if (station_policy_accepts_contract_bound_cargo(st) &&
        c >= COMMODITY_RAW_ORE_COUNT) {
        return true;
    }
    return station_consumes(st, c);
}

static bool npc_finished_good(commodity_t c) {
    return c >= COMMODITY_RAW_ORE_COUNT && c < COMMODITY_COUNT;
}

static float npc_hull_ratio(const ship_t *ship) {
    if (!ship) return 1.0f;
    float max_hull = ship_max_hull(ship);
    if (max_hull <= 0.0f) return 1.0f;
    float ratio = ship->hull / max_hull;
    return clampf(ratio, 0.0f, 1.0f);
}

static void npc_contract_shadow_player(const npc_ship_t *npc,
                                       const ship_t *ship,
                                       server_player_t *sp,
                                       ship_t *shadow_ship) {
    if (!sp || !shadow_ship) return;
    memset(sp, 0, sizeof(*sp));
    memset(shadow_ship, 0, sizeof(*shadow_ship));
    sp->ship = shadow_ship;
    sp->connected = true;
    sp->session_ready = true;
    sp->id = 0;
    sp->docked = npc && npc->state == NPC_STATE_DOCKED;
    sp->current_station = npc ? npc->home_station : -1;
    sp->nearby_station = sp->current_station;
    sp->server_brain_mode = SERVER_BRAIN_MODE_NEURAL_FLIGHT;
    sp->autopilot_mode = 1;
    if (npc) memcpy(sp->session_token, npc->session_token, sizeof(sp->session_token));
    if (ship) {
        (void)ship_copy(sp->ship, ship);
    } else if (npc) {
        (void)ship_copy(sp->ship, npc->ship);
    } else {
        (void)ship_manifest_bootstrap(sp->ship);
    }
}

static void npc_contract_shadow_cleanup(server_player_t *sp) {
    if (!sp) return;
    ship_cleanup(sp->ship);
}

static float station_finished_fraction_for_hauler(const station_t *st,
                                                  commodity_t c) {
    if (!st || c < COMMODITY_RAW_ORE_COUNT || c >= COMMODITY_COUNT)
        return 0.0f;
    return st->_finished_residue[c];
}

static int station_finished_room_units_for_hauler(const station_t *st,
                                                  commodity_t c, float cap) {
    int stock = station_finished_count(st, c);
    float used = (float)stock + station_finished_fraction_for_hauler(st, c);
    int room = (int)floorf(cap - used + 0.0001f);
    return room > 0 ? room : 0;
}

static int npc_contract_actor_slot(
    const world_t *w,
    const npc_ship_t *npc) {
    if (!w || !npc) return -1;
    for (int slot = 0; slot < MAX_NPC_SHIPS; slot++) {
        if (&w->npc_ships[slot] == npc)
            return slot;
    }
    return -1;
}

static bool npc_contract_stage_claim(
    const world_t *w,
    const npc_ship_t *npc,
    const contract_t *contract,
    contract_t *out_staged_claim) {
    if (!w || !npc || !contract ||
        !out_staged_claim ||
        starter_refit_work_order_matches(contract)) {
        return false;
    }
    int npc_slot = npc_contract_actor_slot(w, npc);
    if (npc_slot < 0) return false;
    *out_staged_claim = *contract;
    return contract_ownership_try_claim_npc(
        out_staged_claim, w, npc_slot);
}

static bool npc_contract_can_claim(
    const world_t *w,
    const npc_ship_t *npc,
    const contract_t *contract) {
    contract_t staged_claim = {0};
    return npc_contract_stage_claim(
        w, npc, contract, &staged_claim);
}

static void forget_known_delivery_contracts(world_t *w, int station_idx,
                                            commodity_t c) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS) return;
    for (int s = 0; s < MAX_STATIONS; s++) {
        knowledge_view_forget_contract(&w->stations[s].knowledge,
                                       (uint8_t)CONTRACT_TRACTOR,
                                       station_idx, c);
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active || !w->npc_ships[n].ship) continue;
        knowledge_view_forget_contract(&w->npc_ships[n].ship->knowledge,
                                       (uint8_t)CONTRACT_TRACTOR,
                                       station_idx, c);
    }
    for (int p = 0; p < MAX_PLAYERS; p++) {
        knowledge_view_forget_contract(&w->players[p].ship->knowledge,
                                       (uint8_t)CONTRACT_TRACTOR,
                                       station_idx, c);
    }
}

static void expire_incompatible_delivery_contracts(world_t *w, int station_idx,
                                                   commodity_t c) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS) return;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        contract_t *ct = &w->contracts[k];
        if (!ct->active) continue;
        if (ct->action != CONTRACT_TRACTOR) continue;
        if (starter_refit_work_order_matches(ct)) continue;
        if (ct->station_index != station_idx) continue;
        if (ct->commodity != c) continue;
        ct->active = false;
    }
    forget_known_delivery_contracts(w, station_idx, c);
}

static contract_t *hauler_delivery_contract(world_t *w,
                                            const npc_ship_t *npc,
                                            int station_idx,
                                            commodity_t c,
                                            const manifest_t *manifest) {
    if (!w || !npc || station_idx < 0 ||
        station_idx >= MAX_STATIONS) return NULL;
    station_t *dest = &w->stations[station_idx];
    if (!station_accepts_hauler_commodity(dest, c)) {
        expire_incompatible_delivery_contracts(w, station_idx, c);
        return NULL;
    }

    contract_t *best = NULL;
    float best_price = 0.0f;
    bool saw_active_contract = false;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        contract_t *ct = &w->contracts[k];
        if (!ct->active) continue;
        if (ct->action != CONTRACT_TRACTOR) continue;
        if (ct->station_index != station_idx) continue;
        if (ct->commodity != c) continue;
        if (ct->quantity_needed <= 0.01f) continue;
        if (!npc_contract_can_claim(w, npc, ct)) continue;
        saw_active_contract = true;
        if (manifest) {
            if (contract_fit_manifest_count(ct, manifest) <= 0) continue;
        } else if (ct->required_grade > (uint8_t)MINING_GRADE_COMMON ||
                   ct->proof_flags != 0) {
            continue;
        }
        float price = contract_price(ct);
        if (price > best_price) {
            best_price = price;
            best = ct;
        }
    }
    if (!saw_active_contract)
        forget_known_delivery_contracts(w, station_idx, c);
    return best;
}

static bool hauler_contract_matches_summary(const contract_t *ct,
                                            const contract_summary_t *cs) {
    if (!ct || !cs) return false;
    if (!ct->active || !cs->active) return false;
    if ((uint8_t)ct->action != cs->action) return false;
    if (ct->station_index != cs->station_index) return false;
    if ((uint8_t)ct->commodity != cs->commodity) return false;
    if (ct->required_grade != cs->required_grade) return false;
    if (ct->proof_flags != cs->proof_flags) return false;
    if (ct->required_prefix_class != cs->required_prefix_class) return false;
    if (ct->required_recipe_id != cs->required_recipe_id) return false;
    if (ct->forbidden_origin_mask != cs->forbidden_origin_mask) return false;
    if (memcmp(ct->target_pub, cs->target_pub, sizeof(ct->target_pub)) != 0)
        return false;
    return memcmp(ct->required_parent, cs->required_parent,
                  sizeof(ct->required_parent)) == 0;
}

static contract_t *hauler_pickup_contract_from_summary(
    world_t *w, const npc_ship_t *npc,
    const contract_summary_t *cs, const manifest_t *manifest) {
    if (!w || !npc || !cs || !manifest || !cs->active) return NULL;
    if (cs->action != (uint8_t)CONTRACT_TRACTOR) return NULL;
    if (cs->station_index >= MAX_STATIONS) return NULL;
    if (cs->commodity < COMMODITY_RAW_ORE_COUNT ||
        cs->commodity >= COMMODITY_COUNT) return NULL;

    contract_t *best = NULL;
    float best_price = 0.0f;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        contract_t *ct = &w->contracts[k];
        if (!hauler_contract_matches_summary(ct, cs)) continue;
        if (ct->quantity_needed <= 0.01f) continue;
        if (contract_fit_manifest_count(ct, manifest) <= 0) continue;
        if (!npc_contract_can_claim(w, npc, ct)) continue;
        float price = contract_price(ct);
        if (price > best_price) {
            best_price = price;
            best = ct;
        }
    }
    return best;
}

static void npc_update_manifest_rarity_tint(npc_ship_t *npc, float dt) {
    if (!npc) return;
    float neutral_r = 0.86f, neutral_g = 0.93f, neutral_b = 1.0f;
    float target_r = neutral_r, target_g = neutral_g, target_b = neutral_b;

    const ship_t *ship = npc->ship;
    float cap = ship_cargo_capacity(ship);
    float total = ship_total_cargo(ship);
    float fill = (cap > 0.0f) ? (total / cap) : 0.0f;
    (void)manifest_rarity_tint(&ship->manifest, fill,
                               neutral_r, neutral_g, neutral_b,
                               &target_r, &target_g, &target_b);

    float blend = clampf(0.3f * dt, 0.0f, 1.0f);
    npc->tint_r = lerpf(npc->tint_r, target_r, blend);
    npc->tint_g = lerpf(npc->tint_g, target_g, blend);
    npc->tint_b = lerpf(npc->tint_b, target_b, blend);
}

static int hauler_load_station_units_for_contract(world_t *w, int npc_slot,
                                                  int source_station,
                                                  station_t *src, ship_t *dst,
                                                  const contract_t *contract,
                                                  int n) {
    if (!w || !src || !dst || !contract || n <= 0) return 0;
    if (contract->commodity < COMMODITY_RAW_ORE_COUNT ||
        contract->commodity >= COMMODITY_COUNT) return 0;
    if (source_station < 0 ||
        source_station >= w->station_count ||
        source_station >= MAX_STATIONS ||
        src != &w->stations[source_station]) return 0;
    if (!src->manifest.units ||
        !cargo_store_receipts_const(&src->cargo_store) ||
        !dst->manifest.units ||
        !cargo_store_receipts_const(&dst->cargo_store)) return 0;
    if (dst->manifest.count >= dst->manifest.cap) return 0;
    if (npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS) return 0;

    npc_ship_t *npc = &w->npc_ships[npc_slot];
    uint8_t npc_pubkey[32];
    npc_custody_pubkey(npc, npc_slot, npc_pubkey);

    int moved = 0;
    while (moved < n) {
        if (dst->manifest.count >= dst->manifest.cap) break;
        int idx = -1;
        for (uint16_t i = 0; i < src->manifest.count; i++) {
            const cargo_unit_t *candidate = &src->manifest.units[i];
            if (!contract_fit_is_ok(
                    contract_fit_cargo_unit(
                        contract, candidate))) continue;
            cargo_receipt_station_evaluation_t evaluated =
                cargo_receipt_evaluate_at_station(
                    w, source_station, candidate,
                    npc_cargo_store_chain_at(
                        &src->cargo_store, i));
            if (!evaluated.accepted) continue;
            idx = (int)i;
            break;
        }
        if (idx < 0) break;
        cargo_unit_t unit = {0};
        if (!npc_transfer_cargo_between_stores(
                w, source_station, src->station_pubkey,
                npc_pubkey, &src->cargo_store, (uint16_t)idx,
                &dst->cargo_store, NULL, &unit, NULL)) {
            break;
        }
        src->manifest_dirty = true;
        moved++;
    }
    return moved;
}

static int hauler_unload_ship_units_for_contract(world_t *w, int npc_slot,
                                                 ship_t *src, int dest_station,
                                                 station_t *dst,
                                                 contract_t *contract,
                                                 int n,
                                                 float *out_payout) {
    if (out_payout) *out_payout = 0.0f;
    if (!w || !src || !dst || !contract || n <= 0) return 0;
    if (contract->commodity < COMMODITY_RAW_ORE_COUNT ||
        contract->commodity >= COMMODITY_COUNT) return 0;
    if (dest_station < 0 ||
        dest_station >= w->station_count ||
        dest_station >= MAX_STATIONS ||
        dst != &w->stations[dest_station]) return 0;
    if (!src->manifest.units ||
        !cargo_store_receipts_const(&src->cargo_store) ||
        !dst->manifest.units ||
        !cargo_store_receipts_const(&dst->cargo_store)) return 0;
    if (npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS) return 0;

    npc_ship_t *npc = &w->npc_ships[npc_slot];
    contract_t staged_claim = {0};
    if (!npc_contract_stage_claim(
            w, npc, contract, &staged_claim)) {
        return 0;
    }
    uint8_t npc_pubkey[32];
    uint8_t ledger_pubkey[32];
    npc_custody_pubkey(npc, npc_slot, npc_pubkey);
    ledger_pubkey_from_token(npc->session_token, ledger_pubkey);
    int64_t ledger_delta = 0;
    if (!npc_trade_delta_from_amount(
            contract_price(contract), false, &ledger_delta)) {
        return 0;
    }
    npc_cargo_trade_t trade = {
        .ledger_delta_signed = ledger_delta,
    };
    memcpy(trade.ledger_pubkey, ledger_pubkey,
           sizeof(trade.ledger_pubkey));

    int moved = 0;
    float payout = 0.0f;
    while (moved < n) {
        if (dst->manifest.count >= dst->manifest.cap) break;
        int idx = -1;
        for (uint16_t i = 0; i < src->manifest.count; i++) {
            const cargo_unit_t *candidate = &src->manifest.units[i];
            if (!contract_fit_is_ok(
                    contract_fit_cargo_unit(
                        contract, candidate))) continue;
            cargo_receipt_station_evaluation_t evaluated =
                cargo_receipt_evaluate_at_station(
                    w, dest_station, candidate,
                    npc_cargo_store_chain_at(
                        &src->cargo_store, i));
            if (!evaluated.accepted) continue;
            idx = (int)i;
            break;
        }
        if (idx < 0) break;
        cargo_unit_t unit = {0};
        if (!npc_transfer_cargo_between_stores(
                w, dest_station, npc_pubkey,
                dst->station_pubkey, &src->cargo_store,
                (uint16_t)idx, &dst->cargo_store,
                &trade, &unit, NULL)) {
            break;
        }
        if (moved == 0) {
            contract_ownership_commit_staged_claim(
                contract, &staged_claim);
        }
        dst->manifest_dirty = true;
        payout += (float)ledger_delta;
        moved++;
    }
    if (out_payout) *out_payout = payout;
    return moved;
}

static bool npc_home_has_smelt_endpoint_for_fragment(const world_t *w,
                                                     const npc_ship_t *npc,
                                                     const asteroid_t *fragment,
                                                     vec2 *drop_point) {
    if (!w || !npc) return false;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS) return false;
    return fragment && sim_smelt_drop_point(&w->stations[npc->home_station],
        npc->home_station, fragment->commodity, fragment, drop_point);
}

/* ================================================================== */
/* NPC ships                                                          */
/* ================================================================== */

/* Controller registry lifecycle. Each entry identifies an actor; live ship
 * and AI components remain owned by that actor rather than mirrored here. */
static character_kind_t character_kind_from_role(npc_role_t role) {
    switch (role) {
    case NPC_ROLE_MINER:  return CHARACTER_KIND_NPC_MINER;
    case NPC_ROLE_HAULER: return CHARACTER_KIND_NPC_HAULER;
    case NPC_ROLE_TOW:    return CHARACTER_KIND_NPC_TOW;
    default:              return CHARACTER_KIND_NONE;
    }
}

static hull_class_t npc_hull_class_for_role(npc_role_t role) {
    return npc_default_hull_class_for_role(role);
}

static hull_class_t npc_resident_hull_class_for_role(npc_role_t role) {
    switch (role) {
    case NPC_ROLE_MINER:  return HULL_CLASS_NPC_MINER;
    case NPC_ROLE_TOW:    return HULL_CLASS_DRONE_TRACTOR;
    case NPC_ROLE_HAULER: return HULL_CLASS_HAULER;
    default:              return npc_hull_class_for_role(role);
    }
}

static bool npc_bound_asset_hull_class(const world_t *w, int npc_slot,
                                       const npc_ship_t *npc,
                                       hull_class_t *out) {
    if (!w || !npc || npc->ship_asset_id == SHIP_ASSET_ID_NONE) return false;
    const ship_asset_t *asset =
        world_ship_asset_by_id_const(w, npc->ship_asset_id);
    if (!asset || asset->destroyed ||
        asset->status != SHIP_ASSET_STATUS_ASSIGNED ||
        asset->operator_kind != SHIP_ASSET_OPERATOR_NPC ||
        asset->operator_slot != npc_slot ||
        (unsigned)asset->hull_class >= HULL_CLASS_COUNT) {
        return false;
    }
    if (out) *out = (hull_class_t)asset->hull_class;
    return true;
}

static bool npc_role_fits_physical_hull(const world_t *w, int npc_slot,
                                        const npc_ship_t *npc,
                                        npc_role_t role) {
    if (!npc) return false;
    hull_class_t physical = npc->ship->hull_class;
    (void)npc_bound_asset_hull_class(w, npc_slot, npc, &physical);
    if ((unsigned)physical >= HULL_CLASS_COUNT) return false;
    return physical == npc_hull_class_for_role(role);
}

static npc_role_t npc_role_for_physical_hull(hull_class_t hull_class,
                                             npc_role_t fallback) {
    switch (hull_class) {
    case HULL_CLASS_HAULER:        return NPC_ROLE_HAULER;
    case HULL_CLASS_DRONE_TRACTOR: return NPC_ROLE_TOW;
    case HULL_CLASS_MINER:
    case HULL_CLASS_NPC_MINER:
    case HULL_CLASS_DRONE_LASER:   return NPC_ROLE_MINER;
    default:                       return fallback;
    }
}

static void npc_enforce_role_hull(world_t *w, int npc_slot, npc_ship_t *npc) {
    if (!npc) return;
    hull_class_t physical = npc_hull_class_for_role(npc->role);
    bool has_bound_asset =
        npc_bound_asset_hull_class(w, npc_slot, npc, &physical);
    if (has_bound_asset && npc_hull_class_for_role(npc->role) != physical)
        npc->role = npc_role_for_physical_hull(physical, npc->role);
    npc->ship->hull_class = physical;
}

static int character_alloc_for_npc(world_t *w, int npc_slot, const npc_ship_t *npc) {
    if (!w || !npc || npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS)
        return -1;
    int i = MAX_PLAYERS + npc_slot;
    character_t *c = &w->characters[i];
    if (c->active) return -1;
    *c = (character_t){
        .active = true,
        .kind = character_kind_from_role(npc->role),
        .actor_slot = npc_slot,
        .ship_ref = npc->ship_ref,
    };
    return i;
}

/* Find the character registration for an NPC slot, or -1. The registry
 * identifies the actor; it does not own or mirror the actor's ship. */
static int character_for_npc_slot(const world_t *w, int npc_slot) {
    if (!w || npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS) return -1;
    int i = MAX_PLAYERS + npc_slot;
    const character_t *c = &w->characters[i];
    if (!c->active || c->actor_slot != npc_slot) return -1;
    if (c->kind != CHARACTER_KIND_NPC_MINER &&
        c->kind != CHARACTER_KIND_NPC_HAULER &&
        c->kind != CHARACTER_KIND_NPC_TOW) return -1;
    return i;
}

static void character_free_for_npc(world_t *w, int npc_slot) {
    int idx = character_for_npc_slot(w, npc_slot);
    if (idx < 0) return;
    memset(&w->characters[idx], 0, sizeof(w->characters[idx]));
}

/* Apply damage to an NPC with optional kill attribution. Damage lands
 * directly on the embedded authoritative ship, so the despawn check
 * observes hull <= 0 without an end-of-tick mirror. If the hit drops hull
 * to <= 0 AND killer_token is non-zero, emits SIM_EVENT_NPC_KILL.
 *
 * Public: external code (rock-throw collision, PvP, etc.) reaches NPC
 * damage through this helper so the unified ship_t.hull stays the
 * single source of truth. Validates inputs — out-of-range or inactive
 * slots are no-ops. */
void apply_npc_ship_damage_attributed(world_t *w, int npc_slot, float dmg,
                                       const uint8_t killer_token[8], uint8_t cause) {
    if (!w) return;
    if (dmg <= 0.0f) return;
    if (npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS) return;
    npc_ship_t *npc = &w->npc_ships[npc_slot];
    if (!npc->active) return;
    ship_t *s = npc->ship;
    float effective_dmg = dmg * npc_route_safety_damage_multiplier(npc);
    if (effective_dmg <= 0.0f) return;
    float prev_hull = s->hull;
    s->hull -= effective_dmg;
    if (s->hull < 0.0f) s->hull = 0.0f;
    npc_emit_route_danger_memory(w, npc, effective_dmg, cause);
    /* Kill-feed: emit only on the lethal blow, only if attributed. */
    if (prev_hull > 0.0f) {
        float new_hull = s->hull;
        if (new_hull <= 0.0f && killer_token) {
            bool nonzero = (killer_token[0] | killer_token[1] | killer_token[2] |
                            killer_token[3] | killer_token[4] | killer_token[5] |
                            killer_token[6] | killer_token[7]) != 0;
            if (nonzero) {
                sim_event_t kill_ev = {
                    .type = SIM_EVENT_NPC_KILL,
                    .player_id = -1,
                    /*
                     * NPC token-derived principals are not public identity.
                     * Keep the victim explicitly unattributed until NPCs
                     * receive a persisted, non-secret birth identifier.
                     */
                    .subject_actor = {
                        .kind = PUBLIC_ACTOR_ID_UNATTRIBUTED,
                    },
                    .source_actor = {
                        .kind = PUBLIC_ACTOR_ID_UNATTRIBUTED,
                    },
                    .npc_kill = {
                        .cause = cause,
                        .npc_role = (uint8_t)npc->role,
                    },
                };
                public_actor_id_t killer_actor =
                    public_actor_id_none();
                int killer_slot = -1;
                if (public_actor_id_from_verified_player_token(
                        w, killer_token, &killer_actor,
                        &killer_slot)) {
                    kill_ev.source_actor = killer_actor;
                    /* Presentation hint only; never used as identity. */
                    kill_ev.player_id = killer_slot;
                }
                memcpy(kill_ev.npc_kill.killer_token, killer_token, 8);
                emit_event(w, kill_ev);
            }
        }
    }
}

/* Unattributed damage — environmental hits that don't credit a kill. */
void apply_npc_ship_damage(world_t *w, int npc_slot, float dmg) {
    apply_npc_ship_damage_attributed(w, npc_slot, dmg, NULL, DEATH_CAUSE_ASTEROID);
}

/* Refresh registry metadata after a role transition. Runtime AI and ship
 * state stay exclusively on npc_ship_t and its embedded ship_t. */
static void refresh_npc_character_registration(world_t *w, int npc_slot) {
    int idx = character_for_npc_slot(w, npc_slot);
    if (idx < 0) return;
    const npc_ship_t *npc = &w->npc_ships[npc_slot];
    character_t *c = &w->characters[idx];
    c->kind = character_kind_from_role(npc->role);
    c->actor_slot = npc_slot;
    c->ship_ref = npc->ship_ref;
}

/* Target NPC roster per station. Starter station targets must match the
 * world_reset seed (see game_sim.c: spawn_npc calls). Active outposts get
 * a small local roster only when their modules expose useful work, so
 * frontier expansion can become self-supporting without inflating the
 * physical NPC pool beyond MAX_NPC_SHIPS. */
static bool station_has_raw_ore_work(const station_t *st) {
    if (!st || !station_is_active(st) || !station_has_module(st, MODULE_FURNACE))
        return false;
    for (int c = 0; c < COMMODITY_RAW_ORE_COUNT; c++) {
        if (station_raw_ore_need_score(st, (commodity_t)c) > 0.0f)
            return true;
    }
    return false;
}

static bool station_has_finished_delivery_work(const world_t *w, int station_idx) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS) return false;
    const station_t *src = &w->stations[station_idx];
    if (!station_is_active(src) || !station_has_module(src, MODULE_DOCK))
        return false;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        const contract_t *ct = &w->contracts[k];
        if (!ct->active || ct->action != CONTRACT_TRACTOR) continue;
        if (starter_refit_work_order_matches(ct)) continue;
        if (ct->station_index == station_idx) continue;
        if (!npc_finished_good(ct->commodity)) continue;
        if (ct->quantity_needed <= 0.01f) continue;
        int stock = contract_fit_manifest_count(ct, &src->manifest);
        if (stock > hauler_reserve_units()) return true;
    }
    return false;
}

static bool frontier_outpost_within_physical_logistics_budget(const world_t *w,
                                                              int station_idx) {
    if (!w) return false;
    if (station_idx < SIGNAL_FIRST_OUTPOST_INDEX || station_idx >= MAX_STATIONS)
        return true;
    int budget = frontier_virtual_logistics_budget(w->frontier_virtual_pilots);
    if (budget <= 0) return false;

    int ordinal = 0;
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        const station_t *candidate = &w->stations[s];
        if (!station_is_active(candidate) ||
            !station_has_module(candidate, MODULE_DOCK)) {
            continue;
        }
        if (s == station_idx) return ordinal < budget;
        ordinal++;
    }
    return false;
}

static void station_target_npc_counts(const world_t *w, int station_idx,
                                      const station_t *st,
                                      int *miners, int *haulers, int *tows) {
    *miners = 0;
    *haulers = 0;
    *tows = 0;
    if (!st || !station_is_active(st)) return;
    switch (station_idx) {
    case 0:
    case 2:
        if (station_has_raw_ore_work(st) && station_has_module(st, MODULE_DOCK))
            *miners = 1;
        *tows = 1;
        break;
    case 1:
        *tows = 1;
        break;
    default:
        if (station_has_module(st, MODULE_DOCK) &&
            frontier_outpost_within_physical_logistics_budget(w, station_idx)) {
            *miners = 1;
            *tows = 1;
        }
        break;
    }
    bool starter_station = station_idx >= 0 && station_idx < SIGNAL_ROOT_STATION_COUNT;
    bool physical_outpost_allowed =
        station_idx >= SIGNAL_FIRST_OUTPOST_INDEX &&
        frontier_outpost_within_physical_logistics_budget(w, station_idx);
    if ((starter_station || physical_outpost_allowed) &&
        station_has_raw_ore_work(st) && station_has_module(st, MODULE_DOCK))
        *miners = (*miners > 0) ? *miners : 1;
    if (station_has_finished_delivery_work(w, station_idx))
        *haulers = (*haulers > 0) ? *haulers : 1;
}

/* Walk the active NPC pool and count active members per home station,
 * per role. Used by replenish_npc_roster to pick the most-understaffed
 * (station, role) pair. */
static void count_npc_roster(const world_t *w,
                             int miners[MAX_STATIONS],
                             int haulers[MAX_STATIONS],
                             int tows[MAX_STATIONS]) {
    for (int s = 0; s < MAX_STATIONS; s++) {
        miners[s] = 0;
        haulers[s] = 0;
        tows[s] = 0;
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        const npc_ship_t *npc = &w->npc_ships[n];
        if (!npc->active) continue;
        if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS) continue;
        if (npc->role == NPC_ROLE_MINER)
            miners[npc->home_station]++;
        else if (npc->role == NPC_ROLE_HAULER)
            haulers[npc->home_station]++;
        else if (npc->role == NPC_ROLE_TOW)
            tows[npc->home_station]++;
    }
}

/* Spawn at most ONE NPC to fill the largest gap between actual and
 * target roster. Drip-feed (caller gates with npc_respawn_timer) so a
 * full wipe recovers gradually. Sovereign station can run negative; pool
 * is informational, so spawning is no longer gated on solvency.
 * Returns true if a spawn fired. */
static bool replenish_npc_roster(world_t *w) {
    int miners[MAX_STATIONS], haulers[MAX_STATIONS], tows[MAX_STATIONS];
    count_npc_roster(w, miners, haulers, tows);

    /* Find the largest shortfall across all (station, role) pairs.
     * Tie-broken by station index (lower wins). */
    int best_station = -1;
    npc_role_t best_role = NPC_ROLE_MINER;
    int best_shortfall = 0;
    for (int s = 0; s < MAX_STATIONS; s++) {
        int target_m = 0, target_h = 0, target_t = 0;
        station_target_npc_counts(w, s, &w->stations[s], &target_m, &target_h, &target_t);
        /* Sovereign station can run negative; pool is informational. */
        int short_m = target_m - miners[s];
        int short_h = target_h - haulers[s];
        int short_t = target_t - tows[s];
        if (short_m > best_shortfall) {
            best_shortfall = short_m; best_station = s; best_role = NPC_ROLE_MINER;
        }
        if (short_h > best_shortfall) {
            best_shortfall = short_h; best_station = s; best_role = NPC_ROLE_HAULER;
        }
        if (short_t > best_shortfall) {
            best_shortfall = short_t; best_station = s; best_role = NPC_ROLE_TOW;
        }
    }
    if (best_station < 0) return false;
    int slot = ship_asset_claim_for_npc(w, best_station, best_role);
    return slot >= 0;
}

static void npc_normalize_brain_mode(npc_ship_t *npc) {
    if (!npc) return;
    if (npc->role == NPC_ROLE_MINER ||
        npc->role == NPC_ROLE_HAULER ||
        npc->role == NPC_ROLE_TOW) {
        if (signal_connectome_enabled()) {
            /* Fly connectome owns flight control when configured; the
             * mining/hauling state machines keep running underneath. */
            npc->brain_mode = SERVER_BRAIN_MODE_CONNECTOME;
        } else if (npc->brain_mode == SERVER_BRAIN_MODE_NONE ||
            npc->brain_mode == SERVER_BRAIN_MODE_HEURISTIC_LOGISTICS) {
            npc->brain_mode = SERVER_BRAIN_MODE_NEURAL_FLIGHT;
        }
    } else if (npc->brain_mode != SERVER_BRAIN_MODE_HOLOGRAPHIC) {
        npc->brain_mode = SERVER_BRAIN_MODE_NONE;
    }
}

void rebuild_characters_from_npcs(world_t *w) {
    for (int n = 0; n < MAX_NPC_SHIPS; n++)
        memset(&w->characters[MAX_PLAYERS + n], 0,
               sizeof(w->characters[MAX_PLAYERS + n]));
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        npc_ship_t *npc = &w->npc_ships[n];
        if (!npc->active) continue;
        /* v32 -> v33 migration: regenerate session_token for any
         * active NPC loaded without one. Same byte layout as
         * spawn_npc so the token shape is consistent. */
        bool has_token = (npc->session_token[0] | npc->session_token[1] |
                          npc->session_token[2] | npc->session_token[3] |
                          npc->session_token[4] | npc->session_token[5] |
                          npc->session_token[6] | npc->session_token[7]) != 0;
        if (!has_token) {
            if (w->next_npc_token == 0) w->next_npc_token = 1;
            uint16_t tok = w->next_npc_token++;
            npc->session_token[0] = 'N';
            npc->session_token[1] = 'P';
            npc->session_token[2] = 'C';
            npc->session_token[3] = (uint8_t)npc->home_station;
            npc->session_token[4] = (uint8_t)npc->role;
            npc->session_token[5] = (uint8_t)n;
            npc->session_token[6] = (uint8_t)(tok & 0xFF);
            npc->session_token[7] = (uint8_t)((tok >> 8) & 0xFF);
        }
        npc_normalize_brain_mode(npc);
        npc_enforce_role_hull(w, n, npc);
        (void)character_alloc_for_npc(w, n, npc);
    }
}

static int npc_alloc_free_slot(const world_t *w) {
    if (!w) return -1;
    int slot = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (!w->npc_ships[i].active) { slot = i; break; }
    }
    return slot;
}

static ship_asset_t *ship_asset_find_stored_npc_hull(world_t *w,
                                                     int station_idx,
                                                     hull_class_t hull_class) {
    if (!w) return NULL;
    actor_principal_t station_owner = actor_principal_none();
    if (!actor_principal_from_station(w, station_idx, &station_owner))
        return NULL;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_asset_t *candidate = &w->ship_assets[i];
        if (!candidate->active || candidate->destroyed) continue;
        if (candidate->status != SHIP_ASSET_STATUS_STORED) continue;
        if (!actor_principal_equal(
                &candidate->owner_principal, &station_owner)) {
            continue;
        }
        if (candidate->loaner) continue;
        if (candidate->custody_station != station_idx) continue;
        if (candidate->hull_class != hull_class) continue;
        return candidate;
    }
    return NULL;
}

static int npc_claim_selected_asset(world_t *w, int station_idx,
                                     npc_role_t role, ship_asset_t *asset,
                                     const uint8_t *reuse_token) {
    station_t *st = &w->stations[station_idx];
    hull_class_t hc = npc_resident_hull_class_for_role(role);
    int slot = npc_alloc_free_slot(w);
    if (slot < 0) return -1;
    npc_ship_t *npc = &w->npc_ships[slot];
    const ship_t *stored_ship = &asset->stored_ship;
    world_npc_ship_slot_release(w, slot);
    memset(npc, 0, sizeof(*npc));
    if (!world_npc_ship_slot_activate(w, slot)) return -1;
    /* Clear stale path from previous occupant of this slot. */
    *nav_npc_path(slot) = (nav_path_t){0};
    npc->active = true;
    npc->role = role;
    if (!ship_copy(npc->ship, stored_ship)) {
        memset(npc->ship, 0, sizeof(*npc->ship));
        (void)ship_manifest_bootstrap(npc->ship);
        npc->ship->hull_class = hc;
        npc->ship->hull = hull_max_for_class(hc);
    }
    if (npc->ship->hull_class != hc)
        npc->ship->hull_class = hc;
    npc->state = NPC_STATE_DOCKED;
    float lane = (float)(slot % 3 - 1);
    float radius = hull_def_for_class(hc)->ship_radius;
    npc->ship->pos = v2_add(st->pos, v2(30.0f * lane, -(st->radius + radius + 50.0f)));
    npc->ship->angle = PI_F * 0.5f;
    if (station_has_yard_berths(st) || station_has_refinery_cluster(st)) {
        vec2 dock = station_has_refinery_cluster(st)
            ? v2_add(st->pos, v2_scale(v2_from_angle(module_angle_ring(st, 1, 0)), st->dock_radius))
            : station_approach_target(st, npc->ship->pos);
        vec2 outward = v2_norm(v2_sub(dock, st->pos));
        if (v2_len_sq(outward) > 0.0f) {
            vec2 side = v2(-outward.y, outward.x);
            npc->ship->pos = v2_add(dock, v2_scale(side, lane * 55.0f));
            npc->ship->angle = fixp_atan2f(outward.y, outward.x);
        }
    }
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->target_asteroid = -1;
    npc_clear_towed_fragment(npc);
    npc->ship->towed_scaffold = -1;
    memset(npc->ship->towed_pods, -1, sizeof(npc->ship->towed_pods));
    npc->home_station = station_idx;
    npc->dest_station = station_idx;
    npc->pickup_station = -1;
    npc->pickup_commodity = COMMODITY_COUNT;
    npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
    npc->hnn_market_station = 0xffu;
    npc->hnn_market_decay_tick = 0;
    npc->hnn_experience_station = 0xffu;
    npc->hnn_experience_uploaded_station = 0xffu;
    npc->hnn_experience_uploaded_source_station = 0xffu;
    npc->state_timer = (role == NPC_ROLE_MINER || role == NPC_ROLE_TOW)
        ? NPC_DOCK_TIME : HAULER_DOCK_TIME;
    if (npc->ship->hull <= 0.0f) npc->ship->hull = npc_max_hull(npc);
    npc->brain_mode = (role == NPC_ROLE_MINER ||
                       role == NPC_ROLE_HAULER ||
                       role == NPC_ROLE_TOW)
        ? (signal_connectome_enabled()
               ? SERVER_BRAIN_MODE_CONNECTOME
               : SERVER_BRAIN_MODE_NEURAL_FLIGHT)
        : SERVER_BRAIN_MODE_NONE;
    npc->tint_r = 1.0f; npc->tint_g = 1.0f; npc->tint_b = 1.0f;
    npc->ship_asset_id = asset->asset_id;
    /* Per-NPC economic identity. Bytes:
     *   [0..2] 'NPC' magic (distinguishes from player session_tokens
     *          which are 8 random bytes from the session handshake)
     *   [3]    station_idx
     *   [4]    role
     *   [5]    slot
     *   [6..7] world counter (little-endian) — increments each spawn
     *          so respawns of the same role at the same slot get a
     *          fresh ledger identity. The dead token's ledger entry
     *          stays attributed until the 16-slot LRU evicts it. */
    if (reuse_token) {
        /* Rebuild of a sponsored worker: keep the exact ledger identity so
         * the rebuild debt charged on death is repaid by its own future
         * earnings -- the same loop players get from emergency_recover_ship. */
        memcpy(npc->session_token, reuse_token, 8);
    } else {
        if (w->next_npc_token == 0) w->next_npc_token = 1;
        uint16_t tok = w->next_npc_token++;
        npc->session_token[0] = 'N';
        npc->session_token[1] = 'P';
        npc->session_token[2] = 'C';
        npc->session_token[3] = (uint8_t)station_idx;
        npc->session_token[4] = (uint8_t)role;
        npc->session_token[5] = (uint8_t)slot;
        npc->session_token[6] = (uint8_t)(tok & 0xFF);
        npc->session_token[7] = (uint8_t)((tok >> 8) & 0xFF);
    }
    /* No starter balance — fresh NPCs run on credit and pay it back
     * as they complete deliveries. ledger_force_debit at the dock
     * lets the balance go negative; the chain self-balances over
     * time as the hauler ferries goods. */
    /* Register the NPC actor before the hull asset is marked assigned.
     * Registration and asset claim are one lifecycle transition. */
    if (character_alloc_for_npc(w, slot, npc) < 0) {
        world_npc_ship_slot_release(w, slot);
        memset(npc, 0, sizeof(*npc));
        *nav_npc_path(slot) = (nav_path_t){0};
        return -1;
    }
    asset->status = SHIP_ASSET_STATUS_ASSIGNED;
    asset->operator_kind = SHIP_ASSET_OPERATOR_NPC;
    asset->operator_slot = (int16_t)slot;
    asset->live_ship_ref = npc->ship_ref;
    asset->ship = npc->ship;
    asset->custody_station = (int16_t)station_idx;
    ship_cleanup(&asset->stored_ship);
    memset(&asset->stored_ship, 0, sizeof(asset->stored_ship));
    (void)world_ship_asset_sync_from_npc(w, slot);
    world_refresh_station_hull_inventories(w);
    emit_event(w, (sim_event_t){
        .type = SIM_EVENT_NPC_SPAWNED,
        .npc_spawned = { .slot = slot, .role = role, .home_station = station_idx },
    });
    SIM_LOG("[sim] spawned %s at station %d (slot %d)\n",
            role == NPC_ROLE_MINER ? "miner" :
            role == NPC_ROLE_HAULER ? "hauler" : "npc",
            station_idx, slot);
    return slot;
}

int ship_asset_claim_for_npc(world_t *w, int station_idx, npc_role_t role) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS) return -1;
    station_t *st = &w->stations[station_idx];
    if (!station_exists(st)) return -1;
    hull_class_t hc = npc_resident_hull_class_for_role(role);
    ship_asset_t *asset = ship_asset_find_stored_npc_hull(w, station_idx, hc);
    if (!asset) {
        (void)shipyard_queue_station_hull_request(w, station_idx, hc);
        return -1;
    }

    return npc_claim_selected_asset(w, station_idx, role, asset, NULL);
}

static bool npc_has_paid_assignment(const world_t *w, const ship_asset_t *asset, int station) {
    if (asset->provenance != SHIP_ASSET_PROVENANCE_FLY_PURCHASE ||
        asset->owner_principal.kind != ACTOR_PRINCIPAL_PLAYER ||
        w->fly_purchase_count > MAX_FLY_PURCHASES) return false;
    for (uint32_t i = 0; i < w->fly_purchase_count; i++) {
        const fly_purchase_t *p = &w->fly_purchases[i];
        if (p->asset_id != asset->asset_id || p->station != station ||
            memcmp(p->wallet, asset->owner_principal.id, sizeof(p->wallet))) continue;
        for (size_t k = 0; k < sizeof(p->burn_signature); k++)
            if (p->burn_signature[k]) return true;
    }
    return false;
}

int ship_asset_launch_fly_worker(world_t *w, ship_asset_t *asset, int station) {
    if (!w || !asset || !asset->active || asset->destroyed ||
        asset->status != SHIP_ASSET_STATUS_STORED || station < 0 || station > 2 ||
        !npc_has_paid_assignment(w, asset, station)) return -1;
    npc_role_t role = station == 1 ? NPC_ROLE_TOW : NPC_ROLE_MINER;
    /* A rebuild keeps the worker's persisted ledger token so the rebuild debt
     * is repaid by the same account its work credits. */
    bool reuse = asset->worker_token[0] != 0;
    int slot = npc_claim_selected_asset(w, station, role, asset,
                                        reuse ? asset->worker_token : NULL);
    if (slot >= 0)
        memcpy(asset->worker_token, w->npc_ships[slot].session_token, 8);
    return slot;
}

/* Test/bootstrap shim. Production roster replenishment claims existing
 * assets; this helper mints a legacy asset first so older harness code
 * and explicit worker-trace fixtures still create an observable NPC. */
int spawn_npc(world_t *w, int station_idx, npc_role_t role) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS ||
        !station_exists(&w->stations[station_idx]) ||
        npc_alloc_free_slot(w) < 0) {
        return -1;
    }
    hull_class_t hc = npc_resident_hull_class_for_role(role);
    if (!ship_asset_find_stored_npc_hull(w, station_idx, hc)) {
        actor_principal_t station_owner = actor_principal_none();
        if (!actor_principal_from_station(w, station_idx, &station_owner))
            return -1;
        ship_asset_t *asset = world_ship_asset_mint(
            w, hc, &station_owner, station_idx,
            SHIP_ASSET_PROVENANCE_LEGACY, false, -1);
        if (!asset) return -1;
    }
    return ship_asset_claim_for_npc(w, station_idx, role);
}

static bool npc_target_valid(const world_t *w, const npc_ship_t *npc) {
    if (npc->target_asteroid < 0 || npc->target_asteroid >= MAX_ASTEROIDS) return false;
    const asteroid_t *a = &w->asteroids[npc->target_asteroid];
    return mining_level_can_fracture_asteroid(npc->ship->mining_level, a);
}

/* Build once per decision. Earlier pilots can change assignments during
 * this same tick, so never carry this snapshot across pilots. */
static void miner_reserved_targets(const world_t *w, int self, bool reserved[MAX_ASTEROIDS]) {
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        const npc_ship_t *other = &w->npc_ships[i];
        if (i == self || !other->active || other->role != NPC_ROLE_MINER) continue;
        int idx = other->target_asteroid;
        if (idx >= 0 && idx < MAX_ASTEROIDS) reserved[idx] = true;
    }
}

/* Look for a free-floating S-tier fragment within `range_sq` of the
 * NPC. Target-side tractor binding is the one ownership check.
 *
 * Used so miner NPCs prefer cleaning up loose fragments over fracturing
 * fresh rock. Returns asteroid index, or -1. */
static int npc_find_loose_fragment(const world_t *w, const npc_ship_t *self, float range_sq) {
    int best = -1;
    float tractor_r = ship_tractor_range(self->ship);
    if (tractor_r <= 0.0f) return -1;
    float tractor_sq = tractor_r * tractor_r;
    if (range_sq <= 0.0f || range_sq > tractor_sq) range_sq = tractor_sq;
    float best_d = range_sq;
    const station_t *home = (self->home_station >= 0 && self->home_station < MAX_STATIONS)
                          ? &w->stations[self->home_station]
                          : NULL;
    if (!home) return -1;
    for (int fi = 0; fi < MAX_ASTEROIDS; fi++) {
        const asteroid_t *f = &w->asteroids[fi];
        if (!f->active || f->tier != ASTEROID_TIER_S) continue;
        if (f->smelt_progress > 0.0f || asteroid_has_tractor(f)) continue;
        float d2 = v2_dist_sq(self->ship->pos, f->pos);
        if (!(d2 < best_d)) continue;
        if (!npc_home_has_smelt_endpoint_for_fragment(w, self, f, NULL)) continue;
        if (station_raw_ore_need_score(home, f->commodity) <= 0.0f) continue;
        best_d = d2;
        best = fi;
    }
    return best;
}

/* Wrapper: claim a loose fragment for this NPC and stamp the
 * smelt-payout token. Called at every place the miner is about to
 * decide on a fracture target — picking up an existing fragment is
 * always preferable to fracturing more rock. Returns true iff a
 * fragment was claimed and the caller should transition to
 * NPC_STATE_RETURN_TO_STATION. */
/* NPC tow tokens start with the literal "NPC" prefix (see spawn_npc).
 * A player's session_token is 8 random bytes — collision probability
 * with the "NPC\0" prefix is ~1/16M and the worst case is one fragment
 * smelt going to the wrong ledger; cheaper than a side-table. Used by
 * the NPC tow paths to AVOID overwriting a player's stamp on a
 * fragment they already towed (first-player-tower wins). */
static bool token_is_npc(const uint8_t token[8]) {
    return token && token[0] == 'N' && token[1] == 'P' && token[2] == 'C';
}

static void npc_detach_fragment(world_t *w, int npc_slot, npc_ship_t *npc) {
    if (!npc) return;
    int fragment = npc_towed_fragment_index(npc);
    if (w && fragment >= 0 && fragment < MAX_ASTEROIDS &&
        asteroid_tractor_npc(&w->asteroids[fragment]) == npc_slot) {
        world_asteroid_clear_tractor(w, fragment);
    }
}

static bool npc_attach_fragment(world_t *w, int npc_slot, npc_ship_t *npc,
                                int fragment) {
    if (!w || !npc || npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS ||
        fragment < 0 || fragment >= MAX_ASTEROIDS ||
        !w->asteroids[fragment].active ||
        w->asteroids[fragment].smelt_progress > 0.0f ||
        asteroid_has_tractor(&w->asteroids[fragment])) {
        return false;
    }
    npc_detach_fragment(w, npc_slot, npc);
    return world_asteroid_set_npc_tractor(w, fragment, npc_slot);
}

static bool npc_try_claim_loose_fragment(world_t *w, int npc_slot,
                                         npc_ship_t *npc, float range_sq) {
    int frag = npc_find_loose_fragment(w, npc, range_sq);
    if (frag < 0) return false;
    if (!npc_attach_fragment(w, npc_slot, npc, frag)) return false;
    asteroid_t *f = &w->asteroids[frag];
    /* Only stamp when the slot is empty or carries another NPC's
     * token — never overwrite a player tow stamp. */
    bool stamped = false;
    for (int b = 0; b < 8 && !stamped; b++) if (f->last_towed_token[b]) stamped = true;
    if (!stamped || token_is_npc(f->last_towed_token)) {
        memcpy(f->last_towed_token, npc->session_token, sizeof(f->last_towed_token));
    }
    return true;
}

/* True if every ore the miner can deliver is currently pointless:
 * either the raw hopper is above target, the refined output has no
 * room, or the downstream module product is stocked. This keeps miners
 * from adding fresh fragments to a saturated local chain while still
 * letting multi-ore stations work on a starved ore even when another
 * hopper/product is healthy. */
static bool npc_home_has_no_ore_need(const world_t *w, const npc_ship_t *npc) {
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS) return false;
    const station_t *home = &w->stations[npc->home_station];
    for (int c = 0; c < COMMODITY_RAW_ORE_COUNT; c++) {
        if (!sim_smelt_drop_point(home, npc->home_station, (commodity_t)c, NULL, NULL)) continue;
        if (station_raw_ore_need_score(home, (commodity_t)c) > 0.0f)
            return false;
    }
    return true;
}

static int npc_find_mineable_asteroid(const world_t *w, const npc_ship_t *npc) {
    bool reserved[MAX_ASTEROIDS] = {false};
    miner_reserved_targets(w, (int)(npc - w->npc_ships), reserved);
    /* Priority: DESTROY contract targets first — but only if reasonably
     * nearby. Without the distance cap, a Helios miner would pick up a
     * FRACTURE distress posted near Prospect and drift halfway across
     * the map "lasering" a rock it can't reach. 2500u is roughly the
     * radius at which a miner would notice trouble in its own sector. */
    const float MAX_DISTRESS_DIST_SQ = 2500.0f * 2500.0f;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        const contract_t *contract = &w->contracts[k];
        if (!contract->active ||
            contract->action != CONTRACT_FRACTURE) continue;
        int idx = contract->target_index;
        if (idx < 0 || idx >= MAX_ASTEROIDS || reserved[idx] ||
            !w->asteroids[idx].active ||
            !contract_asteroid_target_matches(contract, &w->asteroids[idx])) continue;
        if (!npc_contract_can_claim(w, npc, contract)) {
            reserved[idx] = true;
            continue;
        }
        if (!mining_level_can_fracture_asteroid(npc->ship->mining_level, &w->asteroids[idx])) continue;
        if (v2_dist_sq(npc->ship->pos, w->asteroids[idx].pos) > MAX_DISTRESS_DIST_SQ) continue;
        return idx;
    }

    /* Local sightings win. An idle worker can also take a contact
     * reported by its home relay when the nearby belt is depleted. */
    const station_t *home = (npc->home_station >= 0 && npc->home_station < MAX_STATIONS)
                          ? &w->stations[npc->home_station]
                          : NULL;
    if (!home) return -1;
    float sight = scent_sight_radius(w, npc->ship);
    float sight_sq = sight * sight;
    float range_sq = home->signal_range * home->signal_range;
    bool linked = npc->state == NPC_STATE_IDLE && npc->role == NPC_ROLE_MINER &&
        station_provides_signal(home) && station_has_module(home, MODULE_SIGNAL_RELAY) &&
        v2_dist_sq(npc->ship->pos, home->pos) <= range_sq &&
        signal_npc_confidence(signal_strength_at(w, npc->ship->pos)) >= 0.1f;
    int contact = -1;
    float contact_d = 1e18f;
    int best = -1;
    float best_need = 0.0f;
    float best_d = 1e18f;
    float demand[COMMODITY_RAW_ORE_COUNT] = {0};
    bool evaluated[COMMODITY_RAW_ORE_COUNT] = {false};
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        const asteroid_t *a = &w->asteroids[i];
        if (reserved[i] || !mining_level_can_fracture_asteroid(npc->ship->mining_level, a)) continue;
        float d = v2_dist_sq(npc->ship->pos, a->pos);
        if (d > sight_sq && (!linked || best >= 0 || d >= contact_d ||
                             v2_dist_sq(home->pos, a->pos) > range_sq)) continue;
        if (signal_npc_confidence(signal_strength_at(w, a->pos)) < 0.1f) continue;
        unsigned ore = (unsigned)a->commodity;
        if (ore >= COMMODITY_RAW_ORE_COUNT) continue;
        if (!evaluated[ore]) {
            evaluated[ore] = true;
            if (sim_smelt_drop_point(home, npc->home_station, a->commodity, NULL, NULL))
                demand[ore] = station_raw_ore_need_score(home, a->commodity);
        }
        float need = demand[ore];
        if (need <= 0.0f) continue;
        if (d > sight_sq) {
            contact = i;
            contact_d = d;
            continue;
        }
        if (need > best_need + 0.05f ||
            (fabsf(need - best_need) <= 0.05f && d < best_d)) {
            best_need = need;
            best_d = d;
            best = i;
        }
    }
    return best >= 0 ? best : contact;
}

/* Where should a miner with nothing in sight go? Up the ore-scent
 * gradient. This is deliberately a heading and not a destination: the
 * field resolves patches, not rocks, so smell can only say "richer that
 * way" and hand over to sight on arrival.
 *
 * Returns false when the field is flat, which is the fly's cue to cast
 * rather than commit -- the caller keeps its existing wander. */
static bool npc_scent_seek_heading(const world_t *w, const npc_ship_t *npc,
                            vec2 *out_target) {
    if (!w || !npc || !npc->ship || !out_target) return false;
    /* A fly out of signal cannot smell either; it is not a radio, but the
     * field is only maintained where the sim is paying attention. */
    if (signal_npc_confidence(signal_strength_at(w, npc->ship->pos)) < 0.05f)
        return false;
    vec2 dir; float here = 0.0f;
    if (!scent_gradient(w, npc->ship->pos, SIGNAL_FIELD_KIND_ORE_SCENT,
                        &dir, &here))
        return false;
    /* Step about one cell up-gradient. Short enough that the fly re-smells
     * often and follows a curving plume instead of committing to a line. */
    *out_target = v2(npc->ship->pos.x + dir.x * SIGNAL_FIELD_CELL_SIZE,
                     npc->ship->pos.y + dir.y * SIGNAL_FIELD_CELL_SIZE);
    return true;
}

static bool npc_claim_fracture_contracts_for_target(
    world_t *w,
    const npc_ship_t *npc,
    int asteroid_index) {
    if (!w || !npc || asteroid_index < 0 ||
        asteroid_index >= MAX_ASTEROIDS ||
        !w->asteroids[asteroid_index].active) {
        return false;
    }
    int indices[MAX_CONTRACTS];
    contract_t staged_claims[MAX_CONTRACTS];
    int count = 0;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        contract_t *contract = &w->contracts[k];
        if (!contract->active ||
            contract->action != CONTRACT_FRACTURE) {
            continue;
        }
        if (contract->target_index != asteroid_index &&
            (!contract_target_pub_is_set(contract) ||
             !contract_asteroid_target_matches(
                 contract, &w->asteroids[asteroid_index]))) {
            continue;
        }
        if (!npc_contract_stage_claim(
                w, npc, contract, &staged_claims[count])) {
            return false;
        }
        indices[count++] = k;
    }
    for (int i = 0; i < count; i++) {
        contract_ownership_commit_staged_claim(
            &w->contracts[indices[i]], &staged_claims[i]);
    }
    return true;
}

static float npc_finished_cargo_total(const npc_ship_t *npc) {
    float total = 0.0f;
    if (!npc) return 0.0f;
    const ship_t *ship = npc->ship;
    for (int c = COMMODITY_RAW_ORE_COUNT; c < COMMODITY_COUNT; c++)
        total += (float)ship_finished_count(ship, (commodity_t)c);
    return total;
}

static commodity_t npc_primary_finished_cargo(const npc_ship_t *npc) {
    int best_count = 0;
    commodity_t best = COMMODITY_COUNT;
    if (!npc) return COMMODITY_COUNT;
    const ship_t *ship = npc->ship;
    for (int c = COMMODITY_RAW_ORE_COUNT; c < COMMODITY_COUNT; c++) {
        int count = ship_finished_count(ship, (commodity_t)c);
        if (count > best_count) {
            best_count = count;
            best = (commodity_t)c;
        }
    }
    return best;
}

static uint8_t gossip_byte_from_float(float v) {
    if (v <= 0.0f) return 0;
    if (v >= 255.0f) return 255;
    return (uint8_t)(v + 0.5f);
}

static uint16_t gossip_u16_from_float(float v) {
    if (v <= 0.0f) return 0;
    if (v >= 65535.0f) return 65535;
    return (uint16_t)(v + 0.5f);
}

static uint64_t route_memory_nonce(uint8_t kind,
                                   int source_station,
                                   int dest_station,
                                   commodity_t commodity,
                                   uint8_t cause) {
    return (uint64_t)kind
         | ((uint64_t)(uint8_t)source_station << 8)
         | ((uint64_t)(uint8_t)dest_station << 16)
         | ((uint64_t)(uint8_t)commodity << 24)
         | ((uint64_t)cause << 32);
}

static void npc_insert_market_memory(npc_ship_t *npc,
                                     station_t *station,
                                     const market_memory_t *memory) {
    if (!memory || !memory->active) return;
    knowledge_item_t item;
    if (!knowledge_item_from_market_memory(memory, &item)) return;
    if (npc) {
        knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
        knowledge_view_insert(&npc->ship->knowledge, &item);
    }
    if (station) {
        knowledge_view_configure(&station->knowledge, STATION_KNOWN_ITEM_CAP);
        knowledge_view_insert(&station->knowledge, &item);
    }
}

static void npc_reinforce_route_reputation(npc_ship_t *npc,
                                           station_t *station,
                                           const market_memory_t *memory) {
    if (!memory || !memory->active) return;
    if (npc) {
        knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
        knowledge_view_reinforce_route_reputation(&npc->ship->knowledge, memory);
    }
    if (station) {
        knowledge_view_configure(&station->knowledge, STATION_KNOWN_ITEM_CAP);
        knowledge_view_reinforce_route_reputation(&station->knowledge, memory);
    }
}

static void npc_reinforce_station_trust(npc_ship_t *npc,
                                        station_t *station,
                                        const market_memory_t *memory) {
    if (!memory || !memory->active) return;
    if (npc) {
        knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
        knowledge_view_reinforce_station_trust(&npc->ship->knowledge, memory);
    }
    if (station) {
        knowledge_view_configure(&station->knowledge, STATION_KNOWN_ITEM_CAP);
        knowledge_view_reinforce_station_trust(&station->knowledge, memory);
    }
}

static void npc_emit_station_risk_memory(world_t *w,
                                         npc_ship_t *npc,
                                         station_t *station,
                                         int station_index,
                                         uint8_t action,
                                         commodity_t commodity,
                                         float value_hint) {
    if (!w || !npc || !station) return;
    market_memory_t risk = {0};
    if (!market_memory_from_station_risk(station_index,
                                         action,
                                         commodity,
                                         1,
                                         value_hint,
                                         w->tick,
                                         &risk)) {
        return;
    }
    npc_reinforce_station_trust(npc, station, &risk);
}

static void npc_emit_route_success_memory(world_t *w,
                                          npc_ship_t *npc,
                                          station_t *dest,
                                          commodity_t commodity,
                                          int units,
                                          float value_hint) {
    if (!w || !npc || !dest) return;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS) return;
    if (npc->dest_station < 0 || npc->dest_station >= MAX_STATIONS) return;
    if (units <= 0) return;
    market_memory_t memory = {0};
    memory.active = true;
    memory.memory_kind = (uint8_t)MARKET_MEMORY_ROUTE_SUCCESS;
    memory.station_a = (uint8_t)npc->dest_station;
    memory.station_b = (uint8_t)npc->home_station;
    memory.commodity = (commodity < COMMODITY_COUNT)
        ? (uint8_t)commodity : (uint8_t)COMMODITY_COUNT;
    memory.action = (uint8_t)CONTRACT_TRACTOR;
    memory.confidence = 230;
    memory.salience = gossip_byte_from_float(110.0f + (float)units * 18.0f);
    memory.quantity_hint = gossip_u16_from_float((float)units);
    memory.value_hint = gossip_u16_from_float(value_hint);
    memory.observed_tick = w->tick;
    memory.subject_nonce = route_memory_nonce(memory.memory_kind,
                                              npc->home_station,
                                              npc->dest_station,
                                              (commodity_t)memory.commodity,
                                              0);
    npc_insert_market_memory(npc, dest, &memory);
    market_memory_t reputation = {0};
    if (market_memory_from_route_reputation(npc->home_station,
                                            npc->dest_station,
                                            (commodity_t)memory.commodity,
                                            (uint16_t)units,
                                            value_hint,
                                            w->tick,
                                            false,
                                            &reputation)) {
        npc_reinforce_route_reputation(npc, dest, &reputation);
    }
    market_memory_t trust = {0};
    if (market_memory_from_station_trust(npc->dest_station,
                                         (uint8_t)CONTRACT_TRACTOR,
                                         (commodity_t)memory.commodity,
                                         (uint16_t)units,
                                         value_hint,
                                         w->tick,
                                         &trust)) {
        npc_reinforce_station_trust(npc, dest, &trust);
    }
}

static void npc_emit_route_danger_memory(world_t *w,
                                         npc_ship_t *npc,
                                         float damage,
                                         uint8_t cause) {
    if (!w || !npc) return;
    if (npc->role != NPC_ROLE_HAULER) return;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS) return;
    if (npc->dest_station < 0 || npc->dest_station >= MAX_STATIONS) return;
    commodity_t cargo = npc_primary_finished_cargo(npc);
    market_memory_t memory = {0};
    memory.active = true;
    memory.memory_kind = (uint8_t)MARKET_MEMORY_ROUTE_DANGER;
    memory.station_a = (uint8_t)npc->dest_station;
    memory.station_b = (uint8_t)npc->home_station;
    memory.commodity = (cargo < COMMODITY_COUNT)
        ? (uint8_t)cargo : (uint8_t)COMMODITY_COUNT;
    memory.action = (uint8_t)CONTRACT_TRACTOR;
    memory.confidence = (cause == DEATH_CAUSE_THROWN_ROCK ||
                         cause == DEATH_CAUSE_RAM) ? 210 : 170;
    memory.salience = gossip_byte_from_float(90.0f + damage * 3.0f);
    memory.quantity_hint = gossip_u16_from_float(damage);
    memory.value_hint = 0;
    memory.observed_tick = w->tick;
    memory.subject_nonce = route_memory_nonce(memory.memory_kind,
                                              npc->home_station,
                                              npc->dest_station,
                                              (commodity_t)memory.commodity,
                                              cause);
    npc_insert_market_memory(npc, NULL, &memory);
    market_memory_t risk = {0};
    if (market_memory_from_route_reputation(npc->home_station,
                                            npc->dest_station,
                                            (commodity_t)memory.commodity,
                                            1,
                                            damage,
                                            w->tick,
                                            true,
                                            &risk)) {
        npc_reinforce_route_reputation(npc, NULL, &risk);
    }
}

static bool npc_emit_route_safety_memory(world_t *w,
                                         npc_ship_t *npc,
                                         station_t *station,
                                         int source_station,
                                         int dest_station,
                                         commodity_t commodity,
                                         float danger,
                                         bool escort) {
    if (!w || !npc) return false;
    if (source_station < 0 || source_station >= MAX_STATIONS) return false;
    if (dest_station < 0 || dest_station >= MAX_STATIONS) return false;
    if (commodity < COMMODITY_RAW_ORE_COUNT || commodity >= COMMODITY_COUNT)
        return false;
    if (danger <= 0.03f) return false;

    uint16_t evidence = (uint16_t)(escort ? 3u : 2u);
    evidence = (uint16_t)(evidence +
                          (uint16_t)ceilf(clampf(danger, 0.0f, 1.0f) * 5.0f));
    if (evidence > 8u) evidence = 8u;

    float value_hint = (escort ? 80.0f : 55.0f) +
                       clampf(danger, 0.0f, 1.0f) * (escort ? 180.0f : 130.0f);
    market_memory_t safety = {0};
    if (!market_memory_from_route_reputation(source_station,
                                             dest_station,
                                             commodity,
                                             evidence,
                                             value_hint,
                                             w->tick,
                                             false,
                                             &safety)) {
        return false;
    }
    npc_reinforce_route_reputation(npc, station, &safety);
    if (npc->brain_mode == SERVER_BRAIN_MODE_NEURAL_FLIGHT)
        (void)gossip_hnn_store_market_memory(&npc->hnn_market_mem, &safety);
    return true;
}

static float npc_route_memory_strength(const market_memory_t *memory,
                                       int source_station,
                                       int dest_station,
                                       commodity_t commodity) {
    if (!memory || !memory->active) return 0.0f;
    if (memory->memory_kind == (uint8_t)MARKET_MEMORY_DELIVERY_RECEIPT) {
        if (memory->action != (uint8_t)CONTRACT_DELIVERY) return 0.0f;
    } else if (memory->action != (uint8_t)CONTRACT_TRACTOR) {
        return 0.0f;
    }
    if (memory->station_a != (uint8_t)dest_station) return 0.0f;
    if (memory->station_b != (uint8_t)source_station) return 0.0f;
    bool commodity_match = memory->commodity == (uint8_t)commodity;
    bool generic_route = memory->commodity == (uint8_t)COMMODITY_COUNT;
    if (!commodity_match && !generic_route) return 0.0f;
    float confidence = (float)memory->confidence / 255.0f;
    float salience = (float)memory->salience / 255.0f;
    float strength = confidence * salience;
    if (generic_route) strength *= 0.55f;
    return strength;
}

static float npc_route_reputation_strength(const npc_ship_t *npc,
                                           int source_station,
                                           int dest_station,
                                           commodity_t commodity) {
    if (!npc) return 0.0f;
    float best = 0.0f;
    int count = npc->ship->knowledge.count;
    if (count > KNOWLEDGE_VIEW_MAX_CAP) count = KNOWLEDGE_VIEW_MAX_CAP;
    for (int i = 0; i < count; i++) {
        market_memory_t memory;
        if (!market_memory_from_knowledge_item(&npc->ship->knowledge.items[i],
                                               &memory)) {
            continue;
        }
        if (memory.memory_kind != (uint8_t)MARKET_MEMORY_ROUTE_REPUTATION)
            continue;
        float strength = npc_route_memory_strength(&memory, source_station,
                                                   dest_station, commodity);
        if (strength > best) best = strength;
    }
    return best;
}

static float npc_route_safety_damage_multiplier(const npc_ship_t *npc) {
    if (!npc || npc->role != NPC_ROLE_HAULER) return 1.0f;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS)
        return 1.0f;
    if (npc->dest_station < 0 || npc->dest_station >= MAX_STATIONS)
        return 1.0f;
    commodity_t cargo = npc_primary_finished_cargo(npc);
    if (cargo < COMMODITY_RAW_ORE_COUNT || cargo >= COMMODITY_COUNT)
        return 1.0f;

    float proof = npc_route_reputation_strength(npc,
                                                npc->home_station,
                                                npc->dest_station,
                                                cargo);
    if (proof <= 0.0f) return 1.0f;
    float reduction = clampf(proof * 0.35f, 0.0f, 0.45f);
    return clampf(1.0f - reduction, 0.55f, 1.0f);
}

static void npc_route_memory_factors(const npc_ship_t *npc,
                                     int source_station,
                                     int dest_station,
                                     commodity_t commodity,
                                     float *out_success,
                                     float *out_danger,
                                     float *out_proof) {
    float success = 0.0f;
    float danger = 0.0f;
    float proof = 0.0f;
    if (!npc) goto done;
    int count = npc->ship->knowledge.count;
    if (count > KNOWLEDGE_VIEW_MAX_CAP) count = KNOWLEDGE_VIEW_MAX_CAP;
    for (int i = 0; i < count; i++) {
        market_memory_t memory;
        if (!market_memory_from_knowledge_item(&npc->ship->knowledge.items[i],
                                               &memory)) {
            continue;
        }
        float strength = npc_route_memory_strength(&memory, source_station,
                                                   dest_station, commodity);
        if (strength <= 0.0f) continue;
        if (memory.memory_kind == (uint8_t)MARKET_MEMORY_ROUTE_SUCCESS) {
            if (strength > success) success = strength;
        } else if (memory.memory_kind == (uint8_t)MARKET_MEMORY_DELIVERY_RECEIPT) {
            if (strength > proof) proof = strength;
        } else if (memory.memory_kind == (uint8_t)MARKET_MEMORY_ROUTE_REPUTATION) {
            if (strength > proof) proof = strength;
        } else if (memory.memory_kind == (uint8_t)MARKET_MEMORY_ROUTE_DANGER) {
            if (strength > danger) danger = strength;
        } else if (memory.memory_kind == (uint8_t)MARKET_MEMORY_ROUTE_RISK) {
            if (strength > danger) danger = strength;
        }
    }
done:
    if (out_success) *out_success = success;
    if (out_danger) *out_danger = danger;
    if (out_proof) *out_proof = proof;
}

static bool npc_route_memory_is_evidence_kind(uint8_t kind) {
    return kind == (uint8_t)MARKET_MEMORY_ROUTE_SUCCESS ||
           kind == (uint8_t)MARKET_MEMORY_DELIVERY_RECEIPT ||
           kind == (uint8_t)MARKET_MEMORY_ROUTE_REPUTATION ||
           kind == (uint8_t)MARKET_MEMORY_ROUTE_DANGER ||
           kind == (uint8_t)MARKET_MEMORY_ROUTE_RISK;
}

static bool npc_route_memory_is_risk_kind(uint8_t kind) {
    return kind == (uint8_t)MARKET_MEMORY_ROUTE_DANGER ||
           kind == (uint8_t)MARKET_MEMORY_ROUTE_RISK;
}

static bool npc_route_memory_best_evidence(const npc_ship_t *npc,
                                           int source_station,
                                           int dest_station,
                                           commodity_t commodity,
                                           const knowledge_item_t **out_item,
                                           market_memory_t *out_memory,
                                           float *out_strength) {
    if (out_item) *out_item = NULL;
    if (out_memory) memset(out_memory, 0, sizeof(*out_memory));
    if (out_strength) *out_strength = 0.0f;
    if (!npc) return false;
    float best = 0.0f;
    const knowledge_item_t *best_item = NULL;
    market_memory_t best_memory = {0};
    int count = npc->ship->knowledge.count;
    if (count > KNOWLEDGE_VIEW_MAX_CAP) count = KNOWLEDGE_VIEW_MAX_CAP;
    for (int i = 0; i < count; i++) {
        market_memory_t memory;
        if (!market_memory_from_knowledge_item(&npc->ship->knowledge.items[i],
                                               &memory)) {
            continue;
        }
        if (!npc_route_memory_is_evidence_kind(memory.memory_kind)) {
            continue;
        }
        float strength = npc_route_memory_strength(&memory, source_station,
                                                   dest_station, commodity);
        bool risk_memory = npc_route_memory_is_risk_kind(memory.memory_kind);
        bool best_risk = best_item &&
            npc_route_memory_is_risk_kind(best_memory.memory_kind);
        if (strength < best - 0.0001f) continue;
        if (strength <= best + 0.0001f && !(best_risk && !risk_memory))
            continue;
        best = strength;
        best_item = &npc->ship->knowledge.items[i];
        best_memory = memory;
    }
    if (!best_item) return false;
    if (out_item) *out_item = best_item;
    if (out_memory) *out_memory = best_memory;
    if (out_strength) *out_strength = best;
    return true;
}

static float npc_route_memory_multiplier(const npc_ship_t *npc,
                                         int source_station,
                                         int dest_station,
                                         commodity_t commodity) {
    float success = 0.0f;
    float danger = 0.0f;
    float proof = 0.0f;
    npc_route_memory_factors(npc, source_station, dest_station, commodity,
                             &success, &danger, &proof);
    float positive = fmaxf(success, proof);
    float safety_damp = clampf(1.0f - positive * 0.55f, 0.25f, 1.0f);
    float effective_danger = danger * safety_damp;
    float mult = 1.0f + positive * 0.45f - effective_danger * 0.70f;
    return clampf(mult, 0.25f, 1.45f);
}

static float npc_supply_memory_strength(const npc_ship_t *npc,
                                        int source_station,
                                        commodity_t commodity) {
    if (!npc) return 0.0f;
    float best = 0.0f;
    int count = npc->ship->knowledge.count;
    if (count > KNOWLEDGE_VIEW_MAX_CAP) count = KNOWLEDGE_VIEW_MAX_CAP;
    for (int i = 0; i < count; i++) {
        market_memory_t memory;
        if (!market_memory_from_knowledge_item(&npc->ship->knowledge.items[i],
                                               &memory)) {
            continue;
        }
        if (!memory.active) continue;
        if (memory.memory_kind != (uint8_t)MARKET_MEMORY_SUPPLY) continue;
        if (memory.action != (uint8_t)CONTRACT_TRACTOR) continue;
        if (memory.station_a != (uint8_t)source_station) continue;
        if (memory.commodity != (uint8_t)commodity) continue;
        float confidence = (float)memory.confidence / 255.0f;
        float salience = (float)memory.salience / 255.0f;
        float stock = memory.quantity_hint > 0
            ? fminf(1.0f, (float)memory.quantity_hint / 8.0f)
            : 0.35f;
        float strength = confidence * salience * stock;
        if (strength > best) best = strength;
    }
    return best;
}

static float npc_station_trust_strength(const npc_ship_t *npc,
                                        int station_index,
                                        uint8_t action,
                                        commodity_t commodity) {
    if (!npc) return 0.0f;
    float best = 0.0f;
    int count = npc->ship->knowledge.count;
    if (count > KNOWLEDGE_VIEW_MAX_CAP) count = KNOWLEDGE_VIEW_MAX_CAP;
    for (int i = 0; i < count; i++) {
        market_memory_t memory;
        if (!market_memory_from_knowledge_item(&npc->ship->knowledge.items[i],
                                               &memory)) {
            continue;
        }
        if (!memory.active) continue;
        if (memory.memory_kind != (uint8_t)MARKET_MEMORY_STATION_TRUST) continue;
        if (memory.station_a != (uint8_t)station_index) continue;
        bool action_match = memory.action == action || memory.action == 0xffu;
        if (!action_match) continue;
        bool commodity_match = memory.commodity == (uint8_t)commodity ||
                               memory.commodity == (uint8_t)COMMODITY_COUNT;
        if (!commodity_match) continue;
        float confidence = (float)memory.confidence / 255.0f;
        float salience = (float)memory.salience / 255.0f;
        float evidence = memory.quantity_hint > 0
            ? fminf(1.0f, (float)memory.quantity_hint / 8.0f)
            : 0.35f;
        float strength = confidence * salience * evidence;
        if (memory.commodity == (uint8_t)COMMODITY_COUNT) strength *= 0.65f;
        if (memory.action == 0xffu) strength *= 0.75f;
        if (strength > best) best = strength;
    }
    return best;
}

static float npc_station_risk_strength(const npc_ship_t *npc,
                                       int station_index,
                                       uint8_t action,
                                       commodity_t commodity) {
    if (!npc) return 0.0f;
    float best = 0.0f;
    int count = npc->ship->knowledge.count;
    if (count > KNOWLEDGE_VIEW_MAX_CAP) count = KNOWLEDGE_VIEW_MAX_CAP;
    for (int i = 0; i < count; i++) {
        market_memory_t memory;
        if (!market_memory_from_knowledge_item(&npc->ship->knowledge.items[i],
                                               &memory)) {
            continue;
        }
        if (!memory.active) continue;
        if (memory.memory_kind != (uint8_t)MARKET_MEMORY_STATION_RISK) continue;
        if (memory.station_a != (uint8_t)station_index) continue;
        bool action_match = memory.action == action || memory.action == 0xffu;
        if (!action_match) continue;
        bool commodity_match = memory.commodity == (uint8_t)commodity ||
                               memory.commodity == (uint8_t)COMMODITY_COUNT;
        if (!commodity_match) continue;
        float confidence = (float)memory.confidence / 255.0f;
        float salience = (float)memory.salience / 255.0f;
        float evidence = memory.quantity_hint > 0
            ? fminf(1.0f, (float)memory.quantity_hint / 6.0f)
            : 0.40f;
        float strength = confidence * salience * evidence;
        if (memory.commodity == (uint8_t)COMMODITY_COUNT) strength *= 0.65f;
        if (memory.action == 0xffu) strength *= 0.75f;
        if (strength > best) best = strength;
    }
    return best;
}

static int find_destination_for_scaffold(const world_t *w, module_type_t type,
                                         int exclude_station);
static int find_loose_scaffold_for_tow(const world_t *w, const npc_ship_t *npc);

typedef enum {
    NPC_JOB_NONE = 0,
    NPC_JOB_MINE,
    NPC_JOB_HAUL,
    NPC_JOB_TOW,
    NPC_JOB_DELIVER_PROOF,
    NPC_JOB_SCOUT,
    NPC_JOB_REPAIR,
} npc_job_kind_t;

typedef struct {
    npc_job_kind_t kind;
    npc_role_t role;
    int source_station;
    int dest_station;
    int target_index;
    commodity_t commodity;
    float value;
    float confidence;
    float freshness;
    float danger_cost;
    float route_cost;
    float score;
    float diag_value;
    float diag_demand;
    float diag_supply;
    float diag_route;
    float diag_freshness;
    float diag_capability;
    float diag_proof;
    float diag_hologram;
    inspect_job_reason_t reason;
    uint8_t provenance_memory_kind;
    uint8_t provenance_hops;
    uint8_t provenance_age;
    uint8_t provenance_station;
    uint8_t provenance_proof_kind;
    uint8_t provenance_proof_prefix[4];
    uint8_t provenance_proof_hash[32];
    contract_t *contract;
    signal_contract_candidate_t contract_candidate;
} npc_job_offer_t;

static bool npc_activate_route_support(world_t *w,
                                       int npc_slot,
                                       npc_ship_t *npc,
                                       const npc_job_offer_t *route,
                                       bool escort);

static void npc_job_offer_init(npc_job_offer_t *offer,
                               npc_job_kind_t kind,
                               npc_role_t role) {
    if (!offer) return;
    memset(offer, 0, sizeof(*offer));
    offer->kind = kind;
    offer->role = role;
    offer->source_station = -1;
    offer->dest_station = -1;
    offer->target_index = -1;
    offer->commodity = COMMODITY_COUNT;
    offer->confidence = 1.0f;
    offer->freshness = 1.0f;
    offer->diag_route = 1.0f;
    offer->diag_freshness = 1.0f;
    offer->diag_capability = 1.0f;
    offer->reason = INSPECT_JOB_REASON_NONE;
    offer->provenance_memory_kind = (uint8_t)MARKET_MEMORY_NONE;
    offer->provenance_station = 0xFFu;
}

static bool npc_hash32_nonzero(const uint8_t hash[32]) {
    if (!hash) return false;
    for (int i = 0; i < 32; i++) {
        if (hash[i] != 0) return true;
    }
    return false;
}

static uint8_t npc_provenance_age_bucket(const world_t *w,
                                         const knowledge_item_t *item) {
    if (!w || !item || item->observed_tick == 0) return 0;
    if (item->observed_tick > w->tick) return 0;
    uint64_t delta_ticks = (uint64_t)w->tick - item->observed_tick;
    uint64_t seconds = delta_ticks / 120u;
    return (uint8_t)(seconds > 255u ? 255u : seconds);
}

static void npc_job_offer_set_provenance(npc_job_offer_t *offer,
                                         const world_t *w,
                                         const knowledge_item_t *item,
                                         const market_memory_t *memory) {
    if (!offer || !item || !memory || !memory->active) return;
    offer->provenance_memory_kind = memory->memory_kind;
    offer->provenance_hops = item->hops;
    offer->provenance_age = npc_provenance_age_bucket(w, item);
    offer->provenance_station = memory->station_a < MAX_STATIONS
        ? memory->station_a
        : 0xFFu;
    if (npc_hash32_nonzero(item->chain_anchor)) {
        offer->provenance_proof_kind = (uint8_t)INSPECT_JOB_PROOF_CHAIN_ANCHOR;
        memcpy(offer->provenance_proof_prefix, item->chain_anchor,
               sizeof(offer->provenance_proof_prefix));
        memcpy(offer->provenance_proof_hash, item->chain_anchor,
               sizeof(offer->provenance_proof_hash));
    } else if (npc_hash32_nonzero(item->witness_hash)) {
        offer->provenance_proof_kind = (uint8_t)INSPECT_JOB_PROOF_WITNESS_HASH;
        memcpy(offer->provenance_proof_prefix, item->witness_hash,
               sizeof(offer->provenance_proof_prefix));
        memcpy(offer->provenance_proof_hash, item->witness_hash,
               sizeof(offer->provenance_proof_hash));
    } else if (npc_hash32_nonzero(item->subject_hash)) {
        offer->provenance_proof_kind = (uint8_t)INSPECT_JOB_PROOF_SUBJECT_HASH;
        memcpy(offer->provenance_proof_prefix, item->subject_hash,
               sizeof(offer->provenance_proof_prefix));
        memcpy(offer->provenance_proof_hash, item->subject_hash,
               sizeof(offer->provenance_proof_hash));
    }
}

static bool npc_market_memory_matches_resonance_query(
    const market_memory_t *query,
    const market_memory_t *candidate) {
    if (!query || !candidate || !query->active || !candidate->active)
        return false;
    if (query->memory_kind != candidate->memory_kind) return false;
    if (query->station_a != candidate->station_a) return false;
    if (query->station_b != candidate->station_b) return false;
    if (query->commodity != candidate->commodity) return false;
    if (query->action != candidate->action) return false;
    if (query->memory_kind == (uint8_t)MARKET_MEMORY_SCAFFOLD_PRESSURE &&
        query->quantity_hint != candidate->quantity_hint) {
        return false;
    }
    return true;
}

static float npc_hnn_market_resonance_for_memory(const npc_ship_t *npc,
                                                 const market_memory_t *memory,
                                                 gossip_hnn_job_t job);

static bool npc_job_offer_set_hnn_provenance(npc_job_offer_t *offer,
                                             const world_t *w,
                                             const npc_ship_t *npc,
                                             const market_memory_t *query,
                                             gossip_hnn_job_t job) {
    if (!offer || !w || !npc || !query || !query->active) return false;
    const knowledge_item_t *best_item = NULL;
    market_memory_t best_memory = {0};
    float best_resonance = 0.0f;
    int count = npc->ship->knowledge.count;
    if (count > KNOWLEDGE_VIEW_MAX_CAP) count = KNOWLEDGE_VIEW_MAX_CAP;
    for (int i = 0; i < count; i++) {
        market_memory_t memory;
        if (!market_memory_from_knowledge_item(&npc->ship->knowledge.items[i],
                                               &memory)) {
            continue;
        }
        if (!npc_market_memory_matches_resonance_query(query, &memory))
            continue;
        float resonance =
            npc_hnn_market_resonance_for_memory(npc, &memory, job);
        if (resonance > best_resonance) {
            best_resonance = resonance;
            best_item = &npc->ship->knowledge.items[i];
            best_memory = memory;
        }
    }
    if (!best_item || best_resonance <= 0.0f) {
        offer->provenance_memory_kind = query->memory_kind;
        offer->provenance_hops = 0;
        offer->provenance_age = 0;
        offer->provenance_station = query->station_a < MAX_STATIONS
            ? query->station_a
            : 0xFFu;
        offer->provenance_proof_kind = (uint8_t)INSPECT_JOB_PROOF_NONE;
        memset(offer->provenance_proof_prefix, 0,
               sizeof(offer->provenance_proof_prefix));
        memset(offer->provenance_proof_hash, 0,
               sizeof(offer->provenance_proof_hash));
        return true;
    }
    npc_job_offer_set_provenance(offer, w, best_item, &best_memory);
    return true;
}

static float npc_assignment_score_for_haul(float haul_score) {
    return clampf(haul_score / 2.0f, 0.0f, 2.0f);
}

static float npc_assignment_score_for_mine(float mine_score) {
    return clampf(mine_score / 180.0f, 0.0f, 1.5f);
}

static float npc_assignment_score_for_support(float raw_score) {
    return clampf(raw_score / 120.0f, 0.0f, 1.8f);
}

static float npc_hnn_market_resonance_for_memory(const npc_ship_t *npc,
                                                 const market_memory_t *memory,
                                                 gossip_hnn_job_t job) {
    if (!npc || !memory || !memory->active) return 0.0f;
    if (npc->hnn_market_mem.experience_count <= 0 ||
        npc->hnn_market_mem.experience_count > 16) {
        return 0.0f;
    }
    return gossip_hnn_market_resonance(&npc->hnn_market_mem, memory, job);
}

static float npc_hnn_contract_resonance(const npc_ship_t *npc,
                                        const contract_t *ct,
                                        gossip_hnn_job_t job) {
    if (!npc || !ct || !ct->active) return 0.0f;
    contract_summary_t summary = contract_summary_make(ct);
    market_memory_t memory = {0};
    if (!market_memory_from_contract_summary(&summary, &memory))
        return 0.0f;
    return npc_hnn_market_resonance_for_memory(npc, &memory, job);
}

static uint8_t npc_diag_compact_unit(float value) {
    return (uint8_t)clampf(value * 255.0f, 0.0f, 255.0f);
}

static uint8_t npc_job_diag_kind(npc_job_kind_t kind) {
    switch (kind) {
    case NPC_JOB_MINE: return (uint8_t)INSPECT_DIAG_JOB_MINE;
    case NPC_JOB_HAUL: return (uint8_t)INSPECT_DIAG_JOB_HAUL;
    case NPC_JOB_TOW:  return (uint8_t)INSPECT_DIAG_JOB_TOW;
    case NPC_JOB_DELIVER_PROOF:
        return (uint8_t)INSPECT_DIAG_JOB_DELIVER_PROOF;
    case NPC_JOB_SCOUT:
        return (uint8_t)INSPECT_DIAG_JOB_SCOUT;
    case NPC_JOB_REPAIR:
        return (uint8_t)INSPECT_DIAG_JOB_REPAIR;
    case NPC_JOB_NONE:
    default:           return (uint8_t)INSPECT_DIAG_NONE;
    }
}

static void npc_clear_job_diagnostics(npc_ship_t *npc) {
    if (!npc) return;
    npc->job_diag_count = 0;
    memset(npc->job_diag_kind, 0, sizeof(npc->job_diag_kind));
    memset(npc->job_diag_score, 0, sizeof(npc->job_diag_score));
    memset(npc->job_diag_selected, 0, sizeof(npc->job_diag_selected));
    memset(npc->job_diag_source, 0xFF, sizeof(npc->job_diag_source));
    memset(npc->job_diag_dest, 0xFF, sizeof(npc->job_diag_dest));
    memset(npc->job_diag_commodity, 0xFF, sizeof(npc->job_diag_commodity));
    memset(npc->job_diag_hint, 0, sizeof(npc->job_diag_hint));
    memset(npc->job_diag_factor_value, 0, sizeof(npc->job_diag_factor_value));
    memset(npc->job_diag_factor_demand, 0, sizeof(npc->job_diag_factor_demand));
    memset(npc->job_diag_factor_supply, 0, sizeof(npc->job_diag_factor_supply));
    memset(npc->job_diag_factor_route, 0, sizeof(npc->job_diag_factor_route));
    memset(npc->job_diag_factor_freshness, 0, sizeof(npc->job_diag_factor_freshness));
    memset(npc->job_diag_factor_capability, 0, sizeof(npc->job_diag_factor_capability));
    memset(npc->job_diag_factor_proof, 0, sizeof(npc->job_diag_factor_proof));
    memset(npc->job_diag_factor_hologram, 0, sizeof(npc->job_diag_factor_hologram));
    memset(npc->job_diag_reason, 0, sizeof(npc->job_diag_reason));
    memset(npc->job_diag_memory_kind, 0, sizeof(npc->job_diag_memory_kind));
    memset(npc->job_diag_memory_hops, 0, sizeof(npc->job_diag_memory_hops));
    memset(npc->job_diag_memory_age, 0, sizeof(npc->job_diag_memory_age));
    memset(npc->job_diag_memory_station, 0xFF, sizeof(npc->job_diag_memory_station));
    memset(npc->job_diag_proof_kind, 0, sizeof(npc->job_diag_proof_kind));
    memset(npc->job_diag_proof_prefix, 0, sizeof(npc->job_diag_proof_prefix));
    memset(npc->job_diag_proof_hash, 0, sizeof(npc->job_diag_proof_hash));
}

static void npc_record_job_diagnostic(npc_ship_t *npc,
                                      const npc_job_offer_t *offer,
                                      bool selected) {
    if (!npc || !offer) return;
    if (npc->job_diag_count >= 4) return;
    uint8_t kind = npc_job_diag_kind(offer->kind);
    if (kind == (uint8_t)INSPECT_DIAG_NONE) return;
    uint8_t idx = npc->job_diag_count++;
    npc->job_diag_kind[idx] = kind;
    npc->job_diag_score[idx] = (uint8_t)clampf(offer->score * 100.0f, 0.0f, 255.0f);
    npc->job_diag_selected[idx] = selected ? 255 : 96;
    npc->job_diag_source[idx] =
        (offer->source_station >= 0 && offer->source_station < MAX_STATIONS)
            ? (uint8_t)offer->source_station : 0xFFu;
    npc->job_diag_dest[idx] =
        (offer->dest_station >= 0 && offer->dest_station < MAX_STATIONS)
            ? (uint8_t)offer->dest_station : 0xFFu;
    npc->job_diag_commodity[idx] =
        (offer->commodity < COMMODITY_COUNT)
            ? (uint8_t)offer->commodity : (uint8_t)COMMODITY_COUNT;
    if ((offer->kind == NPC_JOB_TOW ||
         offer->kind == NPC_JOB_SCOUT) &&
        offer->target_index >= 0) {
        npc->job_diag_hint[idx] = (uint16_t)offer->target_index;
    } else if (offer->value > 0.0f) {
        npc->job_diag_hint[idx] = gossip_u16_from_float(offer->value);
    }
    npc->job_diag_factor_value[idx] = npc_diag_compact_unit(offer->diag_value);
    npc->job_diag_factor_demand[idx] = npc_diag_compact_unit(offer->diag_demand);
    npc->job_diag_factor_supply[idx] = npc_diag_compact_unit(offer->diag_supply);
    npc->job_diag_factor_route[idx] = npc_diag_compact_unit(offer->diag_route);
    npc->job_diag_factor_freshness[idx] = npc_diag_compact_unit(offer->diag_freshness);
    npc->job_diag_factor_capability[idx] = npc_diag_compact_unit(offer->diag_capability);
    npc->job_diag_factor_proof[idx] = npc_diag_compact_unit(offer->diag_proof);
    npc->job_diag_factor_hologram[idx] = npc_diag_compact_unit(offer->diag_hologram);
    npc->job_diag_reason[idx] = (uint8_t)offer->reason;
    npc->job_diag_memory_kind[idx] = offer->provenance_memory_kind;
    npc->job_diag_memory_hops[idx] = offer->provenance_hops;
    npc->job_diag_memory_age[idx] = offer->provenance_age;
    npc->job_diag_memory_station[idx] = offer->provenance_station;
    npc->job_diag_proof_kind[idx] = offer->provenance_proof_kind;
    memcpy(npc->job_diag_proof_prefix[idx], offer->provenance_proof_prefix,
           sizeof(npc->job_diag_proof_prefix[idx]));
    memcpy(npc->job_diag_proof_hash[idx], offer->provenance_proof_hash,
           sizeof(npc->job_diag_proof_hash[idx]));
}

static int npc_append_hauler_offer_for_source(const world_t *w,
                                              const npc_ship_t *npc,
                                              const ship_t *ship,
                                              npc_job_offer_t *offers,
                                              int count,
                                              int cap,
                                              contract_t *ct,
                                              int source_station,
                                              float memory_weight,
                                              const knowledge_item_t *source_item,
                                              const market_memory_t *source_memory);
static int npc_append_hauler_remote_supply_offers(const world_t *w,
                                                  const npc_ship_t *npc,
                                                  const ship_t *ship,
                                                  npc_job_offer_t *offers,
                                                  int count,
                                                  int cap,
                                                  contract_t *ct,
                                                  float demand_weight,
                                                  const knowledge_item_t *demand_item,
                                                  const market_memory_t *demand_memory);

static int npc_append_hauler_contract_candidates(
    const world_t *w,
    const npc_ship_t *npc,
    const ship_t *ship,
    npc_job_offer_t *offers,
    int cap) {
    if (!w || !npc || !offers || cap <= 0)
        return 0;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS)
        return 0;
    const station_t *home = &w->stations[npc->home_station];
    if (!station_is_hauler_logistics_node(home)) return 0;

    ship_t haul_view = {0};
    if (ship) {
        haul_view = *ship;
    } else {
        haul_view = *npc->ship;
    }
    haul_view.hull_class = HULL_CLASS_HAULER;
    float carried = npc_finished_cargo_total(npc);
    float space = ship_bulk_capacity(&haul_view) - carried;
    if (space + 0.0001f < 1.0f) return 0;

    contract_summary_t known[SHIP_KNOWN_ITEM_CAP];
    uint8_t known_count = knowledge_view_collect_contracts(
        &npc->ship->knowledge, known, SHIP_KNOWN_ITEM_CAP);
    int count = 0;
    for (int k = 0; k < known_count && count < cap; k++) {
        const contract_summary_t *cs = &known[k];
        if (!cs->active) continue;
        if (cs->action != CONTRACT_TRACTOR) continue;
        if (cs->station_index >= MAX_STATIONS) continue;
        commodity_t c = (commodity_t)cs->commodity;
        if (!npc_finished_good(c)) continue;
        bool home_demand = (cs->station_index == npc->home_station);
        contract_t *ct = hauler_pickup_contract_from_summary(
            (world_t *)w, npc, cs, &home->manifest);
        if (ct) {
            if (!home_demand) {
                count = npc_append_hauler_offer_for_source(
                    w, npc, ship, offers, count, cap, ct, npc->home_station,
                    1.0f, NULL, NULL);
            }
            count = npc_append_hauler_remote_supply_offers(
                w, npc, ship, offers, count, cap, ct, 1.0f, NULL, NULL);
        } else {
            for (int i = 0; i < MAX_CONTRACTS && count < cap; i++) {
                contract_t *candidate = (contract_t *)&w->contracts[i];
                if (!hauler_contract_matches_summary(candidate, cs)) continue;
                if (candidate->quantity_needed <= 0.01f) continue;
                count = npc_append_hauler_remote_supply_offers(
                    w, npc, ship, offers, count, cap, candidate, 1.0f,
                    NULL, NULL);
            }
        }
    }
    return count;
}

#define NPC_HAULER_CANDIDATE_CAP (SHIP_KNOWN_CONTRACT_CAP + SHIP_KNOWN_ITEM_CAP)

static bool npc_candidate_has_contract(const npc_job_offer_t *offers,
                                       int count,
                                       const contract_t *ct,
                                       int source_station) {
    if (!offers || !ct) return false;
    for (int i = 0; i < count; i++) {
        if (offers[i].contract == ct &&
            offers[i].source_station == source_station) return true;
    }
    return false;
}

static int npc_hauler_takeable_units_at_source(const station_t *src,
                                               const contract_t *ct) {
    if (!src || !ct) return 0;
    int fit_stock = contract_fit_manifest_count(ct, &src->manifest);
    int takeable = fit_stock - hauler_reserve_units();
    return takeable > 0 ? takeable : 0;
}

static void npc_fill_hauler_offer(const world_t *w,
                                  const npc_ship_t *npc,
                                  const ship_t *ship,
                                  npc_job_offer_t *offer,
                                  contract_t *ct,
                                  int source_station,
                                  float memory_weight,
                                  const knowledge_item_t *source_item,
                                  const market_memory_t *source_memory) {
    if (!w || !npc || !offer || !ct) return;
    const station_t *source = &w->stations[source_station];
    int dest_station = ct->station_index;
    commodity_t c = ct->commodity;
    ship_t haul_view = {0};
    if (ship) haul_view = *ship;
    else haul_view = *npc->ship;
    haul_view.hull_class = HULL_CLASS_HAULER;
    float carried = npc_finished_cargo_total(npc);
    float space = ship_bulk_capacity(&haul_view) - carried;
    vec2 start_pos = ship ? ship->pos : npc->ship->pos;
    float pickup_dist = v2_len(v2_sub(source->pos, start_pos));
    float delivery_dist = v2_len(v2_sub(w->stations[dest_station].pos,
                                        source->pos));
    float dist = fmaxf(1.0f, pickup_dist + delivery_dist);

    npc_job_offer_init(offer, NPC_JOB_HAUL, NPC_ROLE_HAULER);
    offer->source_station = source_station;
    offer->dest_station = dest_station;
    offer->commodity = c;
    offer->value = contract_price(ct) * memory_weight;
    offer->confidence = memory_weight;
    offer->freshness = memory_weight;
    offer->route_cost = dist;
    offer->contract = ct;
    npc_job_offer_set_provenance(offer, w, source_item, source_memory);

    signal_contract_candidate_t *cand = &offer->contract_candidate;
    memset(cand, 0, sizeof(*cand));
    cand->action = SIGNAL_CONTRACT_ACTION_BUY_AND_DELIVER;
    cand->source_station = source_station;
    cand->dest_station = dest_station;
    cand->commodity = c;
    cand->quantity_needed = ct->quantity_needed;
    cand->contract_price = contract_price(ct);
    cand->source_price = station_sell_price(source, c);
    cand->source_stock = (float)station_finished_count(source, c);
    cand->dest_stock = (float)station_finished_count(&w->stations[dest_station], c);
    cand->ledger_balance = ledger_balance(source, npc->session_token);
    cand->free_cargo = space;
    cand->distance = dist;
    cand->age = ct->age;
    cand->hull_ratio = npc_hull_ratio(ship ? ship : &haul_view);
    float route_success = 0.0f;
    float route_danger = 0.0f;
    float route_proof = 0.0f;
    npc_route_memory_factors(npc, source_station, dest_station, c,
                             &route_success, &route_danger, &route_proof);
    float route_positive = fmaxf(route_success, route_proof);
    const knowledge_item_t *route_evidence_item = NULL;
    market_memory_t route_evidence_memory = {0};
    bool has_route_evidence_memory = npc_route_memory_best_evidence(
        npc, source_station, dest_station, c,
        &route_evidence_item, &route_evidence_memory, NULL);
    float route_mult = npc_route_memory_multiplier(npc, source_station,
                                                   dest_station, c);
    float supply_strength = npc_supply_memory_strength(npc, source_station, c);
    float supply_mult = 1.0f + supply_strength * 0.25f;
    float trust_strength = npc_station_trust_strength(npc, dest_station,
                                                      (uint8_t)CONTRACT_TRACTOR,
                                                      c);
    float trust_mult = 1.0f + trust_strength * 0.20f;
    float hnn_resonance = 0.0f;
    market_memory_t hnn_memory = {0};
    contract_summary_t hnn_summary = contract_summary_make(ct);
    if (memory_weight < 0.99f &&
        npc->hnn_market_mem.experience_count > 0 &&
        npc->hnn_market_mem.experience_count <= 16 &&
        market_memory_from_contract_summary(&hnn_summary, &hnn_memory)) {
        hnn_resonance = gossip_hnn_market_resonance(&npc->hnn_market_mem,
                                                    &hnn_memory,
                                                    GOSSIP_HNN_JOB_HAUL);
    }
    float hnn_mult = 1.0f + hnn_resonance * 0.10f;
    float source_risk = npc_station_risk_strength(npc, source_station,
                                                  (uint8_t)CONTRACT_TRACTOR,
                                                  c);
    float dest_risk = npc_station_risk_strength(npc, dest_station,
                                                (uint8_t)CONTRACT_TRACTOR,
                                                c);
    float station_risk = fmaxf(source_risk, dest_risk);
    float risk_mult = clampf(1.0f - station_risk * 0.65f, 0.35f, 1.0f);
    cand->teacher_score = memory_weight *
        route_mult *
        supply_mult *
        trust_mult *
        hnn_mult *
        risk_mult *
        (contract_price(ct) / fmaxf(1.0f, dist / 1000.0f));
    cand->hologram_resonance = hnn_resonance;
    cand->source_memory = memory_weight;
    cand->route_success_memory = route_success;
    cand->route_danger_memory = route_danger;
    cand->route_proof_memory = route_proof;
    cand->trust_bias = trust_strength;
    offer->confidence *= route_mult * supply_mult * trust_mult *
                         hnn_mult * risk_mult;
    offer->score = npc_assignment_score_for_haul(cand->teacher_score);
    offer->diag_value = contract_price(ct) / fmaxf(1.0f, contract_price(ct) + 100.0f);
    offer->diag_demand = memory_weight;
    offer->diag_supply = supply_strength;
    float route_distance_factor = 1200.0f / fmaxf(1200.0f, dist);
    offer->diag_route = clampf(route_distance_factor *
                               ((route_mult - 0.25f) / 1.20f) *
                               risk_mult, 0.0f, 1.0f);
    offer->diag_freshness = memory_weight;
    offer->diag_capability = cand->hull_ratio;
    offer->diag_proof = fmaxf(fmaxf(fmaxf(route_positive, route_danger),
                                    trust_strength),
                              0.0f);
    offer->diag_hologram = hnn_resonance;
    if (route_danger > 0.35f && route_danger > route_positive + 0.05f &&
        has_route_evidence_memory &&
        npc_route_memory_is_risk_kind(route_evidence_memory.memory_kind)) {
        offer->reason = INSPECT_JOB_REASON_ROUTE_RISK;
        npc_job_offer_set_provenance(offer, w, route_evidence_item,
                                     &route_evidence_memory);
    } else if (source_station != npc->home_station && supply_strength > 0.04f) {
        offer->reason = INSPECT_JOB_REASON_REMOTE_SUPPLY;
    } else if (hnn_resonance > 0.24f) {
        offer->reason = INSPECT_JOB_REASON_HNN_RESONANCE;
        (void)npc_job_offer_set_hnn_provenance(
            offer, w, npc, &hnn_memory, GOSSIP_HNN_JOB_HAUL);
    } else if (route_positive > 0.24f && has_route_evidence_memory &&
               !npc_route_memory_is_risk_kind(route_evidence_memory.memory_kind)) {
        offer->reason =
            route_evidence_memory.memory_kind ==
                (uint8_t)MARKET_MEMORY_DELIVERY_RECEIPT
            ? INSPECT_JOB_REASON_RECEIPT_PROOF
            : INSPECT_JOB_REASON_ROUTE_MEMORY;
        npc_job_offer_set_provenance(offer, w, route_evidence_item,
                                     &route_evidence_memory);
    } else if (trust_strength > 0.24f) {
        offer->reason = INSPECT_JOB_REASON_STATION_TRUST;
    } else if (station_risk > 0.35f) {
        offer->reason = INSPECT_JOB_REASON_STATION_RISK;
    } else if (memory_weight < 0.99f) {
        offer->reason = INSPECT_JOB_REASON_MARKET_DEMAND;
    } else {
        offer->reason = INSPECT_JOB_REASON_LOCAL_CONTRACT;
    }
}

static int npc_append_hauler_offer_for_source(const world_t *w,
                                              const npc_ship_t *npc,
                                              const ship_t *ship,
                                              npc_job_offer_t *offers,
                                              int count,
                                              int cap,
                                              contract_t *ct,
                                              int source_station,
                                              float memory_weight,
                                              const knowledge_item_t *source_item,
                                              const market_memory_t *source_memory) {
    if (!w || !npc || !offers || !ct || count >= cap) return count;
    if (!npc_contract_can_claim(w, npc, ct)) return count;
    if (source_station < 0 || source_station >= MAX_STATIONS) return count;
    if (ct->station_index >= MAX_STATIONS) return count;
    if (source_station == ct->station_index) return count;
    const station_t *source = &w->stations[source_station];
    if (!station_is_hauler_logistics_node(source)) return count;
    if (npc_candidate_has_contract(offers, count, ct, source_station))
        return count;
    if (npc_hauler_takeable_units_at_source(source, ct) <= 0) return count;
    npc_fill_hauler_offer(w, npc, ship, &offers[count], ct, source_station,
                          memory_weight, source_item, source_memory);
    return count + 1;
}

static int npc_append_hauler_remote_supply_offers(const world_t *w,
                                                  const npc_ship_t *npc,
                                                  const ship_t *ship,
                                                  npc_job_offer_t *offers,
                                                  int count,
                                                  int cap,
                                                  contract_t *ct,
                                                  float demand_weight,
                                                  const knowledge_item_t *demand_item,
                                                  const market_memory_t *demand_memory) {
    if (!w || !npc || !ct || !offers || count >= cap) return count;
    if (!npc_contract_can_claim(w, npc, ct)) return count;
    (void)demand_item;
    (void)demand_memory;
    int item_count = npc->ship->knowledge.count;
    if (item_count > KNOWLEDGE_VIEW_MAX_CAP) item_count = KNOWLEDGE_VIEW_MAX_CAP;
    for (int i = 0; i < item_count && count < cap; i++) {
        market_memory_t supply;
        if (!market_memory_from_knowledge_item(&npc->ship->knowledge.items[i],
                                               &supply)) {
            continue;
        }
        if (!supply.active) continue;
        if (supply.memory_kind != (uint8_t)MARKET_MEMORY_SUPPLY) continue;
        if (supply.action != (uint8_t)CONTRACT_TRACTOR) continue;
        if (supply.station_a >= MAX_STATIONS) continue;
        if (supply.station_a == npc->home_station) continue;
        if (supply.station_a == ct->station_index) continue;
        if (supply.commodity != (uint8_t)ct->commodity) continue;
        float confidence = (float)supply.confidence / 255.0f;
        float salience = (float)supply.salience / 255.0f;
        float stock = supply.quantity_hint > 0
            ? fminf(1.0f, (float)supply.quantity_hint / 8.0f)
            : 0.35f;
        float supply_weight = fmaxf(0.15f, confidence * salience * stock);
        count = npc_append_hauler_offer_for_source(
            w, npc, ship, offers, count, cap, ct, supply.station_a,
            demand_weight * supply_weight, &npc->ship->knowledge.items[i], &supply);
    }
    return count;
}

static contract_t *hauler_pickup_contract_from_market_memory(
    world_t *w, const npc_ship_t *npc,
    const market_memory_t *memory, const manifest_t *manifest) {
    if (!w || !npc || !memory || !manifest || !memory->active) return NULL;
    if (memory->memory_kind != (uint8_t)MARKET_MEMORY_DEMAND) return NULL;
    if (memory->action != (uint8_t)CONTRACT_TRACTOR) return NULL;
    if (memory->station_a >= MAX_STATIONS) return NULL;
    if (memory->commodity < COMMODITY_RAW_ORE_COUNT ||
        memory->commodity >= COMMODITY_COUNT) return NULL;

    contract_t *best = NULL;
    float best_price = 0.0f;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        contract_t *ct = &w->contracts[k];
        if (!ct->active) continue;
        if (ct->action != CONTRACT_TRACTOR) continue;
        if (ct->station_index != memory->station_a) continue;
        if ((uint8_t)ct->commodity != memory->commodity) continue;
        if (ct->quantity_needed <= 0.01f) continue;
        if (contract_fit_manifest_count(ct, manifest) <= 0) continue;
        if (!npc_contract_can_claim(w, npc, ct)) continue;
        float price = contract_price(ct);
        if (price > best_price) {
            best_price = price;
            best = ct;
        }
    }
    return best;
}

static contract_t *hauler_pickup_contract_for_delivery(
    world_t *w,
    const npc_ship_t *npc,
    int dest_station,
    commodity_t commodity,
    const manifest_t *manifest) {
    if (!w || !npc || !manifest) return NULL;
    if (dest_station < 0 || dest_station >= MAX_STATIONS) return NULL;
    if (commodity < COMMODITY_RAW_ORE_COUNT || commodity >= COMMODITY_COUNT)
        return NULL;
    contract_t *best = NULL;
    float best_price = 0.0f;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        contract_t *ct = &w->contracts[k];
        if (!ct->active) continue;
        if (ct->action != CONTRACT_TRACTOR) continue;
        if (ct->station_index != dest_station) continue;
        if (ct->commodity != commodity) continue;
        if (ct->quantity_needed <= 0.01f) continue;
        if (contract_fit_manifest_count(ct, manifest) <= 0) continue;
        if (!npc_contract_can_claim(w, npc, ct)) continue;
        float price = contract_price(ct);
        if (price > best_price) {
            best_price = price;
            best = ct;
        }
    }
    return best;
}

static int npc_append_hauler_market_candidates(
    const world_t *w,
    const npc_ship_t *npc,
    const ship_t *ship,
    npc_job_offer_t *offers,
    int count,
    int cap) {
    if (!w || !npc || !offers || count >= cap)
        return count;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS)
        return count;
    const station_t *home = &w->stations[npc->home_station];
    if (!station_is_hauler_logistics_node(home)) return count;

    ship_t haul_view = {0};
    if (ship) haul_view = *ship;
    else haul_view = *npc->ship;
    haul_view.hull_class = HULL_CLASS_HAULER;
    float carried = npc_finished_cargo_total(npc);
    float space = ship_bulk_capacity(&haul_view) - carried;
    if (space + 0.0001f < 1.0f) return count;

    uint8_t item_count = npc->ship->knowledge.count;
    if (item_count > KNOWLEDGE_VIEW_MAX_CAP) item_count = KNOWLEDGE_VIEW_MAX_CAP;
    for (int k = 0; k < item_count && count < cap; k++) {
        market_memory_t memory;
        if (!market_memory_from_knowledge_item(&npc->ship->knowledge.items[k],
                                               &memory)) {
            continue;
        }
        if (memory.memory_kind != (uint8_t)MARKET_MEMORY_DEMAND) continue;
        if (memory.action != (uint8_t)CONTRACT_TRACTOR) continue;
        if (memory.station_a >= MAX_STATIONS) continue;
        commodity_t c = (commodity_t)memory.commodity;
        if (!npc_finished_good(c)) continue;
        bool home_demand = (memory.station_a == npc->home_station);
        contract_t *ct = hauler_pickup_contract_from_market_memory(
            (world_t *)w, npc, &memory, &home->manifest);
        float confidence = (float)memory.confidence / 255.0f;
        float salience = (float)memory.salience / 255.0f;
        float memory_weight = fmaxf(0.15f, confidence * salience);
        if (!ct) {
            for (int i = 0; i < MAX_CONTRACTS && count < cap; i++) {
                contract_t *candidate = (contract_t *)&w->contracts[i];
                if (!candidate->active) continue;
                if (candidate->action != CONTRACT_TRACTOR) continue;
                if (candidate->station_index != memory.station_a) continue;
                if ((uint8_t)candidate->commodity != memory.commodity) continue;
                if (candidate->quantity_needed <= 0.01f) continue;
                count = npc_append_hauler_remote_supply_offers(
                    w, npc, ship, offers, count, cap, candidate, memory_weight,
                    &npc->ship->knowledge.items[k], &memory);
            }
            continue;
        }
        if (!home_demand) {
            if (npc_candidate_has_contract(offers, count, ct, npc->home_station))
                continue;
            count = npc_append_hauler_offer_for_source(
                w, npc, ship, offers, count, cap, ct, npc->home_station,
                memory_weight, &npc->ship->knowledge.items[k], &memory);
        }
        count = npc_append_hauler_remote_supply_offers(
            w, npc, ship, offers, count, cap, ct, memory_weight,
            &npc->ship->knowledge.items[k], &memory);
    }
    return count;
}

static int npc_collect_hauler_job_offers(const world_t *w,
                                         const npc_ship_t *npc,
                                         const ship_t *ship,
                                         npc_job_offer_t *offers,
                                         int cap) {
    int count = npc_append_hauler_contract_candidates(
        w, npc, ship, offers, cap);
    return npc_append_hauler_market_candidates(
        w, npc, ship, offers, count, cap);
}

static int npc_choose_hauler_job_offer(const world_t *w,
                                       const npc_ship_t *npc,
                                       const ship_t *ship,
                                       npc_job_offer_t *offers,
                                       int offer_count) {
    if (!w || !npc || !offers || offer_count <= 0) return -1;
    signal_contract_candidate_t candidates[NPC_HAULER_CANDIDATE_CAP];
    int candidate_count = offer_count < NPC_HAULER_CANDIDATE_CAP
        ? offer_count
        : NPC_HAULER_CANDIDATE_CAP;
    for (int i = 0; i < candidate_count; i++)
        candidates[i] = offers[i].contract_candidate;

    server_player_t shadow;
    ship_t shadow_ship;
    npc_contract_shadow_player(npc, ship, &shadow, &shadow_ship);
    int choice = signal_intelligence_choose_contract(
        w, &shadow, candidates, candidate_count);
    npc_contract_shadow_cleanup(&shadow);
    if (choice < 0 || choice >= candidate_count) return -1;
    return choice;
}

static bool npc_choose_hauler_offer(const world_t *w,
                                    const npc_ship_t *npc,
                                    const ship_t *ship,
                                    npc_job_offer_t *out) {
    if (!out) return false;
    npc_job_offer_t offers[NPC_HAULER_CANDIDATE_CAP];
    int offer_count = npc_collect_hauler_job_offers(w, npc, ship, offers,
                                                    NPC_HAULER_CANDIDATE_CAP);
    int choice = npc_choose_hauler_job_offer(w, npc, ship, offers, offer_count);
    if (choice < 0) return false;
    *out = offers[choice];
    return true;
}

static float npc_mining_assignment_score(const world_t *w, const npc_ship_t *npc) {
    if (!w || !npc) return 0.0f;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS) return 0.0f;
    const station_t *home = &w->stations[npc->home_station];
    if (!station_has_raw_ore_work(home)) return 0.0f;

    int loose = npc_find_loose_fragment(w, npc, 0.0f);
    if (loose >= 0) return 120.0f;

    int target = npc_find_mineable_asteroid(w, npc);
    if (target < 0) return 0.0f;
    const asteroid_t *a = &w->asteroids[target];
    float need = station_raw_ore_need_score(home, a->commodity);
    float dist = fmaxf(1.0f, v2_len(v2_sub(a->pos, npc->ship->pos)));
    float mining_rate = ship_hull_def(&(ship_t){ .hull_class = HULL_CLASS_MINER })->mining_rate;
    return (need * 95.0f) + (mining_rate * 0.4f) + (2000.0f / dist);
}

static bool npc_make_mining_job_offer(const world_t *w,
                                      const npc_ship_t *npc,
                                      npc_job_offer_t *offer) {
    if (!offer) return false;
    float raw_score = npc_mining_assignment_score(w, npc);
    if (raw_score <= 0.0f) return false;
    float hnn_resonance = 0.0f;
    market_memory_t best_hnn_memory = {0};
    if (w && npc && npc->home_station >= 0 && npc->home_station < MAX_STATIONS) {
        const station_t *home = &w->stations[npc->home_station];
        for (int c = 0; c < COMMODITY_RAW_ORE_COUNT; c++) {
            market_memory_t memory = {0};
            if (!market_memory_from_ore_pressure(home, npc->home_station,
                                                 (commodity_t)c, w->tick,
                                                 &memory)) {
                continue;
            }
            float r = npc_hnn_market_resonance_for_memory(
                npc, &memory, GOSSIP_HNN_JOB_MINE);
            if (r > hnn_resonance) {
                hnn_resonance = r;
                best_hnn_memory = memory;
            }
        }
    }
    float hnn_mult = 1.0f + hnn_resonance * 0.12f;
    npc_job_offer_init(offer, NPC_JOB_MINE, NPC_ROLE_MINER);
    offer->source_station = npc ? npc->home_station : -1;
    offer->dest_station = npc ? npc->home_station : -1;
    offer->value = raw_score;
    offer->score = npc_assignment_score_for_mine(raw_score * hnn_mult);
    offer->confidence *= hnn_mult;
    offer->diag_value = raw_score / fmaxf(raw_score + 80.0f, 1.0f);
    offer->diag_demand = 1.0f;
    offer->diag_supply = 0.0f;
    offer->diag_route = 1.0f;
    offer->diag_freshness = 1.0f;
    offer->diag_capability = 1.0f;
    offer->diag_proof = 0.0f;
    offer->diag_hologram = hnn_resonance;
    offer->reason = INSPECT_JOB_REASON_ORE_PRESSURE;
    if (hnn_resonance > 0.0f)
        (void)npc_job_offer_set_hnn_provenance(
            offer, w, npc, &best_hnn_memory, GOSSIP_HNN_JOB_MINE);
    return true;
}

static bool npc_make_tow_job_offer(const world_t *w,
                                   const npc_ship_t *npc,
                                   npc_job_offer_t *offer) {
    if (!w || !npc || !offer) return false;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS)
        return false;
    int sc_idx = find_loose_scaffold_for_tow(w, npc);
    if (sc_idx < 0) return false;
    const scaffold_t *sc = &w->scaffolds[sc_idx];
    int dest = find_destination_for_scaffold(w, sc->module_type,
                                             npc->home_station);
    if (dest < 0 || dest >= MAX_STATIONS) return false;
    float pickup_dist = v2_len(v2_sub(sc->pos, npc->ship->pos));
    float deliver_dist = v2_len(v2_sub(w->stations[dest].pos, sc->pos));
    uint64_t nonce = (uint64_t)MARKET_MEMORY_SCAFFOLD_PRESSURE
                   | ((uint64_t)(uint16_t)sc_idx << 8)
                   | ((uint64_t)(uint8_t)dest << 24)
                   | ((uint64_t)(uint8_t)sc->module_type << 32);
    market_memory_t hnn_memory = {0};
    float hnn_resonance = 0.0f;
    if (market_memory_from_scaffold_pressure(dest, sc->built_at_station,
                                             sc->module_type, w->tick,
                                             nonce, &hnn_memory)) {
        hnn_resonance = npc_hnn_market_resonance_for_memory(
            npc, &hnn_memory, GOSSIP_HNN_JOB_TOW);
    }
    float hnn_mult = 1.0f + hnn_resonance * 0.12f;
    npc_job_offer_init(offer, NPC_JOB_TOW, NPC_ROLE_HAULER);
    offer->source_station = npc->home_station;
    offer->dest_station = dest;
    offer->target_index = sc_idx;
    offer->value = 1.0f;
    offer->route_cost = pickup_dist + deliver_dist;
    offer->score = clampf((1.25f + 1200.0f / fmaxf(1200.0f, offer->route_cost)) *
                          hnn_mult,
                          0.0f, 1.75f);
    offer->confidence *= hnn_mult;
    offer->diag_value = 0.65f;
    offer->diag_demand = 1.0f;
    offer->diag_supply = 0.0f;
    offer->diag_route = 1200.0f / fmaxf(1200.0f, offer->route_cost);
    offer->diag_freshness = 1.0f;
    offer->diag_capability = 1.0f;
    offer->diag_proof = 0.0f;
    offer->diag_hologram = hnn_resonance;
    offer->reason = INSPECT_JOB_REASON_CONSTRUCTION_PLAN;
    if (hnn_resonance > 0.0f)
        (void)npc_job_offer_set_hnn_provenance(
            offer, w, npc, &hnn_memory, GOSSIP_HNN_JOB_TOW);
    return true;
}

static bool npc_make_scout_job_offer(const world_t *w,
                                     const npc_ship_t *npc,
                                     npc_job_offer_t *offer) {
    if (!w || !npc || !offer) return false;
    int best_contract = -1;
    int best_target = -1;
    float best_score = 0.0f;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        const contract_t *ct = &w->contracts[k];
        if (!ct->active || ct->action != CONTRACT_FRACTURE) continue;
        if (!npc_contract_can_claim(w, npc, ct)) continue;
        int idx = ct->target_index;
        if (idx < 0 || idx >= MAX_ASTEROIDS) continue;
        const asteroid_t *a = &w->asteroids[idx];
        if (!a->active) continue;
        if (!contract_asteroid_target_matches(ct, a)) continue;
        if (!mining_level_can_fracture_asteroid(npc->ship->mining_level, a)) continue;
        float dist = fmaxf(1.0f, v2_len(v2_sub(a->pos, npc->ship->pos)));
        float urgency = 1.0f + clampf(ct->age / 30.0f, 0.0f, 1.0f);
        float score = (contract_price(ct) * 2.0f * urgency) +
                      (1800.0f / dist);
        float hnn_resonance = npc_hnn_contract_resonance(
            npc, ct, GOSSIP_HNN_JOB_SCOUT);
        score *= 1.0f + hnn_resonance * 0.12f;
        if (score > best_score) {
            best_score = score;
            best_contract = k;
            best_target = idx;
        }
    }
    if (best_contract < 0 || best_target < 0) return false;
    const contract_t *ct = &w->contracts[best_contract];
    const asteroid_t *a = &w->asteroids[best_target];
    float dist = fmaxf(1.0f, v2_len(v2_sub(a->pos, npc->ship->pos)));
    float hnn_resonance = npc_hnn_contract_resonance(
        npc, ct, GOSSIP_HNN_JOB_SCOUT);
    float hnn_mult = 1.0f + hnn_resonance * 0.12f;
    npc_job_offer_init(offer, NPC_JOB_SCOUT, NPC_ROLE_MINER);
    offer->source_station = npc->home_station;
    offer->dest_station = ct->station_index < MAX_STATIONS
        ? (int)ct->station_index
        : npc->home_station;
    offer->target_index = best_target;
    offer->value = contract_price(ct);
    offer->confidence = 1.0f;
    offer->freshness = 1.0f;
    offer->route_cost = dist;
    offer->score = npc_assignment_score_for_support(best_score);
    offer->confidence *= hnn_mult;
    offer->diag_value = contract_price(ct) /
        fmaxf(contract_price(ct) + 40.0f, 1.0f);
    offer->diag_demand = 1.0f;
    offer->diag_supply = 0.0f;
    offer->diag_route = clampf(1800.0f / fmaxf(1800.0f, dist), 0.0f, 1.0f);
    offer->diag_freshness = 1.0f;
    offer->diag_capability = 1.0f;
    offer->diag_proof = contract_target_pub_is_set(ct) ? 1.0f : 0.35f;
    offer->diag_hologram = hnn_resonance;
    offer->reason = INSPECT_JOB_REASON_DISTRESS_SIGNAL;
    offer->contract = (contract_t *)ct;
    if (hnn_resonance > 0.0f) {
        contract_summary_t summary = contract_summary_make(ct);
        market_memory_t memory = {0};
        if (market_memory_from_contract_summary(&summary, &memory))
            (void)npc_job_offer_set_hnn_provenance(
                offer, w, npc, &memory, GOSSIP_HNN_JOB_SCOUT);
    }
    return true;
}

static bool npc_make_delivery_proof_job_offer(const world_t *w,
                                             const npc_ship_t *npc,
                                             const ship_t *ship,
                                             npc_job_offer_t *offer) {
    if (!w || !npc || !offer) return false;
    int best_contract = -1;
    int best_origin = -1;
    float best_score = 0.0f;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        const contract_t *ct = &w->contracts[k];
        if (!ct->active || ct->action != CONTRACT_DELIVERY) continue;
        if (!npc_contract_can_claim(w, npc, ct)) continue;
        if (ct->station_index >= MAX_STATIONS) continue;
        if (ct->target_index < 0 || ct->target_index >= MAX_STATIONS) continue;
        const station_t *origin = &w->stations[ct->target_index];
        if (!station_exists(origin)) continue;
        int stock = contract_fit_manifest_count(ct, &origin->manifest);
        if (stock <= 0) continue;
        float pickup_dist = npc->home_station == ct->target_index ? 0.0f :
            v2_len(v2_sub(origin->pos, w->stations[npc->home_station].pos));
        float delivery_dist = v2_len(v2_sub(w->stations[ct->station_index].pos,
                                            origin->pos));
        float dist = fmaxf(1.0f, pickup_dist + delivery_dist);
        float proof_mult = ct->proof_flags ? 1.25f : 1.0f;
        float hnn_resonance = npc_hnn_contract_resonance(
            npc, ct, GOSSIP_HNN_JOB_DELIVER_PROOF);
        float score = proof_mult * contract_price(ct) *
                      fminf(1.0f, (float)stock / 4.0f) +
                      (1200.0f / dist);
        score *= 1.0f + hnn_resonance * 0.12f;
        if (score > best_score) {
            best_score = score;
            best_contract = k;
            best_origin = ct->target_index;
        }
    }
    if (best_contract < 0 || best_origin < 0) return false;
    const contract_t *ct = &w->contracts[best_contract];
    const station_t *origin = &w->stations[best_origin];
    float carried = npc_finished_cargo_total(npc);
    ship_t haul_view = ship ? *ship : *npc->ship;
    haul_view.hull_class = HULL_CLASS_HAULER;
    float capacity = ship_bulk_capacity(&haul_view);
    if (capacity - carried < commodity_volume(ct->commodity)) return false;
    float pickup_dist = npc->home_station == best_origin ? 0.0f :
        v2_len(v2_sub(origin->pos, w->stations[npc->home_station].pos));
    float delivery_dist = v2_len(v2_sub(w->stations[ct->station_index].pos,
                                        origin->pos));
    float dist = fmaxf(1.0f, pickup_dist + delivery_dist);
    float hnn_resonance = npc_hnn_contract_resonance(
        npc, ct, GOSSIP_HNN_JOB_DELIVER_PROOF);
    float hnn_mult = 1.0f + hnn_resonance * 0.12f;
    npc_job_offer_init(offer, NPC_JOB_DELIVER_PROOF, NPC_ROLE_HAULER);
    offer->source_station = best_origin;
    offer->dest_station = ct->station_index;
    offer->commodity = ct->commodity;
    offer->value = contract_price(ct);
    offer->route_cost = dist;
    offer->score = npc_assignment_score_for_haul(
        contract_price(ct) * hnn_mult / fmaxf(1.0f, dist / 1000.0f));
    offer->confidence *= hnn_mult;
    offer->diag_value = contract_price(ct) /
        fmaxf(contract_price(ct) + 100.0f, 1.0f);
    offer->diag_demand = 1.0f;
    offer->diag_supply = 1.0f;
    offer->diag_route = clampf(1200.0f / fmaxf(1200.0f, dist), 0.0f, 1.0f);
    offer->diag_freshness = 1.0f;
    offer->diag_capability = capacity > 0.0f
        ? clampf((capacity - carried) / capacity, 0.0f, 1.0f)
        : 0.0f;
    offer->diag_proof = ct->proof_flags ? 1.0f : 0.65f;
    offer->diag_hologram = hnn_resonance;
    offer->reason = INSPECT_JOB_REASON_DELIVERY_PROOF;
    offer->contract = (contract_t *)ct;
    if (hnn_resonance > 0.0f) {
        contract_summary_t summary = contract_summary_make(ct);
        market_memory_t memory = {0};
        if (market_memory_from_contract_summary(&summary, &memory))
            (void)npc_job_offer_set_hnn_provenance(
                offer, w, npc, &memory, GOSSIP_HNN_JOB_DELIVER_PROOF);
    }
    return true;
}

static bool npc_make_repair_job_offer(const world_t *w,
                                      const npc_ship_t *npc,
                                      const ship_t *ship,
                                      npc_job_offer_t *offer) {
    if (!w || !npc || !offer) return false;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS)
        return false;
    const station_t *home = &w->stations[npc->home_station];
    if (!station_has_module(home, MODULE_DOCK)) return false;
    int kits = station_finished_count(home, COMMODITY_REPAIR_KIT);
    if (kits <= 0) return false;
    float max_h = npc_max_hull(npc);
    float cur_hull = ship ? ship->hull : npc->ship->hull;
    float missing = max_h - cur_hull;
    if (missing <= 0.5f) return false;
    float repairable = fminf((float)kits, missing);
    float kit_price = station_sell_price(home, COMMODITY_REPAIR_KIT);
    if (kit_price < 0.01f) kit_price = 1.0f;
    market_memory_t hnn_memory = {0};
    float hnn_resonance = 0.0f;
    if (market_memory_from_station_supply(home, npc->home_station,
                                          COMMODITY_REPAIR_KIT,
                                          w->tick, &hnn_memory)) {
        hnn_resonance = npc_hnn_market_resonance_for_memory(
            npc, &hnn_memory, GOSSIP_HNN_JOB_REPAIR);
    }
    float hnn_mult = 1.0f + hnn_resonance * 0.12f;
    npc_job_offer_init(offer, NPC_JOB_REPAIR, npc->role);
    offer->source_station = npc->home_station;
    offer->dest_station = npc->home_station;
    offer->commodity = COMMODITY_REPAIR_KIT;
    offer->value = repairable * kit_price;
    offer->score = npc_assignment_score_for_support((missing * 6.0f +
                                                     repairable * 10.0f) *
                                                    hnn_mult);
    offer->confidence *= hnn_mult;
    offer->diag_value = clampf(repairable / fmaxf(missing, 1.0f), 0.0f, 1.0f);
    offer->diag_demand = clampf(missing / fmaxf(max_h, 1.0f), 0.0f, 1.0f);
    offer->diag_supply = clampf((float)kits / fmaxf(missing, 1.0f), 0.0f, 1.0f);
    offer->diag_route = 1.0f;
    offer->diag_freshness = 1.0f;
    offer->diag_capability = 1.0f;
    offer->diag_proof = 0.0f;
    offer->diag_hologram = hnn_resonance;
    offer->reason = INSPECT_JOB_REASON_REPAIR_NEED;
    if (hnn_resonance > 0.0f)
        (void)npc_job_offer_set_hnn_provenance(
            offer, w, npc, &hnn_memory, GOSSIP_HNN_JOB_REPAIR);
    return true;
}

static ship_upgrade_t npc_preferred_upgrade(const npc_ship_t *npc,
                                            const ship_t *ship) {
    const ship_t *view = ship ? ship : (npc ? npc->ship : NULL);
    if (!npc || !view) return SHIP_UPGRADE_COUNT;

    if (npc->role == NPC_ROLE_HAULER) {
        if (!ship_upgrade_maxed(view, SHIP_UPGRADE_HOLD))
            return SHIP_UPGRADE_HOLD;
        if (!ship_upgrade_maxed(view, SHIP_UPGRADE_TRACTOR))
            return SHIP_UPGRADE_TRACTOR;
        if (!ship_upgrade_maxed(view, SHIP_UPGRADE_MINING))
            return SHIP_UPGRADE_MINING;
    } else {
        if (!ship_upgrade_maxed(view, SHIP_UPGRADE_MINING))
            return SHIP_UPGRADE_MINING;
        if (!ship_upgrade_maxed(view, SHIP_UPGRADE_TRACTOR))
            return SHIP_UPGRADE_TRACTOR;
        if (!ship_upgrade_maxed(view, SHIP_UPGRADE_HOLD))
            return SHIP_UPGRADE_HOLD;
    }
    return SHIP_UPGRADE_COUNT;
}

static commodity_t npc_upgrade_commodity(ship_upgrade_t upgrade) {
    if (upgrade == SHIP_UPGRADE_COUNT) return COMMODITY_COUNT;
    product_t product = upgrade_required_product(upgrade);
    if (product < PRODUCT_FRAME || product >= PRODUCT_COUNT)
        return COMMODITY_COUNT;
    return (commodity_t)(COMMODITY_FRAME + product);
}

static bool npc_refit_remote_source_available(const world_t *w,
                                              int home_station,
                                              commodity_t comm) {
    if (!w || home_station < 0 || home_station >= MAX_STATIONS)
        return false;
    if (comm < COMMODITY_RAW_ORE_COUNT || comm >= COMMODITY_COUNT)
        return false;
    for (int s = 0; s < MAX_STATIONS; s++) {
        if (s == home_station) continue;
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        if (station_finished_count(st, comm) > hauler_reserve_units())
            return true;
        if (station_produces(st, comm))
            return true;
    }
    return false;
}

static bool npc_home_has_refit_contract(const world_t *w,
                                        int home_station,
                                        commodity_t comm,
                                        int shortfall) {
    if (!w || shortfall <= 0) return false;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        const contract_t *ct = &w->contracts[k];
        if (!ct->active || ct->action != CONTRACT_TRACTOR) continue;
        if (starter_refit_work_order_matches(ct)) continue;
        if (ct->station_index != home_station) continue;
        if (ct->commodity != comm) continue;
        if (ct->quantity_needed <= 0.01f) continue;
        return true;
    }
    return false;
}

static bool npc_post_home_refit_contract(world_t *w,
                                         const npc_ship_t *npc,
                                         const ship_t *ship) {
    if (!w || !npc) return false;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS)
        return false;
    station_t *home = &w->stations[npc->home_station];
    if (!station_has_module(home, MODULE_DOCK)) return false;

    const ship_t *target = ship ? ship : npc->ship;
    ship_upgrade_t upgrade = npc_preferred_upgrade(npc, target);
    commodity_t comm = npc_upgrade_commodity(upgrade);
    if (comm == COMMODITY_COUNT) return false;

    int units_needed = (int)ceilf(upgrade_product_cost(target, upgrade));
    if (units_needed <= 0) return false;
    int home_stock = station_finished_count(home, comm);
    int shortfall = units_needed - home_stock;
    if (shortfall <= 0) return false;
    if (npc_home_has_refit_contract(w, npc->home_station, comm, shortfall))
        return false;
    if (!npc_refit_remote_source_available(w, npc->home_station, comm))
        return false;

    int free_slot = -1;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        if (contract_slot_available_for_post(
                &w->contracts[k])) {
            free_slot = k;
            break;
        }
    }
    if (free_slot < 0) return false;

    float price = station_sell_price(home, comm);
    if (price < 0.01f) price = home->base_price[comm];
    if (price < 0.01f) price = 1.0f;
    w->contracts[free_slot] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = (uint8_t)npc->home_station,
        .commodity = comm,
        .quantity_needed = (float)shortfall,
        .base_price = price * 1.20f,
        .target_index = -1,
        .claimed_by = -1,
    };
    SIM_LOG("[npc] worker posted refit import at %s: %d %s for upgrade %d\n",
            home->name, shortfall, commodity_short_name(comm), (int)upgrade);
    return true;
}

static bool npc_try_self_upgrade(world_t *w,
                                 int npc_slot,
                                 npc_ship_t *npc,
                                 ship_t *ship) {
    if (!w || !npc) return false;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS)
        return false;
    station_t *home = &w->stations[npc->home_station];
    if (!station_has_module(home, MODULE_DOCK)) return false;

    ship_t *target = ship ? ship : npc->ship;
    ship_upgrade_t upgrade = npc_preferred_upgrade(npc, target);
    if (upgrade == SHIP_UPGRADE_COUNT) return false;

    commodity_t comm = npc_upgrade_commodity(upgrade);
    if (comm == COMMODITY_COUNT) return false;
    int units_needed = (int)ceilf(upgrade_product_cost(target, upgrade));
    if (units_needed <= 0) return false;
    if (station_finished_count(home, comm) < units_needed) return false;

    float price = station_sell_price(home, comm);
    if (price < 0.01f) price = 1.0f;
    float credit_cost = (float)units_needed * price;
    if (!ledger_spend(home, npc->session_token, credit_cost, target))
        return false;

    int drained = station_finished_drain(home, comm, units_needed);
    if (drained < units_needed) {
        ledger_earn(home, npc->session_token, credit_cost);
        return false;
    }

    switch (upgrade) {
    case SHIP_UPGRADE_MINING:  target->mining_level++;  break;
    case SHIP_UPGRADE_HOLD:    target->hold_level++;    break;
    case SHIP_UPGRADE_TRACTOR: target->tractor_level++; break;
    default: break;
    }

    npc->ship->mining_level = target->mining_level;
    npc->ship->hold_level = target->hold_level;
    npc->ship->tractor_level = target->tractor_level;
    npc->ship->hull = target->hull;
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = HAULER_DOCK_TIME;
    npc->input = (input_intent_t){0};
    *nav_npc_path(npc_slot) = (nav_path_t){0};
    refresh_npc_character_registration(w, npc_slot);
    SIM_LOG("[npc] worker %d upgraded %d to level %d at %s (%.0f cr)\n",
            npc_slot, (int)upgrade, ship_upgrade_level(target, upgrade),
            home->name, credit_cost);
    return true;
}

static int npc_next_gossip_station(const world_t *w, int home_station) {
    if (!w || home_station < 0 || home_station >= MAX_STATIONS) return -1;
    for (int step = 1; step < MAX_STATIONS; step++) {
        int idx = (home_station + step) % MAX_STATIONS;
        if (idx == home_station) continue;
        if (station_is_active(&w->stations[idx])) return idx;
    }
    return -1;
}

static bool npc_make_gossip_courier_job_offer(const world_t *w,
                                              const npc_ship_t *npc,
                                              npc_job_offer_t *offer) {
    if (!w || !npc || !offer) return false;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS)
        return false;
    if (!station_is_active(&w->stations[npc->home_station])) return false;
    if (npc_finished_cargo_total(npc) > 0.01f) return false;
    if (npc_towed_fragment_index(npc) >= 0 || npc->ship->towed_scaffold >= 0) return false;

    int dest = npc_next_gossip_station(w, npc->home_station);
    if (dest < 0) return false;
    float dist = fmaxf(1.0f, v2_len(v2_sub(w->stations[dest].pos,
                                           npc->ship->pos)));
    float pressure = (float)knowledge_view_contract_count(
                         &npc->ship->knowledge) * 0.03f +
                     (float)npc->ship->knowledge.count * 0.015f;

    npc_job_offer_init(offer, NPC_JOB_HAUL, NPC_ROLE_HAULER);
    offer->source_station = npc->home_station;
    offer->dest_station = dest;
    offer->commodity = COMMODITY_COUNT;
    offer->value = 0.10f + fminf(0.20f, pressure);
    offer->confidence = (pressure > 0.0f) ? 0.55f : 0.35f;
    offer->freshness = (pressure > 0.0f) ? 0.65f : 0.45f;
    offer->route_cost = dist;
    offer->score = npc_assignment_score_for_support(offer->value * 2.0f);
    offer->diag_value = offer->value;
    offer->diag_demand = (pressure > 0.0f) ? 0.20f : 0.08f;
    offer->diag_route = 1.0f / fmaxf(1.0f, dist / 2200.0f);
    offer->diag_freshness = offer->freshness;
    offer->diag_capability = 0.45f;
    offer->reason = INSPECT_JOB_REASON_GOSSIP_COURIER;
    return true;
}

static signal_npc_worker_option_t npc_worker_import_option_for_commodity(commodity_t comm) {
    switch (comm) {
    case COMMODITY_FRAME: return SIGNAL_NPC_WORKER_OPTION_IMPORT_FRAME;
    case COMMODITY_LASER_MODULE: return SIGNAL_NPC_WORKER_OPTION_IMPORT_LASER;
    case COMMODITY_TRACTOR_MODULE: return SIGNAL_NPC_WORKER_OPTION_IMPORT_TRACTOR;
    default: return SIGNAL_NPC_WORKER_OPTION_WAIT;
    }
}

static const char *npc_worker_role_name(npc_role_t role) {
    switch (role) {
    case NPC_ROLE_MINER: return "miner";
    case NPC_ROLE_HAULER: return "hauler";
    case NPC_ROLE_TOW: return "tow";
    default: return "worker";
    }
}

static signal_npc_worker_option_t npc_worker_option_for_offer(
    const npc_job_offer_t *offer) {
    if (!offer) return SIGNAL_NPC_WORKER_OPTION_WAIT;
    if (offer->kind == NPC_JOB_MINE)
        return SIGNAL_NPC_WORKER_OPTION_MINE_HOME;
    if (offer->kind == NPC_JOB_HAUL &&
        offer->reason == INSPECT_JOB_REASON_GOSSIP_COURIER)
        return SIGNAL_NPC_WORKER_OPTION_GOSSIP_COURIER;
    if (offer->kind == NPC_JOB_HAUL)
        return SIGNAL_NPC_WORKER_OPTION_HAUL_CONTRACT;
    return SIGNAL_NPC_WORKER_OPTION_WAIT;
}

typedef enum {
    NPC_WORKER_BRAIN_MODE_SHADOW = 0,
    NPC_WORKER_BRAIN_MODE_MIXED,
    NPC_WORKER_BRAIN_MODE_ACTIVE,
} npc_worker_brain_mode_t;

static npc_worker_brain_mode_t npc_worker_brain_mode(void) {
    static int initialized = 0;
    static npc_worker_brain_mode_t mode = NPC_WORKER_BRAIN_MODE_SHADOW;
    if (initialized) return mode;
    initialized = 1;
    const char *name = getenv("SIGNAL_NPC_WORKER_BRAIN_MODE");
    if (!name || name[0] == '\0' || strcmp(name, "shadow") == 0) {
        mode = NPC_WORKER_BRAIN_MODE_SHADOW;
    } else if (strcmp(name, "mixed") == 0) {
        mode = NPC_WORKER_BRAIN_MODE_MIXED;
    } else if (strcmp(name, "active") == 0) {
        mode = NPC_WORKER_BRAIN_MODE_ACTIVE;
    } else {
        fprintf(stderr, "[WARN] invalid SIGNAL_NPC_WORKER_BRAIN_MODE=%s "
                        "(use shadow, mixed, or active); using shadow\n",
                name);
        mode = NPC_WORKER_BRAIN_MODE_SHADOW;
    }
    return mode;
}

static const char *npc_worker_brain_mode_name(npc_worker_brain_mode_t mode) {
    switch (mode) {
    case NPC_WORKER_BRAIN_MODE_MIXED: return "mixed";
    case NPC_WORKER_BRAIN_MODE_ACTIVE: return "active";
    case NPC_WORKER_BRAIN_MODE_SHADOW:
    default: return "shadow";
    }
}

static double npc_worker_activation_margin_threshold(void) {
    static int initialized = 0;
    static double threshold = 1.0;
    if (initialized) return threshold;
    initialized = 1;
    const char *raw = getenv("SIGNAL_NPC_WORKER_BRAIN_MARGIN");
    if (raw && raw[0] != '\0') {
        char *end = NULL;
        double parsed = strtod(raw, &end);
        if (end != raw && *end == '\0' && isfinite(parsed) && parsed >= 0.0)
            threshold = parsed;
        else
            fprintf(stderr, "[WARN] invalid SIGNAL_NPC_WORKER_BRAIN_MARGIN=%s; "
                            "using %.3f\n",
                    raw, threshold);
    }
    return threshold;
}

static FILE *npc_worker_trace_file(void) {
    static int initialized = 0;
    static FILE *fp = NULL;
    if (initialized) return fp;
    initialized = 1;
    const char *path = getenv("SIGNAL_NPC_WORKER_TRACE");
    if (!path || path[0] == '\0') return NULL;
    fp = fopen(path, "ab");
    if (!fp) {
        fprintf(stderr, "[WARN] failed to open SIGNAL_NPC_WORKER_TRACE=%s\n",
                path);
    }
    return fp;
}

static void npc_worker_write_trace(
    const world_t *w,
    int npc_slot,
    const npc_ship_t *npc,
    const signal_npc_worker_candidate_t *candidates,
    const double *scores,
    int count,
    int selected,
    signal_npc_worker_option_t heuristic_option,
    npc_worker_brain_mode_t mode,
    double margin,
    const signal_intelligence_decision_reason_t *reason,
    bool activated) {
    FILE *fp = npc_worker_trace_file();
    if (!fp || !w || !npc || !candidates || !scores || count <= 0) return;
    fprintf(fp,
            "{\"schema\":\"" SIGNAL_NPC_WORKER_TRACE_SCHEMA "\","
            "\"tick\":%u,\"time\":%.3f,\"npc_slot\":%d,"
            "\"home_station\":%d,\"role\":\"%s\","
            SIGNAL_NPC_WORKER_TRACE_PUBLIC_IDENTITY_JSON
            "\"heuristic_option\":\"%s\",\"neural_option\":\"%s\","
            "\"selected_index\":%d,\"candidate_count\":%d,"
            "\"mode\":\"%s\",\"margin\":%.9g,\"activated\":%s,"
            "\"decision_reason\":{"
            "\"selected_score\":%.9g,"
            "\"teacher_score\":%.9g,"
            "\"neural_score\":%.9g,"
            "\"hologram_resonance\":%.9g,"
            "\"source_memory\":%.9g,"
            "\"proof_memory\":%.9g,"
            "\"route_success\":%.9g,"
            "\"route_risk\":%.9g,"
            "\"trust_bias\":%.9g,"
            "\"source_memory_id\":%llu,"
            "\"flags\":%u},"
            "\"candidates\":[",
            w->tick, w->time, npc_slot, npc->home_station,
            npc_worker_role_name(npc->role),
            signal_intelligence_npc_worker_option_name(heuristic_option),
            selected >= 0 && selected < count
                ? signal_intelligence_npc_worker_option_name(candidates[selected].option)
                : "none",
            selected, count,
            npc_worker_brain_mode_name(mode),
            margin,
            activated ? "true" : "false",
            reason ? (double)reason->selected_score : 0.0,
            reason ? (double)reason->teacher_score : 0.0,
            reason ? (double)reason->neural_score : 0.0,
            reason ? (double)reason->hologram_resonance : 0.0,
            reason ? (double)reason->source_memory : 0.0,
            reason ? (double)reason->proof_memory : 0.0,
            reason ? (double)reason->route_success : 0.0,
            reason ? (double)reason->route_risk : 0.0,
            reason ? (double)reason->trust_bias : 0.0,
            (unsigned long long)(reason ? reason->source_memory_id : 0ull),
            reason ? (unsigned)reason->flags : 0u);
    for (int i = 0; i < count; i++) {
        const signal_npc_worker_candidate_t *c = &candidates[i];
        if (i > 0) fprintf(fp, ",");
        fprintf(fp,
                "{\"option\":\"%s\",\"score\":%.9g,"
                "\"teacher_score\":%.9g,\"legal\":%s,\"travel\":%s,"
                "\"self_upgrade\":%s,\"import_module\":%s,"
                "\"policy_screening\":%s,\"black_market_station\":%s,"
                "\"contraband_opportunity\":%s,"
                "\"frontier_supply\":%s,\"escort\":%s,\"patrol\":%s,"
                "\"risky_profit\":%s,"
                "\"frontier_pressure\":%.3f,"
                "\"route_success_memory\":%.3f,"
                "\"route_danger_memory\":%.3f,"
                "\"route_proof_memory\":%.3f,"
                "\"hologram_resonance\":%.3f,"
                "\"source_memory\":%.3f,"
                "\"provenance_pressure\":%.3f,"
                "\"trust_bias\":%.3f,"
                "\"black_market_acceptance\":%.3f,"
                "\"escort_bonus\":%.3f,\"convoy_bonus\":%.3f,"
                "\"contract_value\":%.3f,\"credit_delta\":%.3f,"
                "\"refit_progress\":%.3f}",
                signal_intelligence_npc_worker_option_name(c->option),
                scores[i],
                c->teacher_score,
                c->legal ? "true" : "false",
                c->travel ? "true" : "false",
                c->self_upgrade ? "true" : "false",
                c->import_module ? "true" : "false",
                c->policy_screening ? "true" : "false",
                c->black_market_station ? "true" : "false",
                c->contraband_opportunity ? "true" : "false",
                c->frontier_supply ? "true" : "false",
                c->escort ? "true" : "false",
                c->patrol ? "true" : "false",
                c->risky_profit ? "true" : "false",
                c->frontier_pressure,
                c->route_success_memory,
                c->route_danger_memory,
                c->route_proof_memory,
                c->hologram_resonance,
                c->source_memory,
                c->provenance_pressure,
                c->trust_bias,
                c->black_market_acceptance,
                c->escort_bonus,
                c->convoy_bonus,
                c->contract_value,
                c->credit_delta,
                c->refit_progress);
    }
    fprintf(fp, "]}\n");
    fflush(fp);
}

static float npc_worker_remote_refit_stock(const world_t *w,
                                           int home_station,
                                           commodity_t comm) {
    if (!w || home_station < 0 || home_station >= MAX_STATIONS)
        return 0.0f;
    if (comm < COMMODITY_RAW_ORE_COUNT || comm >= COMMODITY_COUNT)
        return 0.0f;
    float stock = 0.0f;
    for (int s = 0; s < MAX_STATIONS; s++) {
        if (s == home_station) continue;
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        int count = station_finished_count(st, comm);
        if (count > hauler_reserve_units())
            stock += (float)(count - hauler_reserve_units());
    }
    return stock;
}

static float npc_worker_persona_byte(const npc_ship_t *npc, int idx) {
    if (!npc || idx < 0 || idx >= 8) return 0.5f;
    return (float)npc->session_token[idx] / 255.0f;
}

static float npc_worker_frontier_pressure(const world_t *w, int station_idx) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS) return 0.0f;
    const station_t *st = &w->stations[station_idx];
    if (!station_is_active(st)) return 0.0f;

    float pressure = 0.0f;
    station_construction_need_t need;
    if (station_construction_material_need(st, &need)) {
        pressure += clampf(need.remaining / fmaxf(1.0f, need.required),
                           0.0f, 1.0f) * 0.65f;
    }
    if (st->placement_plan_count > 0)
        pressure += clampf((float)st->placement_plan_count / 4.0f,
                           0.0f, 1.0f) * 0.45f;
    if (st->pending_scaffold_count > 0)
        pressure += clampf((float)st->pending_scaffold_count / 4.0f,
                           0.0f, 1.0f) * 0.30f;
    if (st->planned) pressure += 0.20f;
    station_demand_t demand = station_top_demand(st);
    if (demand.severity > 0.0f)
        pressure += clampf(demand.severity, 0.0f, 1.0f) * 0.25f;
    return clampf(pressure, 0.0f, 1.0f);
}

static void npc_worker_fill_route_memory(signal_npc_worker_candidate_t *c,
                                         const npc_ship_t *npc,
                                         int source_station,
                                         int dest_station,
                                         commodity_t commodity) {
    if (!c || !npc) return;
    if (source_station < 0 || dest_station < 0) return;
    float success = 0.0f;
    float danger = 0.0f;
    float proof = 0.0f;
    npc_route_memory_factors(npc, source_station, dest_station, commodity,
                             &success, &danger, &proof);
    c->route_success_memory = success;
    c->route_danger_memory = danger;
    c->route_proof_memory = proof;
    c->provenance_pressure = proof;
    c->escort_bonus = danger * (0.35f + 0.35f * c->persona_risk);
    c->convoy_bonus = fmaxf(success, proof) * 0.35f;
}

static signal_npc_worker_candidate_t npc_worker_base_candidate(
    const world_t *w,
    const npc_ship_t *npc,
    const ship_t *ship,
    const npc_job_offer_t *haul_offer,
    bool has_mine) {
    signal_npc_worker_candidate_t c;
    memset(&c, 0, sizeof(c));
    c.option = SIGNAL_NPC_WORKER_OPTION_WAIT;
    c.role = npc ? npc->role : NPC_ROLE_MINER;
    c.home_station = npc ? npc->home_station : -1;
    c.persona_risk = npc_worker_persona_byte(npc, 1);
    c.persona_growth = npc_worker_persona_byte(npc, 3);
    c.persona_patience = npc_worker_persona_byte(npc, 5);
    const ship_t *view = ship ? ship : (npc ? npc->ship : NULL);
    if (view) {
        c.mining_level = view->mining_level;
        c.hold_level = view->hold_level;
        c.tractor_level = view->tractor_level;
    }
    ship_upgrade_t upgrade = npc_preferred_upgrade(npc, view);
    c.desired_upgrade = (int)upgrade;
    c.desired_commodity = npc_upgrade_commodity(upgrade);
    if (w && npc && c.home_station >= 0 && c.home_station < MAX_STATIONS) {
        const station_t *home = &w->stations[c.home_station];
        c.home_balance = ledger_balance(home, npc->session_token);
        c.home_has_dock = station_has_module(home, MODULE_DOCK);
        c.home_has_shipyard = station_has_module(home, MODULE_SHIPYARD);
        c.home_has_furnace = station_has_module(home, MODULE_FURNACE);
        c.home_has_frame_press = station_has_module(home, MODULE_FRAME_PRESS);
        c.home_has_laser_fab = station_has_module(home, MODULE_LASER_FAB);
        c.home_has_tractor_fab = station_has_module(home, MODULE_TRACTOR_FAB);
        c.frontier_pressure = npc_worker_frontier_pressure(w, c.home_station);
        c.policy_screening = cargo_legality_station_screens(home, c.home_station);
        c.black_market_station =
            cargo_legality_station_tolerates_contraband(home, c.home_station);
        c.black_market_acceptance = c.black_market_station ? 1.0f : 0.0f;
        if (c.desired_commodity != COMMODITY_COUNT) {
            c.home_refit_stock =
                (float)station_finished_count(home, c.desired_commodity);
            c.remote_refit_stock =
                npc_worker_remote_refit_stock(w, c.home_station, c.desired_commodity);
        }
    }
    if (view && upgrade != SHIP_UPGRADE_COUNT) {
        c.desired_units = (int)ceilf(upgrade_product_cost(view, upgrade));
        if (c.desired_units < 0) c.desired_units = 0;
        float price = 1.0f;
        if (w && c.home_station >= 0 && c.home_station < MAX_STATIONS &&
            c.desired_commodity != COMMODITY_COUNT) {
            price = station_sell_price(&w->stations[c.home_station],
                                       c.desired_commodity);
            if (price < 0.01f) price = 1.0f;
        }
        c.refit_cost = (float)c.desired_units * price;
    }
    if (haul_offer) {
        c.best_contract_value = haul_offer->value;
        c.best_contract_dest = haul_offer->dest_station;
        c.best_contract_commodity = haul_offer->commodity;
        c.route_km = haul_offer->route_cost / 1000.0f;
        if (w && haul_offer->source_station >= 0 &&
            haul_offer->source_station < MAX_STATIONS &&
            haul_offer->commodity < COMMODITY_COUNT) {
            c.best_contract_stock =
                (float)station_finished_count(&w->stations[haul_offer->source_station],
                                              haul_offer->commodity);
        }
    } else {
        c.best_contract_dest = -1;
        c.best_contract_commodity = COMMODITY_COUNT;
    }
    if (haul_offer) {
        npc_worker_fill_route_memory(&c, npc, haul_offer->source_station,
                                     haul_offer->dest_station,
                                     haul_offer->commodity);
        c.hologram_resonance = haul_offer->diag_hologram;
        c.source_memory = haul_offer->confidence;
        c.trust_bias = fmaxf(0.0f, haul_offer->diag_proof -
                                   c.route_danger_memory);
        if (w && haul_offer->dest_station >= 0 &&
            haul_offer->dest_station < MAX_STATIONS) {
            const station_t *dest = &w->stations[haul_offer->dest_station];
            if (station_is_hauler_logistics_node(dest) &&
                cargo_legality_station_tolerates_contraband(
                    dest, haul_offer->dest_station)) {
                c.black_market_acceptance =
                    fmaxf(c.black_market_acceptance, 0.75f);
                c.contraband_opportunity = true;
            }
        }
    }
    c.mine_pressure = has_mine;
    c.legal = true;
    return c;
}

static double npc_worker_selected_margin(const double *scores,
                                         int count,
                                         int selected) {
    if (!scores || count <= 0 || selected < 0 || selected >= count) return 0.0;
    double second = -1.0e300;
    for (int i = 0; i < count; i++) {
        if (i == selected) continue;
        if (scores[i] > second) second = scores[i];
    }
    if (second < -1.0e200) return 0.0;
    return scores[selected] - second;
}

static bool npc_worker_score_assignment(world_t *w,
                                        int npc_slot,
                                        npc_ship_t *npc,
                                        ship_t *ship,
                                        const npc_job_offer_t *haul_offer,
                                        const npc_job_offer_t *mine_offer,
                                        bool has_mine,
                                        const npc_job_offer_t *courier_offer,
                                        bool has_courier,
                                        const npc_job_offer_t *best) {
    bool trace_enabled = npc_worker_trace_file() != NULL;
    if (!signal_intelligence_npc_worker_loaded() && !trace_enabled) return false;

    signal_npc_worker_candidate_t candidates[SIGNAL_NPC_WORKER_OPTION_COUNT];
    double scores[SIGNAL_NPC_WORKER_OPTION_COUNT] = {0.0};
    int count = 0;
    signal_npc_worker_candidate_t base =
        npc_worker_base_candidate(w, npc, ship, haul_offer, has_mine);

    candidates[count] = base;
    candidates[count].option = SIGNAL_NPC_WORKER_OPTION_WAIT;
    candidates[count].teacher_score = 0.0f;
    count++;

    if (has_mine && mine_offer) {
        candidates[count] = base;
        candidates[count].option = SIGNAL_NPC_WORKER_OPTION_MINE_HOME;
        candidates[count].role = NPC_ROLE_MINER;
        candidates[count].travel = true;
        candidates[count].credit_delta = mine_offer->value;
        candidates[count].contract_value = mine_offer->value;
        candidates[count].teacher_score = mine_offer->score;
        count++;
    }

    if (haul_offer) {
        candidates[count] = base;
        candidates[count].option = SIGNAL_NPC_WORKER_OPTION_HAUL_CONTRACT;
        candidates[count].role = NPC_ROLE_HAULER;
        candidates[count].travel = true;
        candidates[count].credit_delta = haul_offer->value;
        candidates[count].contract_value = haul_offer->value;
        candidates[count].cargo_moved = haul_offer->contract_candidate.quantity_needed;
        candidates[count].teacher_score = haul_offer->score;
        count++;
    }

    if (has_courier && courier_offer) {
        candidates[count] = base;
        candidates[count].option = SIGNAL_NPC_WORKER_OPTION_GOSSIP_COURIER;
        candidates[count].role = NPC_ROLE_HAULER;
        candidates[count].travel = true;
        candidates[count].route_km = courier_offer->route_cost / 1000.0f;
        candidates[count].contract_value = courier_offer->value;
        candidates[count].teacher_score = courier_offer->score;
        npc_worker_fill_route_memory(&candidates[count], npc,
                                     courier_offer->source_station,
                                     courier_offer->dest_station,
                                     courier_offer->commodity);
        candidates[count].hologram_resonance = courier_offer->diag_hologram;
        candidates[count].source_memory = courier_offer->confidence;
        candidates[count].trust_bias = fmaxf(
            0.0f, courier_offer->diag_proof -
                      candidates[count].route_danger_memory);
        count++;
    }

    if (base.desired_commodity != COMMODITY_COUNT && base.desired_units > 0) {
        if (base.home_refit_stock >= (float)base.desired_units &&
            base.home_balance + 0.01f >= base.refit_cost) {
            candidates[count] = base;
            candidates[count].option = SIGNAL_NPC_WORKER_OPTION_SELF_REFIT_HOME;
            candidates[count].self_upgrade = true;
            candidates[count].credit_delta = -base.refit_cost;
            candidates[count].refit_progress = 1.0f;
            candidates[count].teacher_score = 1.0f;
            count++;
        } else if (base.remote_refit_stock > 0.0f) {
            signal_npc_worker_option_t import_option =
                npc_worker_import_option_for_commodity(base.desired_commodity);
            if (import_option != SIGNAL_NPC_WORKER_OPTION_WAIT) {
                candidates[count] = base;
                candidates[count].option = import_option;
                candidates[count].role = NPC_ROLE_HAULER;
                candidates[count].travel = true;
                candidates[count].import_module = true;
                candidates[count].refit_progress =
                    fminf(1.0f, base.remote_refit_stock /
                                fmaxf(1.0f, (float)base.desired_units));
                candidates[count].teacher_score = 0.75f;
                count++;
            }
        }
    }

    if (base.frontier_pressure > 0.05f) {
        candidates[count] = base;
        candidates[count].option = SIGNAL_NPC_WORKER_OPTION_SUPPLY_FRONTIER;
        candidates[count].role = NPC_ROLE_HAULER;
        candidates[count].travel = true;
        candidates[count].frontier_supply = true;
        candidates[count].credit_delta = 120.0f + base.frontier_pressure * 380.0f;
        candidates[count].contract_value = candidates[count].credit_delta;
        candidates[count].cargo_moved =
            fmaxf(1.0f, base.frontier_pressure * 8.0f);
        candidates[count].teacher_score =
            0.35f + base.frontier_pressure * (1.10f + base.persona_growth * 0.35f);
        count++;
    }

    if (haul_offer && base.route_danger_memory > 0.03f) {
        candidates[count] = base;
        candidates[count].option = SIGNAL_NPC_WORKER_OPTION_ESCORT_CONVOY;
        candidates[count].role = NPC_ROLE_HAULER;
        candidates[count].travel = true;
        candidates[count].escort = true;
        candidates[count].contract_value = haul_offer->value;
        candidates[count].credit_delta =
            haul_offer->value * (0.20f + base.route_danger_memory * 0.45f);
        candidates[count].teacher_score =
            0.22f + base.route_danger_memory * (0.90f + base.persona_risk * 0.45f);
        count++;
    }

    if (base.route_danger_memory > 0.08f) {
        candidates[count] = base;
        candidates[count].option = SIGNAL_NPC_WORKER_OPTION_PATROL_ROUTE;
        candidates[count].role = NPC_ROLE_HAULER;
        candidates[count].travel = true;
        candidates[count].patrol = true;
        candidates[count].credit_delta =
            60.0f + base.route_danger_memory * 260.0f;
        candidates[count].contract_value = candidates[count].credit_delta;
        candidates[count].teacher_score =
            0.18f + base.route_danger_memory * (0.80f + base.persona_patience * 0.25f);
        count++;
    }

    if (base.black_market_acceptance > 0.0f || base.contraband_opportunity) {
        candidates[count] = base;
        candidates[count].option = SIGNAL_NPC_WORKER_OPTION_TAKE_RISKY_PROFIT;
        candidates[count].role = NPC_ROLE_HAULER;
        candidates[count].travel = true;
        candidates[count].risky_profit = true;
        candidates[count].contract_value =
            haul_offer ? haul_offer->value * 1.25f : 160.0f;
        candidates[count].credit_delta = candidates[count].contract_value;
        candidates[count].teacher_score =
            0.28f + base.black_market_acceptance * (0.85f + base.persona_risk * 0.45f);
        count++;
    }

    signal_intelligence_decision_reason_t reason;
    int selected = signal_intelligence_choose_npc_worker_with_scores_and_reason(
        candidates, count, scores, SIGNAL_NPC_WORKER_OPTION_COUNT, &reason);
    double margin = npc_worker_selected_margin(scores, count, selected);
    npc_worker_brain_mode_t mode = npc_worker_brain_mode();
    bool activated = false;
    if (selected >= 0 && selected < count &&
        signal_intelligence_npc_worker_loaded() &&
        mode != NPC_WORKER_BRAIN_MODE_SHADOW &&
        candidates[selected].option == SIGNAL_NPC_WORKER_OPTION_SELF_REFIT_HOME &&
        margin + 1.0e-9 >= npc_worker_activation_margin_threshold()) {
        activated = npc_try_self_upgrade(w, npc_slot, npc, ship);
    } else if (selected >= 0 && selected < count &&
               signal_intelligence_npc_worker_loaded() &&
               mode != NPC_WORKER_BRAIN_MODE_SHADOW &&
               (candidates[selected].option == SIGNAL_NPC_WORKER_OPTION_ESCORT_CONVOY ||
                candidates[selected].option == SIGNAL_NPC_WORKER_OPTION_PATROL_ROUTE) &&
               margin + 1.0e-9 >= npc_worker_activation_margin_threshold()) {
        bool escort =
            candidates[selected].option == SIGNAL_NPC_WORKER_OPTION_ESCORT_CONVOY;
        activated = npc_activate_route_support(w, npc_slot, npc,
                                               haul_offer, escort);
    }
    npc_worker_write_trace(w, npc_slot, npc, candidates, scores, count,
                           selected, npc_worker_option_for_offer(best),
                           mode, margin, &reason, activated);
    return activated;
}

static bool npc_can_reassign(const npc_ship_t *npc) {
    if (!npc || !npc->active) return false;
    /* Combined brain: a connectome fly cannot be flown by a second
     * controller, but it CAN still be re-assigned -- the strategic
     * planner picks the job and the connectome executes the flight.
     * Off unless SIGNAL_CONNECTOME_STRATEGY=1 and the adapter loaded. */
    if (npc->brain_mode != SERVER_BRAIN_MODE_NEURAL_FLIGHT &&
        !(npc->brain_mode == SERVER_BRAIN_MODE_CONNECTOME &&
          signal_connectome_strategy_enabled()))
        return false;
    if (npc->role != NPC_ROLE_MINER &&
        npc->role != NPC_ROLE_HAULER &&
        npc->role != NPC_ROLE_TOW) return false;
    if (npc->state != NPC_STATE_DOCKED && npc->state != NPC_STATE_IDLE) return false;
    if (npc_towed_fragment_index(npc) >= 0 || npc->ship->towed_scaffold >= 0) return false;
    if (npc_finished_cargo_total(npc) > 0.01f) return false;
    return true;
}

static int npc_hauler_load_from_source(world_t *w,
                                       int npc_slot,
                                       npc_ship_t *npc,
                                       ship_t *hauler_ship,
                                       int source_station,
                                       int dest_station,
                                       commodity_t commodity,
                                       contract_t *selected_contract);

static bool npc_delivery_contract_is_source(const contract_t *ct,
                                            int source_station,
                                            int dest_station,
                                            commodity_t commodity) {
    return ct && ct->active &&
           ct->action == CONTRACT_DELIVERY &&
           ct->target_index == source_station &&
           ct->station_index == dest_station &&
           ct->commodity == commodity;
}

static int npc_delivery_contract_index_for_route(world_t *w,
                                                 const npc_ship_t *npc,
                                                 int source_station,
                                                 int dest_station,
                                                 commodity_t commodity,
                                                 contract_t **out_contract) {
    if (out_contract) *out_contract = NULL;
    if (!w || !npc) return -1;
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        contract_t *ct = &w->contracts[i];
        if (!npc_delivery_contract_is_source(ct, source_station,
                                             dest_station, commodity)) {
            continue;
        }
        if (source_station < 0 || source_station >= MAX_STATIONS) continue;
        if (contract_fit_manifest_count(ct,
                &w->stations[source_station].manifest) <= 0) {
            continue;
        }
        if (!npc_contract_can_claim(w, npc, ct))
            continue;
        if (out_contract) *out_contract = ct;
        return i;
    }
    return -1;
}

static delivery_shipment_t *npc_delivery_active_for_contract(world_t *w,
                                                             const npc_ship_t *npc,
                                                             int npc_slot,
                                                             int contract_index) {
    if (!w || !npc || contract_index < 0) return NULL;
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        delivery_shipment_t *shipment = &w->delivery_shipments[i];
        if (!shipment->active) continue;
        if (!delivery_ownership_matches_npc(
                shipment, w, npc_slot)) {
            continue;
        }
        if (shipment->contract_index != (uint8_t)contract_index) continue;
        if (shipment->status == DELIVERY_SHIPMENT_CLEARED ||
            shipment->status == DELIVERY_SHIPMENT_DEFAULTED) {
            continue;
        }
        return shipment;
    }
    return NULL;
}

static int npc_delivery_available_shipment_slot(const world_t *w) {
    if (!w) return -1;
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        const delivery_shipment_t *shipment =
            &w->delivery_shipments[i];
        if (shipment->active &&
            shipment->status != DELIVERY_SHIPMENT_CLEARED &&
            shipment->status != DELIVERY_SHIPMENT_DEFAULTED) {
            continue;
        }
        return i;
    }
    return -1;
}

static bool npc_delivery_shipment_has_pub(const delivery_shipment_t *shipment,
                                          const uint8_t pub[32]) {
    if (!shipment || !pub) return false;
    for (uint16_t i = 0; i < shipment->quantity_bound &&
                         i < MAX_DELIVERY_BOUND_CARGO; i++) {
        if (memcmp(shipment->cargo_pub[i], pub, 32) == 0)
            return true;
    }
    return false;
}

static uint64_t npc_delivery_receipt_nonce(const delivery_shipment_t *shipment) {
    if (!shipment) return 0;
    return (uint64_t)shipment->shipment_id
         | ((uint64_t)shipment->origin_station << 16)
         | ((uint64_t)shipment->destination_station << 24)
         | ((uint64_t)shipment->commodity << 32);
}

static void npc_delivery_receipt_anchor(const delivery_shipment_t *shipment,
                                        uint8_t out[32]) {
    if (!out) return;
    uint8_t buf[16 + MAX_DELIVERY_BOUND_CARGO * 32] = {0};
    if (shipment) {
        buf[0] = (uint8_t)(shipment->shipment_id & 0xffu);
        buf[1] = (uint8_t)((shipment->shipment_id >> 8) & 0xffu);
        buf[2] = shipment->origin_station;
        buf[3] = shipment->destination_station;
        buf[4] = shipment->contract_index;
        buf[5] = shipment->commodity;
        buf[6] = (uint8_t)(shipment->quantity_total & 0xffu);
        buf[7] = (uint8_t)((shipment->quantity_total >> 8) & 0xffu);
        buf[8] = (uint8_t)(shipment->quantity_delivered & 0xffu);
        buf[9] = (uint8_t)((shipment->quantity_delivered >> 8) & 0xffu);
        uint16_t n = shipment->quantity_bound < MAX_DELIVERY_BOUND_CARGO
            ? shipment->quantity_bound
            : MAX_DELIVERY_BOUND_CARGO;
        for (uint16_t i = 0; i < n; i++)
            memcpy(&buf[16 + i * 32], shipment->cargo_pub[i], 32);
    }
    sha256_bytes(buf, sizeof(buf), out);
}

static int npc_delivery_find_bound_ship_unit(const ship_t *ship,
                                             const delivery_shipment_t *shipment,
                                             commodity_t commodity) {
    if (!ship || !shipment || !ship->manifest.units) return -1;
    for (uint16_t i = 0; i < ship->manifest.count; i++) {
        const cargo_unit_t *unit = &ship->manifest.units[i];
        if (unit->commodity != (uint8_t)commodity) continue;
        if (npc_delivery_shipment_has_pub(shipment, unit->pub))
            return (int)i;
    }
    return -1;
}

static void npc_delivery_emit_receipt_memory(world_t *w,
                                             npc_ship_t *npc,
                                             station_t *dest,
                                             const delivery_shipment_t *shipment,
                                             float payout) {
    if (!w || !npc || !dest || !shipment) return;
    if (shipment->quantity_delivered == 0) return;
    market_memory_t memory = {0};
    if (!market_memory_from_delivery_receipt(
            shipment->origin_station,
            shipment->destination_station,
            (commodity_t)shipment->commodity,
            shipment->quantity_delivered,
            payout,
            w->tick,
            npc_delivery_receipt_nonce(shipment),
            &memory)) {
        return;
    }
    knowledge_item_t item;
    if (!knowledge_item_from_market_memory(&memory, &item)) return;
    npc_delivery_receipt_anchor(shipment, item.chain_anchor);

    knowledge_view_configure(&dest->knowledge, STATION_KNOWN_ITEM_CAP);
    knowledge_view_insert(&dest->knowledge, &item);
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    knowledge_view_insert(&npc->ship->knowledge, &item);

    market_memory_t reputation = {0};
    if (market_memory_from_route_reputation(
            shipment->origin_station,
            shipment->destination_station,
            (commodity_t)shipment->commodity,
            shipment->quantity_delivered,
            payout,
            w->tick,
            false,
            &reputation)) {
        npc_reinforce_route_reputation(npc, dest, &reputation);
    }
    market_memory_t trust = {0};
    if (market_memory_from_station_trust(
            shipment->destination_station,
            (uint8_t)CONTRACT_DELIVERY,
            (commodity_t)shipment->commodity,
            shipment->quantity_delivered,
            payout,
            w->tick,
            &trust)) {
        npc_reinforce_station_trust(npc, dest, &trust);
    }
    knowledge_view_forget_contract(&dest->knowledge,
                                   (uint8_t)CONTRACT_DELIVERY,
                                   shipment->destination_station,
                                   (commodity_t)shipment->commodity);
    knowledge_view_forget_contract(&npc->ship->knowledge,
                                   (uint8_t)CONTRACT_DELIVERY,
                                   shipment->destination_station,
                                   (commodity_t)shipment->commodity);
}

static int npc_delivery_pickup_from_origin(world_t *w,
                                           int npc_slot,
                                           npc_ship_t *npc,
                                           ship_t *ship,
                                           contract_t *ct,
                                           int contract_index) {
    if (!w || !npc || !ship || !ct) return 0;
    contract_t staged_contract = *ct;
    if (!contract_ownership_try_claim_npc(
            &staged_contract, w, npc_slot)) {
        return 0;
    }
    if (!npc_delivery_contract_is_source(ct, ct->target_index,
                                         ct->station_index, ct->commodity)) {
        return 0;
    }
    if (ct->target_index < 0 || ct->target_index >= MAX_STATIONS)
        return 0;
    if (npc_delivery_active_for_contract(
            w, npc, npc_slot, contract_index))
        return 0;
    station_t *origin = &w->stations[ct->target_index];
    if (!station_exists(origin)) return 0;
    if (!station_manifest_bootstrap(origin) ||
        !ship_manifest_bootstrap(ship)) {
        return 0;
    }
    int stock = contract_fit_manifest_count(ct, &origin->manifest);
    if (stock <= 0) return 0;
    float held = npc_finished_cargo_total(npc);
    float space = ship_bulk_capacity(npc->ship) - held;
    int room = (int)floorf(space + 0.0001f);
    if (room <= 0) return 0;
    int needed = (int)ceilf(ct->quantity_needed);
    if (needed <= 0) needed = 1;
    int take = needed;
    if (take > stock) take = stock;
    if (take > room) take = room;
    if (take > MAX_DELIVERY_BOUND_CARGO) take = MAX_DELIVERY_BOUND_CARGO;
    if (take <= 0) return 0;

    int shipment_slot = npc_delivery_available_shipment_slot(w);
    if (shipment_slot < 0) return 0;
    uint16_t shipment_id = w->next_delivery_shipment_id;
    if (shipment_id == 0) shipment_id = 1;
    delivery_shipment_t staged_shipment = {0};
    delivery_shipment_t *shipment = &staged_shipment;
    shipment->active = true;
    shipment->shipment_id = shipment_id;
    shipment->origin_station = (uint8_t)ct->target_index;
    shipment->destination_station = (uint8_t)ct->station_index;
    shipment->contract_index = (uint8_t)contract_index;
    shipment->debtor_player = UINT8_MAX;
    if (!delivery_ownership_assign_npc(
            shipment, w, npc_slot)) {
        return 0;
    }
    shipment->commodity = (uint8_t)ct->commodity;
    shipment->status = DELIVERY_SHIPMENT_PICKED_UP;
    shipment->due_tick = w->tick + NPC_DELIVERY_DUE_TICKS;

    uint8_t npc_pubkey[32];
    uint8_t ledger_pubkey[32];
    npc_custody_pubkey(npc, npc_slot, npc_pubkey);
    ledger_pubkey_from_token(npc->session_token, ledger_pubkey);
    int moved = 0;
    float debt = 0.0f;
    while (moved < take && ship->manifest.count < ship->manifest.cap) {
        int idx = -1;
        for (uint16_t i = 0; i < origin->manifest.count; i++) {
            const cargo_unit_t *candidate =
                &origin->manifest.units[i];
            if (!contract_fit_is_ok(
                    contract_fit_cargo_unit(ct, candidate))) {
                continue;
            }
            cargo_receipt_station_evaluation_t evaluated =
                cargo_receipt_evaluate_at_station(
                    w, ct->target_index, candidate,
                    npc_cargo_store_chain_at(
                        &origin->cargo_store, i));
            if (!evaluated.accepted) continue;
            idx = (int)i;
            break;
        }
        if (idx < 0) break;
        float quoted_unit_debt =
            station_sell_price(origin, ct->commodity);
        if (quoted_unit_debt <= 0.0f) {
            quoted_unit_debt =
                station_buy_price(origin, ct->commodity);
        }
        int64_t ledger_delta = 0;
        if (!npc_trade_delta_from_amount(
                quoted_unit_debt, true, &ledger_delta)) {
            break;
        }
        npc_cargo_trade_t trade = {
            .ledger_delta_signed = ledger_delta,
            .debit_ship = ship,
        };
        memcpy(trade.ledger_pubkey, ledger_pubkey,
               sizeof(trade.ledger_pubkey));
        cargo_unit_t unit = {0};
        cargo_receipt_chain_t outgoing = {0};
        if (!npc_transfer_cargo_between_stores(
                w, ct->target_index,
                origin->station_pubkey, npc_pubkey,
                &origin->cargo_store, (uint16_t)idx,
                &ship->cargo_store, &trade, &unit, &outgoing)) {
            break;
        }
        origin->manifest_dirty = true;
        memcpy(shipment->cargo_pub[moved], unit.pub, 32);
        shipment->cargo_units[moved] = unit;
        shipment->cargo_chains[moved] = outgoing;
        moved++;
        debt += (float)-ledger_delta;
    }

    if (moved <= 0) {
        return 0;
    }

    shipment->quantity_total = (uint16_t)moved;
    shipment->quantity_bound = (uint16_t)moved;
    shipment->debt_principal = debt;
    shipment->destination_payout = contract_price(ct) * (float)moved;
    shipment->origin_completion_credit = debt * NPC_DELIVERY_ORIGIN_CREDIT_RATE;
    w->delivery_shipments[shipment_slot] = *shipment;
    w->next_delivery_shipment_id = (uint16_t)(shipment_id + 1u);
    if (w->next_delivery_shipment_id == 0)
        w->next_delivery_shipment_id = 1;
    contract_ownership_commit_staged_claim(
        ct, &staged_contract);
    station_finished_sync(origin, ct->commodity);
    ship_finished_sync(ship, ct->commodity);
    return moved;
}

static contract_t *npc_delivery_stage_contract_use(
    world_t *w,
    const npc_ship_t *npc,
    const delivery_shipment_t *shipment,
    contract_t *out_staged_claim) {
    if (!w || !npc || !shipment ||
        !out_staged_claim) {
        return NULL;
    }
    int contract_index = shipment->contract_index;
    if (contract_index < 0 ||
        contract_index >= MAX_CONTRACTS) {
        return NULL;
    }
    contract_t *contract =
        &w->contracts[contract_index];
    if (!contract->active ||
        contract->action != CONTRACT_DELIVERY ||
        !npc_contract_stage_claim(
            w, npc, contract, out_staged_claim)) {
        return NULL;
    }
    return contract;
}

static float npc_delivery_try_deliver_bound_cargo(world_t *w,
                                                  int npc_slot,
                                                  npc_ship_t *npc,
                                                  ship_t *ship,
                                                  int station_idx) {
    if (!w || !npc || !ship) return 0.0f;
    if (station_idx < 0 || station_idx >= MAX_STATIONS) return 0.0f;
    station_t *dest = &w->stations[station_idx];
    if (!station_exists(dest)) return 0.0f;
    if (!station_manifest_bootstrap(dest)) return 0.0f;

    uint8_t npc_pubkey[32];
    uint8_t ledger_pubkey[32];
    npc_custody_pubkey(npc, npc_slot, npc_pubkey);
    ledger_pubkey_from_token(npc->session_token, ledger_pubkey);
    float payout = 0.0f;
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        delivery_shipment_t *shipment = &w->delivery_shipments[i];
        if (!shipment->active) continue;
        if (!delivery_ownership_matches_npc(
                shipment, w, npc_slot))
            continue;
        if (shipment->destination_station != (uint8_t)station_idx) continue;
        if (shipment->status != DELIVERY_SHIPMENT_PICKED_UP) continue;
        contract_t staged_claim = {0};
        contract_t *contract =
            npc_delivery_stage_contract_use(
                w, npc, shipment, &staged_claim);
        if (!contract) continue;
        commodity_t c = (commodity_t)shipment->commodity;
        uint16_t remaining = shipment->quantity_total > shipment->quantity_delivered
            ? (uint16_t)(shipment->quantity_total - shipment->quantity_delivered)
            : 0;
        float shipment_payout = 0.0f;
        while (remaining > 0 && dest->manifest.count < dest->manifest.cap) {
            int idx = npc_delivery_find_bound_ship_unit(ship, shipment, c);
            if (idx < 0) break;
            const cargo_unit_t *candidate = &ship->manifest.units[idx];
            const cargo_receipt_chain_t *candidate_chain =
                npc_cargo_store_chain_at(
                    &ship->cargo_store, (uint16_t)idx);
            cargo_receipt_station_evaluation_t evaluated =
                cargo_receipt_evaluate_at_station(
                    w, station_idx, candidate, candidate_chain);
            if (!evaluated.accepted) break;
            int64_t ledger_delta = 0;
            if (!npc_delivery_payout_delta(
                    shipment, &ledger_delta)) {
                break;
            }
            npc_cargo_trade_t trade = {
                .ledger_delta_signed = ledger_delta,
            };
            memcpy(trade.ledger_pubkey, ledger_pubkey,
                   sizeof(trade.ledger_pubkey));
            cargo_unit_t unit = {0};
            cargo_receipt_chain_t incoming = {0};
            if (!npc_transfer_cargo_between_stores(
                    w, station_idx, npc_pubkey,
                    dest->station_pubkey,
                    &ship->cargo_store, (uint16_t)idx,
                    &dest->cargo_store, &trade, &unit, &incoming)) {
                break;
            }
            contract_ownership_commit_staged_claim(
                contract, &staged_claim);
            dest->manifest_dirty = true;
            for (uint16_t bound = shipment->quantity_delivered;
                 bound < shipment->quantity_bound &&
                 bound < MAX_DELIVERY_BOUND_CARGO; bound++) {
                if (memcmp(shipment->cargo_pub[bound],
                           unit.pub, 32) == 0) {
                    shipment->cargo_units[bound] = unit;
                    shipment->cargo_chains[bound] = incoming;
                    break;
                }
            }
            shipment->quantity_delivered++;
            remaining--;
            float unit_pay = (float)ledger_delta;
            payout += unit_pay;
            shipment_payout += unit_pay;
            ship_finished_sync(ship, c);
            station_finished_sync(dest, c);
        }
        if (shipment->quantity_delivered >= shipment->quantity_total) {
            shipment->status = DELIVERY_SHIPMENT_DELIVERED;
            contract->quantity_needed = 0.0f;
            npc_delivery_emit_receipt_memory(w, npc, dest, shipment,
                                             shipment_payout);
            emit_event(w, (sim_event_t){.type = SIM_EVENT_CONTRACT_COMPLETE,
                .player_id = -1,
                .contract_complete.action = CONTRACT_DELIVERY});
            npc->dest_station = shipment->origin_station;
        }
    }
    return payout;
}

static int npc_delivery_clear_origin_proofs(world_t *w,
                                            int npc_slot,
                                            npc_ship_t *npc,
                                            ship_t *ship,
                                            int station_idx) {
    if (!w || !npc || station_idx < 0 || station_idx >= MAX_STATIONS)
        return 0;
    station_t *origin = &w->stations[station_idx];
    if (!station_exists(origin)) return 0;
    int cleared = 0;
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        delivery_shipment_t *shipment = &w->delivery_shipments[i];
        if (!shipment->active) continue;
        if (!delivery_ownership_matches_npc(
                shipment, w, npc_slot))
            continue;
        if (shipment->origin_station != (uint8_t)station_idx) continue;
        if (shipment->status != DELIVERY_SHIPMENT_DELIVERED) continue;
        contract_t staged_claim = {0};
        contract_t *contract =
            npc_delivery_stage_contract_use(
                w, npc, shipment, &staged_claim);
        if (!contract) continue;
        contract_ownership_commit_staged_claim(
            contract, &staged_claim);
        float credit = shipment->debt_principal +
                       shipment->origin_completion_credit;
        ledger_earn(origin, npc->session_token, credit);
        shipment->status = DELIVERY_SHIPMENT_CLEARED;
        contract->active = false;
        cleared++;
    }
    (void)ship;
    return cleared;
}

static bool npc_set_assignment(world_t *w, int npc_slot, npc_ship_t *npc,
                               npc_role_t role) {
    if (!w || !npc) return false;
    hull_class_t next_hull = npc_hull_class_for_role(role);
    if (!npc_role_fits_physical_hull(w, npc_slot, npc, role))
        return false;
    if (npc->role == role && npc->ship->hull_class == next_hull) return true;
    float old_max = npc_max_hull(npc);
    float live_hull = npc->ship->hull;
    float hull_ratio = old_max > 0.0f ? clampf(live_hull / old_max, 0.0f, 1.0f) : 1.0f;
    npc->role = role;
    npc->ship->hull_class = next_hull;
    npc->ship->hull = hull_ratio * npc_max_hull(npc);
    npc->dest_station = npc->home_station;
    npc->pickup_station = -1;
    npc->pickup_commodity = COMMODITY_COUNT;
    npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
    npc->target_asteroid = -1;
    int scaffold_idx = npc->ship->towed_scaffold;
    if (scaffold_idx >= 0 && scaffold_idx < MAX_SCAFFOLDS &&
        w->scaffolds[scaffold_idx].active)
        w->scaffolds[scaffold_idx].state = SCAFFOLD_LOOSE;
    world_tow_links_clear_source(w, npc->ship_ref);
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    npc->input = (input_intent_t){0};
    *nav_npc_path(npc_slot) = (nav_path_t){0};
    refresh_npc_character_registration(w, npc_slot);
    return true;
}

static void npc_begin_hauler_offer(world_t *w,
                                   int npc_slot,
                                   npc_ship_t *npc,
                                   ship_t *ship,
                                   const npc_job_offer_t *offer) {
    if (!w || !npc || !offer) return;
    if (offer->source_station < 0 || offer->source_station >= MAX_STATIONS)
        return;
    if (offer->dest_station < 0 || offer->dest_station >= MAX_STATIONS)
        return;
    npc->dest_station = offer->dest_station;
    npc->pickup_station = -1;
    npc->pickup_commodity = COMMODITY_COUNT;
    npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
    commodity_t commodity = offer->commodity;
    if (offer->contract)
        commodity = offer->contract->commodity;
    if (commodity >= COMMODITY_RAW_ORE_COUNT && commodity < COMMODITY_COUNT) {
        float route_danger = 0.0f;
        float route_proof = 0.0f;
        npc_route_memory_factors(npc, offer->source_station,
                                 offer->dest_station, commodity,
                                 NULL, &route_danger, &route_proof);
        station_t *support_station = NULL;
        if (npc->home_station >= 0 && npc->home_station < MAX_STATIONS &&
            station_is_active(&w->stations[npc->home_station])) {
            support_station = &w->stations[npc->home_station];
        } else if (offer->source_station >= 0 &&
                   offer->source_station < MAX_STATIONS &&
                   station_is_active(&w->stations[offer->source_station])) {
            support_station = &w->stations[offer->source_station];
        }
        if (route_danger > route_proof + 0.03f) {
            (void)npc_emit_route_safety_memory(w, npc, support_station,
                                               offer->source_station,
                                               offer->dest_station,
                                               commodity,
                                               route_danger,
                                               true);
        }
    }
    if (!offer->contract) {
        npc->state = NPC_STATE_TRAVEL_TO_DEST;
        return;
    }
    if (offer->source_station != npc->home_station) {
        npc->pickup_station = offer->source_station;
        npc->pickup_commodity = commodity;
        npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
        npc->state = NPC_STATE_TRAVEL_TO_DEST;
        return;
    }
    (void)npc_hauler_load_from_source(w, npc_slot, npc, ship,
                                      npc->home_station,
                                      npc->dest_station,
                                      commodity,
                                      offer->contract);
    if (npc_finished_cargo_total(npc) > 0.01f)
        npc->state = NPC_STATE_TRAVEL_TO_DEST;
}

static bool npc_activate_route_support(world_t *w,
                                       int npc_slot,
                                       npc_ship_t *npc,
                                       const npc_job_offer_t *route,
                                       bool escort) {
    if (!w || !npc || !route) return false;
    if (route->source_station < 0 || route->source_station >= MAX_STATIONS)
        return false;
    if (route->dest_station < 0 || route->dest_station >= MAX_STATIONS)
        return false;
    if (route->commodity < COMMODITY_RAW_ORE_COUNT ||
        route->commodity >= COMMODITY_COUNT) {
        return false;
    }
    if (npc_finished_cargo_total(npc) > 0.01f) return false;
    if (!npc_set_assignment(w, npc_slot, npc, NPC_ROLE_HAULER))
        return false;

    ship_t *updated_ship = world_npc_ship_for(w, npc_slot);
    float route_danger = 0.0f;
    float route_proof = 0.0f;
    npc_route_memory_factors(npc, route->source_station,
                             route->dest_station, route->commodity,
                             NULL, &route_danger, &route_proof);
    station_t *support_station = NULL;
    if (npc->home_station >= 0 && npc->home_station < MAX_STATIONS &&
        station_is_active(&w->stations[npc->home_station])) {
        support_station = &w->stations[npc->home_station];
    }
    (void)npc_emit_route_safety_memory(w, npc, support_station,
                                       route->source_station,
                                       route->dest_station,
                                       route->commodity,
                                       fmaxf(route_danger, 0.09f),
                                       escort);

    npc_job_offer_t patrol = *route;
    patrol.kind = NPC_JOB_HAUL;
    patrol.role = NPC_ROLE_HAULER;
    patrol.contract = NULL;
    npc_begin_hauler_offer(w, npc_slot, npc, updated_ship, &patrol);
    return npc->state == NPC_STATE_TRAVEL_TO_DEST;
}

static void npc_begin_delivery_proof_offer(world_t *w,
                                           int npc_slot,
                                           npc_ship_t *npc,
                                           ship_t *ship,
                                           const npc_job_offer_t *offer) {
    if (!w || !npc || !ship || !offer || !offer->contract) return;
    if (offer->source_station < 0 || offer->source_station >= MAX_STATIONS)
        return;
    if (offer->dest_station < 0 || offer->dest_station >= MAX_STATIONS)
        return;
    npc->dest_station = offer->dest_station;
    npc->pickup_station = -1;
    npc->pickup_commodity = COMMODITY_COUNT;
    npc->pickup_action = (uint8_t)CONTRACT_DELIVERY;
    if (offer->source_station != npc->home_station) {
        npc->pickup_station = offer->source_station;
        npc->pickup_commodity = offer->commodity;
        npc->pickup_action = (uint8_t)CONTRACT_DELIVERY;
        npc->state = NPC_STATE_TRAVEL_TO_DEST;
        return;
    }
    int contract_index = (int)(offer->contract - w->contracts);
    int moved = npc_delivery_pickup_from_origin(w, npc_slot, npc, ship,
                                                offer->contract,
                                                contract_index);
    if (moved > 0)
        npc->state = NPC_STATE_TRAVEL_TO_DEST;
    else
        npc->state = NPC_STATE_DOCKED;
}

static int npc_apply_home_dock_repair(world_t *w,
                                      int npc_slot,
                                      npc_ship_t *npc,
                                      ship_t *ship) {
    (void)npc_slot;
    if (!w || !npc) return 0;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS) return 0;
    station_t *home = &w->stations[npc->home_station];
    if (!station_has_module(home, MODULE_DOCK)) return 0;
    float max_h = npc_max_hull(npc);
    ship_t *target = npc->ship;
    float cur_hull = target->hull;
    if (cur_hull >= max_h - 0.5f) return 0;
    int kits = station_finished_count(home, COMMODITY_REPAIR_KIT);
    int missing = (int)ceilf(max_h - cur_hull);
    int apply = kits < missing ? kits : missing;
    if (apply <= 0) return 0;
    int drained = station_finished_drain(home, COMMODITY_REPAIR_KIT, apply);
    if (drained <= 0) return 0;
    float kit_price = station_sell_price(home, COMMODITY_REPAIR_KIT);
    if (kit_price < 0.01f) kit_price = 1.0f;
    ledger_force_debit(home, npc->session_token, (float)drained * kit_price,
                       target);
    target->hull += (float)drained;
    if (target->hull > max_h) target->hull = max_h;
    (void)ship;
    return drained;
}

static bool npc_begin_scout_offer(world_t *w,
                                  int npc_slot,
                                  npc_ship_t *npc,
                                  const npc_job_offer_t *offer) {
    if (!w || !npc || !offer || !offer->contract) return false;
    if (offer->target_index < 0 || offer->target_index >= MAX_ASTEROIDS)
        return false;
    if (!w->asteroids[offer->target_index].active) return false;
    contract_t staged_claim = {0};
    if (!npc_contract_stage_claim(
            w, npc, offer->contract, &staged_claim)) {
        return false;
    }
    if (!npc_set_assignment(w, npc_slot, npc, NPC_ROLE_MINER))
        return false;
    contract_ownership_commit_staged_claim(
        offer->contract, &staged_claim);
    npc->target_asteroid = offer->target_index;
    npc->state = NPC_STATE_TRAVEL_TO_ASTEROID;
    npc->state_timer = 0.0f;
    return true;
}

static bool npc_begin_scaffold_tow_offer(world_t *w,
                                         int npc_slot,
                                         npc_ship_t *npc,
                                         const npc_job_offer_t *offer) {
    if (!w || !npc || !offer) return false;
    if (offer->target_index < 0 || offer->target_index >= MAX_SCAFFOLDS)
        return false;
    const scaffold_t *sc = &w->scaffolds[offer->target_index];
    if (!sc->active || sc->state != SCAFFOLD_LOOSE ||
        scaffold_has_tractor(sc))
        return false;
    if (offer->dest_station < 0 || offer->dest_station >= MAX_STATIONS)
        return false;
    if (!npc_set_assignment(w, npc_slot, npc, NPC_ROLE_HAULER))
        return false;
    npc->target_asteroid = offer->target_index;
    npc->dest_station = offer->dest_station;
    npc->pickup_station = npc->home_station;
    npc->pickup_commodity = COMMODITY_COUNT;
    npc->pickup_action = NPC_PICKUP_ACTION_SCAFFOLD_TOW;
    npc->state = NPC_STATE_TRAVEL_TO_ASTEROID;
    npc->state_timer = 0.0f;
    return true;
}

static void npc_begin_repair_offer(world_t *w,
                                   int npc_slot,
                                   npc_ship_t *npc,
                                   ship_t *ship) {
    if (!w || !npc) return;
    (void)npc_apply_home_dock_repair(w, npc_slot, npc, ship);
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = HAULER_DOCK_TIME;
}

static void npc_choose_assignment(world_t *w, int npc_slot, npc_ship_t *npc, float dt) {
    ship_t *ship = world_npc_ship_for(w, npc_slot);
    if (!npc_can_reassign(npc)) return;
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS) return;
    /* Give the planner the expiry tick before role logic consumes it and
     * resets the timer or starts another trip. */
    if ((npc->state == NPC_STATE_DOCKED || npc->state == NPC_STATE_IDLE) &&
        npc->state_timer > dt) {
        return;
    }

    npc_job_offer_t early_repair_offer;
    bool has_early_repair = npc_make_repair_job_offer(w, npc, ship,
                                                      &early_repair_offer);
    if (!has_early_repair)
        (void)npc_post_home_refit_contract(w, npc, ship);

    gossip_dock_handshake(w, npc->home_station,
                          &npc->ship->knowledge);
    gossip_hnn_exchange(w, npc->home_station, npc);

    npc_job_offer_t haul_offers[NPC_HAULER_CANDIDATE_CAP];
    int haul_count = npc_collect_hauler_job_offers(w, npc, ship, haul_offers,
                                                   NPC_HAULER_CANDIDATE_CAP);
    int haul_choice = npc_choose_hauler_job_offer(w, npc, ship, haul_offers,
                                                  haul_count);
    npc_job_offer_t mine_offer;
    bool has_mine = npc_make_mining_job_offer(w, npc, &mine_offer);
    npc_job_offer_t tow_offer;
    bool has_tow = npc_make_tow_job_offer(w, npc, &tow_offer);
    npc_job_offer_t scout_offer;
    bool has_scout = npc_make_scout_job_offer(w, npc, &scout_offer);
    npc_job_offer_t proof_offer;
    bool has_proof = npc_make_delivery_proof_job_offer(w, npc, ship,
                                                       &proof_offer);
    npc_job_offer_t repair_offer;
    bool has_repair = npc_make_repair_job_offer(w, npc, ship, &repair_offer);
    npc_job_offer_t courier_offer;
    bool has_courier =
        npc_make_gossip_courier_job_offer(w, npc, &courier_offer);

    bool can_mine = npc_role_fits_physical_hull(w, npc_slot, npc,
                                                NPC_ROLE_MINER);
    bool can_haul = npc_role_fits_physical_hull(w, npc_slot, npc,
                                                NPC_ROLE_HAULER);
    if (!can_mine) {
        has_mine = false;
        has_scout = false;
    }
    if (!can_haul) {
        haul_choice = -1;
        has_tow = false;
        has_proof = false;
        has_courier = false;
    }

    npc_job_offer_t *best = NULL;
    if (haul_choice >= 0) best = &haul_offers[haul_choice];
    if (has_tow && (!best || tow_offer.score > best->score * 1.05f))
        best = &tow_offer;
    if (has_scout && (!best || scout_offer.score > best->score * 1.05f))
        best = &scout_offer;
    if (has_proof && (!best || proof_offer.score > best->score * 1.05f))
        best = &proof_offer;
    if (has_repair && (!best || repair_offer.score > best->score * 1.05f))
        best = &repair_offer;
    if (npc_worker_brain_mode() == NPC_WORKER_BRAIN_MODE_SHADOW &&
        !best && has_mine &&
        npc_try_self_upgrade(w, npc_slot, npc, ship))
        return;
    if (has_mine && (!best || mine_offer.score > best->score * 1.05f))
        best = &mine_offer;
    if (has_courier && !best)
        best = &courier_offer;

    if (npc_worker_score_assignment(
        w, npc_slot, npc, ship,
        haul_choice >= 0 ? &haul_offers[haul_choice] : NULL,
        has_mine ? &mine_offer : NULL,
        has_mine,
        has_courier ? &courier_offer : NULL,
        has_courier,
        best))
        return;

    if (npc_worker_brain_mode() != NPC_WORKER_BRAIN_MODE_SHADOW &&
        !best && has_mine &&
        npc_try_self_upgrade(w, npc_slot, npc, ship))
        return;

    npc_clear_job_diagnostics(npc);
    if (haul_choice >= 0)
        npc_record_job_diagnostic(npc, &haul_offers[haul_choice],
                                  best == &haul_offers[haul_choice]);
    if (has_mine)
        npc_record_job_diagnostic(npc, &mine_offer, best == &mine_offer);
    if (has_tow)
        npc_record_job_diagnostic(npc, &tow_offer, best == &tow_offer);
    if (has_scout)
        npc_record_job_diagnostic(npc, &scout_offer, best == &scout_offer);
    if (has_proof)
        npc_record_job_diagnostic(npc, &proof_offer, best == &proof_offer);
    if (has_repair)
        npc_record_job_diagnostic(npc, &repair_offer, best == &repair_offer);
    if (has_courier)
        npc_record_job_diagnostic(npc, &courier_offer, best == &courier_offer);

    if (best) {
        if (best->kind == NPC_JOB_REPAIR) {
            ship_t *updated_ship = world_npc_ship_for(w, npc_slot);
            npc_begin_repair_offer(w, npc_slot, npc, updated_ship);
            return;
        }
        if (best->kind == NPC_JOB_SCOUT) {
            (void)npc_begin_scout_offer(w, npc_slot, npc, best);
            return;
        }
        if (best->kind == NPC_JOB_TOW) {
            (void)npc_begin_scaffold_tow_offer(w, npc_slot, npc, best);
            return;
        }
        if (best->kind == NPC_JOB_DELIVER_PROOF) {
            if (!npc_set_assignment(w, npc_slot, npc, NPC_ROLE_HAULER))
                return;
            ship_t *updated_ship = world_npc_ship_for(w, npc_slot);
            npc_begin_delivery_proof_offer(w, npc_slot, npc, updated_ship,
                                           best);
            return;
        }
        if (!npc_set_assignment(w, npc_slot, npc, best->role))
            return;
        if (best->kind == NPC_JOB_HAUL && npc->role == NPC_ROLE_HAULER) {
            ship_t *updated_ship = world_npc_ship_for(w, npc_slot);
            npc_begin_hauler_offer(w, npc_slot, npc, updated_ship, best);
        }
    }
}

/* Forward decl — definition below; all NPC route movement routes through it. */
static void npc_apply_flight_cmd(npc_ship_t *npc, flight_cmd_t cmd, float dt);
static bool npc_point_inside_station_nav_envelope(const station_t *st, vec2 p);

/* (Reactive avoidance steering removed — all NPC/autopilot navigation
 * now uses A* paths via npc_steer_with_path. compute_path_avoidance
 * is retained for potential future use by manual-play collision hints.) */

/* Apply a normalized flight_cmd_t (turn/thrust each in -1..1) to an NPC,
 * routed through the shared sim_ship primitives. Caller still owns
 * physics integration (npc_apply_physics) and any thrust<0 handling
 * (e.g. hover-specific brake-away-from-target).
 *
 * Path-following negative thrust maps to the shared velocity brake.
 * Without that, haulers coast past station waypoints and orbit the
 * rotating dock lanes instead of slowing down enough to enter. To
 * throttle the engine (hauler-tow paths used to pass hull->accel *
 * 0.6f), scale cmd.thrust before calling — thrust ∈ [-1,1] so this is
 * equivalent to the old accel multiplier. */
/* Stamp the NPC's input intent — symmetric with sp->input on the
 * player path. The apply path reads from npc->input.{turn,thrust}
 * instead of taking a flight_cmd_t directly. NPCs and players share
 * the same input → physics pipeline; what differs is who fills the
 * struct (AI brain vs. keyboard sample). */
static void npc_set_intent(npc_ship_t *npc, flight_cmd_t cmd) {
    npc->input.turn = cmd.turn;
    npc->input.thrust = cmd.thrust;
}

static void npc_apply_current_intent(npc_ship_t *npc, float dt) {
    step_ship_rotation(npc->ship, dt, npc->input.turn);

    vec2 fwd = ship_forward(npc->ship->angle);
    step_ship_thrust(npc->ship, dt, npc->input.thrust, fwd, /*boost=*/false, 0.0f,
                     /*reverse_allowed=*/false);

    npc->thrusting = npc->input.thrust > 0.0f;
}

static void npc_apply_flight_cmd(npc_ship_t *npc, flight_cmd_t cmd, float dt) {
    npc_set_intent(npc, cmd);
    npc_apply_current_intent(npc, dt);
}

/* NPCs brake instead of reversing. When boxed against a rock or strut,
 * turn to a clear bearing before trying to accelerate again. */
static bool npc_clear_departure(const world_t *w, npc_ship_t *npc, vec2 target,
                                float thrust_scale, float dt) {
    ship_t *ship = npc->ship;
    if (v2_len_sq(ship->vel) >= 35.0f * 35.0f) return false;
    vec2 offset = v2_sub(target, ship->pos);
    if (v2_len_sq(offset) < 1.0f) return false;
    float angle = fixp_atan2f(offset.y, offset.x);
    float r = ship_hull_def(ship)->ship_radius;
    for (int i = 0; i <= 16; i++) {
        int sector = i % 2 ? (i + 1) / 2 : -i / 2;
        float heading = angle + (float)sector * PI_F / 8.0f;
        vec2 dir = v2_from_angle(heading);
        if (nav_forward_clearance(w, ship->pos, ship->vel, r, heading) < 0.50f)
            continue;
        if (!nav_station_segment_clear(w, ship->pos,
                v2_add(ship->pos, v2_scale(dir, 75.0f)), r + 2.0f)) continue;
        if (!i) return false;
        flight_cmd_t escape = {
            .turn = flight_face_heading(ship, heading),
            .thrust = v2_dot(dir, ship_forward(ship->angle)) > 0.95f ? thrust_scale : 0.0f,
        };
        npc_apply_flight_cmd(npc, escape, dt);
        return true;
    }
    return false;
}

/* A*-guided NPC steering via the shared flight controller. Creates a
 * temporary ship_t so flight_steer_to can read pos/vel/angle/hull_class
 * — slice 4 will fold ship_t into npc_ship_t and drop the view.
 *
 * `thrust_scale` ∈ (0,1] throttles forward thrust without changing the
 * controller's turn output; pass 1.0 for full engine, smaller values
 * for tow paths (was hull->accel * scale before). */
static void npc_steer_with_path(const world_t *w, int npc_idx, npc_ship_t *npc,
                                vec2 final_target, float thrust_scale, float dt) {
    nav_path_t *path = nav_npc_path(npc_idx);
    if (v2_dist_sq(path->goal, final_target) <= 100.0f * 100.0f &&
        ((npc->state == NPC_STATE_TRAVEL_TO_ASTEROID &&
          npc->pickup_action != NPC_PICKUP_ACTION_SCAFFOLD_TOW) ||
         npc_towed_fragment_index(npc) >= 0 ||
         (npc->role == NPC_ROLE_TOW && npc->state == NPC_STATE_TRAVEL_TO_DEST)) &&
        npc_clear_departure(w, npc, final_target, thrust_scale, dt)) return;
    bool station_local = false;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_collides(st)) continue;
        if (npc_point_inside_station_nav_envelope(st, npc->ship->pos) ||
            npc_point_inside_station_nav_envelope(st, final_target)) {
            station_local = true;
            break;
        }
    }
    if (station_local && path->age > 0.25f)
        nav_force_replan(path);
    float max_speed = station_local ? 110.0f : 200.0f;

    /* Single worker steering gate:
     * - browser/native singleplayer load the checkpoint, so neural workers
     *   use checkpoint turn/thrust against the same A* waypoint target.
     * - tests/headless runs without a checkpoint stay deterministic via
     *   flight_steer_to below, but they no longer bypass this shared path. */
    if (npc->brain_mode == SERVER_BRAIN_MODE_NEURAL_FLIGHT &&
        signal_intelligence_flight_loaded()) {
        const hull_def_t *hull = npc_hull_def(npc);
        float clearance = hull ? (hull->ship_radius + 30.0f) : 46.0f;
        vec2 neural_target = nav_follow_path(w, path, npc->ship->pos, final_target,
                                             clearance, dt);
        bool neural_ok = signal_intelligence_drive_npc_to((world_t *)w, npc,
                                                          neural_target);
        if (neural_ok) {
            vec2 to_target = v2_sub(neural_target, npc->ship->pos);
            float target_dist = v2_len(to_target);
            float speed = v2_len(npc->ship->vel);
            float align = 1.0f;
            if (target_dist > 1.0f) {
                vec2 target_dir = v2_scale(to_target, 1.0f / target_dist);
                align = v2_dot(v2_from_angle(npc->ship->angle), target_dir);
            }
            bool progress_output = npc->input.thrust > 0.0f &&
                                   (align > 0.10f || speed > 40.0f);
            bool in_transit = station_local && (npc->ship->towed_scaffold >= 0 ||
                (npc->role == NPC_ROLE_TOW && npc->state == NPC_STATE_TRAVEL_TO_DEST) ||
                npc->state == NPC_STATE_TRAVEL_TO_ASTEROID ||
                npc_towed_fragment_index(npc) >= 0);
            bool useful_output = progress_output || (!in_transit && target_dist <= 96.0f);
            if (useful_output) {
                flight_cmd_t guarded = {
                    .turn = npc->input.turn,
                    .thrust = npc->input.thrust * thrust_scale,
                    .reverse_thrust = false,
                };
                flight_avoid_station_wall(w, npc->ship, &guarded);
                npc_apply_flight_cmd(npc, guarded, dt);
                return;
            }
        }
    }

    flight_cmd_t cmd = flight_steer_to(w, npc->ship, path, final_target,
                                        0.0f, max_speed, dt);
    /* Fly connectome: the brain's descending command replaces the
     * reflex turn in open space; the reflex wins near rock faces. The
     * speed-control/avoidance thrust stays and is gated by arousal. */
    if (npc->brain_mode == SERVER_BRAIN_MODE_CONNECTOME &&
        signal_connectome_enabled()) {
        (void)signal_connectome_flight_cmd(w, npc_idx, npc, cmd.turn,
                                           &cmd.turn, &cmd.thrust);
    }
    /* NPC reverse brakes. Turn clear instead of alternating brake and thrust. */
    if (npc->state == NPC_STATE_TRAVEL_TO_ASTEROID &&
        cmd.reverse_thrust && v2_len_sq(npc->ship->vel) < 35.0f * 35.0f) {
        cmd.turn = cmd.turn < 0.0f ? -1.0f : 1.0f;
        cmd.thrust = 0.0f;
    }
    cmd.thrust *= thrust_scale;
    npc_apply_flight_cmd(npc, cmd, dt);
}

/* Common drag/integration plus NPC operational containment. Players are
 * intentionally allowed to coast in zero signal; autonomous workers must
 * return toward the nearest active station so an idle or externally-pushed
 * drone cannot disappear forever beyond its logistics graph. */
static void npc_apply_physics(npc_ship_t *npc, float dt, const world_t *w) {
    float sig = signal_strength_at(w, npc->ship->pos);
    step_ship_motion(npc->ship, dt, w, sig);

    float boundary = 1.0f - signal_npc_confidence(sig);
    if (boundary > 0.0f) {
        int nearest = -1;
        float nearest_sq = INFINITY;
        for (int i = 0; i < MAX_STATIONS; i++) {
            if (!station_is_active(&w->stations[i])) continue;
            float d_sq = v2_dist_sq(npc->ship->pos, w->stations[i].pos);
            if (d_sq < nearest_sq) {
                nearest_sq = d_sq;
                nearest = i;
            }
        }
        /* Across the signal gap a loaded route must keep its heading. */
        if (npc->role == NPC_ROLE_TOW && npc->state == NPC_STATE_TRAVEL_TO_DEST &&
            ((npc->home_station == CORRIDOR_YARD && npc->dest_station >= 0 && npc->dest_station <= 1) ||
             (npc->home_station == CORRIDOR_WORKS &&
              (npc->dest_station == CORRIDOR_YARD || npc->dest_station == CORRIDOR_WORKS))) &&
            npc->ship->towed_scaffold < 0)
            nearest = npc->dest_station;
        if (nearest >= 0) {
            vec2 inward = v2_sub(w->stations[nearest].pos, npc->ship->pos);
            float distance = v2_len(inward);
            if (distance > 0.001f) {
                inward = v2_scale(inward, 1.0f / distance);
                npc->ship->vel = v2_add(
                    npc->ship->vel, v2_scale(inward, boundary * 2.0f));
            }
        }
    }

    float world_distance = v2_len(npc->ship->pos);
    if (world_distance > WORLD_RADIUS && world_distance > 0.001f) {
        vec2 outward = v2_scale(npc->ship->pos, 1.0f / world_distance);
        npc->ship->pos = v2_scale(outward, WORLD_RADIUS);
        float outward_speed = v2_dot(npc->ship->vel, outward);
        if (outward_speed > 0.0f) {
            npc->ship->vel = v2_sub(
                npc->ship->vel, v2_scale(outward, outward_speed));
        }
    }
}


/* NPC circle pushback: routed through the shared sim_ship primitive
 * on the embedded ship_t. NPCs take no damage from station geometry
 * today; if that changes, the impact return is available. */
static bool resolve_npc_circle(npc_ship_t *npc, vec2 center, float radius) {
    vec2 before = npc->ship->pos;
    (void)resolve_ship_circle_pushback(npc->ship, center, radius);
    return v2_dist_sq(before, npc->ship->pos) > 0.001f;
}

static float npc_station_nav_envelope_radius(const station_t *st) {
    if (station_has_yard_berths(st)) return station_collision_envelope_radius(st) + 100.0f;
    int max_ring = station_max_ring(st);
    float r = (max_ring >= 1 && max_ring <= STATION_NUM_RINGS)
        ? STATION_RING_RADIUS[max_ring] + 220.0f
        : st->dock_radius + 220.0f;
    return (r > st->dock_radius) ? r : st->dock_radius;
}

static bool npc_point_inside_station_nav_envelope(const station_t *st, vec2 p) {
    float r = npc_station_nav_envelope_radius(st);
    return v2_dist_sq(p, st->pos) <= r * r;
}

static int npc_station_entry_road_ring(const station_t *st) {
    int road_ring = station_max_ring(st);
    while (road_ring > 1 && ring_module_count(st, road_ring) <= 1)
        road_ring--;
    if (road_ring < 1 || road_ring > STATION_NUM_RINGS) return 0;
    if (!station_ring_open_gap_lane(st, road_ring, NULL, NULL)) return 0;
    return road_ring;
}

static vec2 npc_station_entry_inner_target(const station_t *st) {
    int road_ring = npc_station_entry_road_ring(st);
    if (road_ring <= 0) return station_entry_target(st, st->pos);
    float r = STATION_RING_RADIUS[road_ring] - 90.0f;
    if (r < st->radius + 90.0f) r = st->radius + 90.0f;
    return station_ring_open_gap_lane_pos(st, road_ring, r);
}

static vec2 npc_station_entry_stage_target(const station_t *st, vec2 ship_pos,
                                           vec2 want_target) {
    if (station_has_yard_berths(st)) {
        float outer = station_collision_envelope_radius(st) + 80.0f;
        if (v2_dist_sq(ship_pos, st->pos) > outer * outer &&
            v2_dist_sq(want_target, st->pos) < outer * outer) {
            vec2 entry = station_entry_target(st, ship_pos);
            if (v2_dist_sq(ship_pos, entry) > 140.0f * 140.0f) return entry;
        }
        return want_target;
    }
    int outer_ring = station_max_ring(st);
    int road_ring = npc_station_entry_road_ring(st);
    if (outer_ring <= 1 || road_ring <= 0) return want_target;

    vec2 rel = v2_sub(ship_pos, st->pos);
    float ship_r = v2_len(rel);
    float target_r = v2_len(v2_sub(want_target, st->pos));
    if (target_r >= STATION_RING_RADIUS[outer_ring] + 20.0f)
        return want_target;

    vec2 outer = station_entry_target(st, ship_pos);
    if (ship_r > STATION_RING_RADIUS[outer_ring] + 80.0f &&
        v2_dist_sq(ship_pos, outer) > 140.0f * 140.0f) {
        return outer;
    }

    vec2 inner = npc_station_entry_inner_target(st);
    float inner_gate = STATION_RING_RADIUS[road_ring] - 70.0f;
    if (inner_gate < st->radius + 90.0f) inner_gate = st->radius + 90.0f;
    if (ship_r > inner_gate) {
        return inner;
    }

    return want_target;
}

/* Treat station rings as traffic envelopes. If an NPC is inside any
 * station and its desired target is outside that station, first route
 * to that station's dock exit. Conversely, if the desired target is an
 * internal station work point and the NPC is outside that station,
 * route to the outer roadway first. This covers haulers leaving a
 * non-home destination after unloading and miners returning to a
 * furnace/hopper midpoint with a fragment in tow. */
static vec2 npc_target_routed_through_station_docks(const world_t *w,
                                                    const npc_ship_t *npc,
                                                    vec2 want_target) {
    int exit_station = -1;
    float best_exit_d = 1e18f;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_collides(st)) continue;
        /* The four-module refinery has no outer ring. A forced exit makes
         * miners turn around each time they clear the dock. */
        if (npc->state == NPC_STATE_TRAVEL_TO_ASTEROID && st->module_count == 4 &&
            station_has_refinery_cluster(st)) continue;
        bool ship_inside = npc_point_inside_station_nav_envelope(st, npc->ship->pos);
        bool target_inside = npc_point_inside_station_nav_envelope(st, want_target);
        if (!ship_inside || target_inside) continue;
        float d = v2_dist_sq(npc->ship->pos, st->pos);
        float clearance = station_collision_envelope_radius(st) + 100.0f;
        if (d > clearance * clearance) continue;
        if (d < best_exit_d) {
            best_exit_d = d;
            exit_station = s;
        }
    }
    if (exit_station >= 0) {
        const station_t *st = &w->stations[exit_station];
        vec2 outer = station_entry_target(st, npc->ship->pos);
        if (v2_dist_sq(npc->ship->pos, outer) < 180.0f * 180.0f)
            return want_target;
        return station_exit_target(st, npc->ship->pos);
    }

    int entry_station = -1;
    float best_entry_d = 1e18f;
    vec2 best_entry_target = want_target;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_collides(st)) continue;
        bool target_inside = npc_point_inside_station_nav_envelope(st, want_target);
        if (!target_inside) continue;
        vec2 staged_target = npc_station_entry_stage_target(st, npc->ship->pos,
                                                            want_target);
        if (v2_dist_sq(staged_target, want_target) < 1.0f) continue;
        float d = v2_dist_sq(want_target, st->pos);
        if (d < best_entry_d) {
            best_entry_d = d;
            entry_station = s;
            best_entry_target = staged_target;
        }
    }
    if (entry_station >= 0) {
        return best_entry_target;
    }

    return want_target;
}

static bool npc_reached_station_dock_lane(const npc_ship_t *npc,
                                          const station_t *st,
                                          vec2 dock_lane) {
    float lane_r = 90.0f;
    if (v2_dist_sq(npc->ship->pos, dock_lane) < lane_r * lane_r) return true;

    if (!station_has_yard_berths(st) && station_max_ring(st) > 1 &&
        v2_len(npc->ship->vel) < 130.0f) {
        vec2 outer = station_entry_target(st, npc->ship->pos);
        if (v2_dist_sq(npc->ship->pos, outer) < 130.0f * 130.0f)
            return true;
        vec2 inner = npc_station_entry_inner_target(st);
        if (v2_dist_sq(npc->ship->pos, inner) < 130.0f * 130.0f)
            return true;
    }
    return false;
}

static bool npc_near_station_collision_envelope(const npc_ship_t *npc,
                                                const station_t *st,
                                                float ship_r) {
    float reach = station_collision_envelope_radius(st) + ship_r;
    return v2_dist_sq(npc->ship->pos, st->pos) <= reach * reach;
}

static void npc_resolve_station_collisions(world_t *w, npc_ship_t *npc) {
    const hull_def_t *hull = npc_hull_def(npc);
    float ship_r = hull->ship_radius;
    bool any_push = false;
    for (int i = 0; i < MAX_STATIONS; i++) {
        station_t *st = &w->stations[i];
        if (!station_collides(st)) continue;
        if (!npc_near_station_collision_envelope(npc, st, ship_r)) continue;

        station_geom_t geom;
        station_build_geom(st, &geom);

        /* Core: empty space, no collision */

        /* Module circles */
        for (int ci = 0; ci < geom.circle_count; ci++) {
            if (resolve_npc_circle(npc, geom.circles[ci].center,
                                   geom.circles[ci].radius)) {
                any_push = true;
            }
        }

        for (int ci = 0; ci < geom.corridor_count; ci++) {
            vec2 before = npc->ship->pos;
            resolve_ship_corridor_pushback(npc->ship, &geom.corridors[ci]);
            if (v2_dist_sq(before, npc->ship->pos) > 0.001f) any_push = true;
        }
    }
    /* Any corridor push means our cached A* path is leading us into
     * walls — force a replan so the next tick's flight_steer_to picks
     * a fresh route around the obstacle. Without this the NPC parks
     * against the wall, since path-following keeps pointing at the
     * same target and the forward-clearance brake bottoms out. */
    if (any_push) {
        int slot = (int)(npc - w->npc_ships);
        if (slot >= 0 && slot < MAX_NPC_SHIPS) {
            nav_force_replan(nav_npc_path(slot));
        }
    }
}

static void npc_resolve_asteroid_collisions(world_t *w, npc_ship_t *npc,
                                              npc_contacts_t *contacts) {
    int towed = npc_towed_fragment_index(npc);
    int first = npc_contacts_first(contacts, w->asteroids, npc->ship->pos,
                                   ship_hull_def(npc->ship)->ship_radius, towed);
    for (int i = first; i < MAX_ASTEROIDS; i++) {
        if (i == towed) continue;  /* tow physics owns this fragment */
        asteroid_t *a = &w->asteroids[i];
        if (!a->active) continue;
        /* Fragments (collectible-tier) collide too — a thrown or
         * tractored ore chunk should hit an NPC the same way it hits a
         * player. Geometry + mass-equal bounce live in sim_ship; only
         * NPC-specific damage routing layers on top. Unconditional
         * writeback so the geometric push-out lands even when the
         * contact is separating (impact=0, no damage but ship was
         * still moved out of overlap). */
        float impact = resolve_ship_asteroid_pushback(npc->ship, a);
        if (impact <= 0.0f) continue;

        bool attributed = asteroid_is_ballistic(a);
        uint8_t thrown_token[8] = {0};
        if (attributed) {
            memcpy(thrown_token, a->thrown_by_token, sizeof(thrown_token));
            asteroid_clear_thrown(a);
        }

        float size_mult = a->radius / 30.0f;
        if (size_mult < 0.5f) size_mult = 0.5f;
        if (size_mult > 2.5f) size_mult = 2.5f;
        float dmg = collision_damage_for(impact, size_mult);
        if (dmg <= 0.0f) continue;
        int npc_slot = (int)(npc - w->npc_ships);
        if (attributed) {
            apply_npc_ship_damage_attributed(w, npc_slot, dmg,
                thrown_token, DEATH_CAUSE_THROWN_ROCK);
        } else {
            apply_npc_ship_damage(w, npc_slot, dmg);
        }
    }
}

/* Find nearest active station with a dock module. Returns 0 as fallback. */
static int nearest_active_dock_station(const world_t *w, vec2 pos) {
    int best = 0;
    float best_d = 1e18f;
    for (int s = 0; s < MAX_STATIONS; s++) {
        if (!station_is_active(&w->stations[s])) continue;
        if (!station_has_module(&w->stations[s], MODULE_DOCK)) continue;
        float d = v2_dist_sq(pos, w->stations[s].pos);
        if (d < best_d) { best_d = d; best = s; }
    }
    return best;
}

static bool station_is_hauler_logistics_node(const station_t *st) {
    return st && station_exists(st) && !st->planned && !st->scaffold &&
           station_provides_docking(st);
}

static void npc_validate_stations(world_t *w, npc_ship_t *npc) {
    if (npc->home_station < 0 || npc->home_station >= MAX_STATIONS ||
        !station_is_hauler_logistics_node(&w->stations[npc->home_station]))
        npc->home_station = nearest_active_dock_station(w, npc->ship->pos);
    if (npc->dest_station < 0 || npc->dest_station >= MAX_STATIONS)
        npc->dest_station = npc->home_station;
    /* Scaffold-tow contracts can deliver to planned stations (blueprints).
     * Ordinary hauling may also target off-relay docks like Blackglass. */
    else if (npc->pickup_action != NPC_PICKUP_ACTION_SCAFFOLD_TOW &&
             !station_is_hauler_logistics_node(&w->stations[npc->dest_station]))
        npc->dest_station = npc->home_station;
    if (npc->pickup_station < 0 || npc->pickup_station >= MAX_STATIONS ||
        !station_is_hauler_logistics_node(&w->stations[npc->pickup_station])) {
        npc->pickup_station = -1;
        npc->pickup_commodity = COMMODITY_COUNT;
        npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
    }
}

static bool npc_hauler_pickup_pending(const npc_ship_t *npc) {
    if (!npc) return false;
    if (npc->pickup_station < 0 || npc->pickup_station >= MAX_STATIONS)
        return false;
    if (npc->pickup_commodity < COMMODITY_RAW_ORE_COUNT ||
        npc->pickup_commodity >= COMMODITY_COUNT)
        return false;
    return npc_finished_cargo_total(npc) < 0.01f;
}

static int npc_hauler_current_target_station(const npc_ship_t *npc) {
    if (!npc) return -1;
    if (npc_hauler_pickup_pending(npc))
        return npc->pickup_station;
    return npc->dest_station;
}

static int npc_hauler_load_from_source(world_t *w,
                                       int npc_slot,
                                       npc_ship_t *npc,
                                       ship_t *hauler_ship,
                                       int source_station,
                                       int dest_station,
                                       commodity_t commodity,
                                       contract_t *selected_contract) {
    if (!w || !npc) return 0;
    if (source_station < 0 || source_station >= MAX_STATIONS) return 0;
    if (dest_station < 0 || dest_station >= MAX_STATIONS) return 0;
    if (commodity < COMMODITY_RAW_ORE_COUNT || commodity >= COMMODITY_COUNT)
        return 0;
    station_t *src = &w->stations[source_station];
    contract_t *ct = selected_contract
        ? selected_contract
        : hauler_pickup_contract_for_delivery(w, npc, dest_station, commodity,
                                              &src->manifest);
    if (!ct) return 0;
    contract_t staged_claim = {0};
    if (!npc_contract_stage_claim(
            w, npc, ct, &staged_claim)) {
        return 0;
    }
    float carried = npc_finished_cargo_total(npc);
    float space = ship_bulk_capacity(npc->ship) - carried;
    int take_units = npc_hauler_takeable_units_at_source(src, ct);
    int space_units = (int)floorf(space + 0.0001f);
    if (take_units > space_units) take_units = space_units;
    if (take_units <= 0) return 0;
    if (!hauler_ship) return 0;
    int moved = hauler_load_station_units_for_contract(
        w, npc_slot, source_station, src, hauler_ship,
        ct, take_units);
    if (moved > 0) {
        contract_ownership_commit_staged_claim(
            ct, &staged_claim);
        station_finished_sync(src, commodity);
        ship_finished_sync(hauler_ship, commodity);
    }
    return moved;
}

static int npc_consume_trusted_scaffold_frames(
    world_t *w, int station_idx, int requested) {
    if (!w || station_idx < 0 ||
        station_idx >= w->station_count ||
        station_idx >= MAX_STATIONS || requested <= 0) {
        return 0;
    }
    station_t *station = &w->stations[station_idx];
    int consumed = 0;
    while (consumed < requested) {
        int selected = -1;
        for (uint16_t i = 0; i < station->manifest.count; i++) {
            const cargo_unit_t *candidate =
                &station->manifest.units[i];
            if (candidate->commodity !=
                (uint8_t)COMMODITY_FRAME) continue;
            cargo_receipt_station_evaluation_t evaluated =
                cargo_receipt_evaluate_at_station(
                    w, station_idx, candidate,
                    npc_cargo_store_chain_at(
                        &station->cargo_store, i));
            if (!evaluated.accepted) continue;
            selected = (int)i;
            break;
        }
        if (selected < 0) break;

        cargo_store_t staged = {0};
        if (!cargo_store_clone(
                &staged, &station->cargo_store)) break;
        cargo_unit_t unit = {0};
        cargo_receipt_chain_t chain = {0};
        if (!cargo_store_remove_with_chain(
                &staged, (uint16_t)selected,
                &unit, &chain)) {
            cargo_store_cleanup(&staged);
            break;
        }
        float progress_after = scaffold_progress_for_units(
            scaffold_units_delivered(station) + 1);
        chain_payload_construction_t payload = {0};
        memcpy(payload.cargo_pub, unit.pub,
               sizeof(payload.cargo_pub));
        payload.target_kind = CONSTRUCTION_TARGET_STATION;
        payload.station_index = (uint8_t)station_idx;
        payload.module_index = 0xff;
        payload.module_type = 0xff;
        payload.commodity = COMMODITY_FRAME;
        payload.deliverer = CONSTRUCTION_DELIVERER_NPC;
        payload.target_id = (uint64_t)station_idx;
        payload.contributed_units = 1.0f;
        payload.progress_after = progress_after;
        if (chain_log_emit(
                w, station, CHAIN_EVT_CONSTRUCTION,
                &payload, sizeof(payload)) == 0) {
            cargo_store_cleanup(&staged);
            break;
        }
        cargo_store_cleanup(&station->cargo_store);
        station->cargo_store = staged;
        memset(&staged, 0, sizeof(staged));
        station->manifest_dirty = true;
        station->scaffold_progress = progress_after;
        consumed++;
    }
    if (consumed > 0)
        station_finished_sync(station, COMMODITY_FRAME);
    return consumed;
}

static void step_hauler(world_t *w, npc_ship_t *npc, int n, float dt) {
    ship_t *hauler_ship = world_npc_ship_for(w, n);
    switch (npc->state) {
    case NPC_STATE_DOCKED: {
        npc->state_timer -= dt;
        npc->ship->vel = v2(0.0f, 0.0f);
        if (npc->state_timer <= 0.0f) {
            /* Dock-contact gossip exchanges the bounded ship and station
             * knowledge views. */
            gossip_dock_handshake(w, npc->home_station,
                                  &npc->ship->knowledge);
            gossip_hnn_exchange(w, npc->home_station, npc);

            /* Contract-driven routing: scan only the NPC's own bounded
             * memory of contract summaries — no peer-station radio.
             * SKIP contracts whose station_index is our own home —
             * a self-delivery is zero-distance, scores dist=1 = max
             * possible price/dist, and would always win the race. The
             * bug it caused: Prospect issues a P6 kit-import contract
             * for itself; Prospect haulers loaded local stock and
             * "delivered" it back to Prospect, never carrying ferrite
             * ingots out to Kepler. */
            npc_job_offer_t best_offer;
            bool has_offer = npc_choose_hauler_offer(w, npc, hauler_ship,
                                                     &best_offer);

            npc->pickup_station = -1;
            npc->pickup_commodity = COMMODITY_COUNT;
            npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
            if (has_offer && best_offer.contract) {
                npc_begin_hauler_offer(w, n, npc, hauler_ship, &best_offer);
            }
            /* If no carried contract knowledge was fillable, the
             * hauler stays docked. Under the gossip-contract model the
             * hauler only acts on intel it has heard about via prior
             * dock contact — no peer-station scan, no surplus-push
             * stopgap. Idle haulers re-handshake at home each dock
             * cycle and pick up whatever new gossip arrives. */
            float total_carried = ship_total_cargo(npc->ship);
            if (total_carried < 0.01f) {
                /* No cargo loaded — stay docked at home and wait for
                 * stock or a contract. Do NOT migrate home_station to
                 * wherever surplus happens to be: an earlier version
                 * did that and every hauler in the world converged on
                 * the highest-stock station (Helios), permanently
                 * stalling the inter-station chain. Haulers belong to
                 * their spawn station; the auto-respawn loop replaces
                 * dead slots if a station's roster ever drops to zero. */
                npc->state_timer = HAULER_DOCK_TIME;
            } else {
                npc->state = NPC_STATE_TRAVEL_TO_DEST;
            }
        }
        break;
    }
    case NPC_STATE_TRAVEL_TO_DEST: {
        int target_station = npc_hauler_current_target_station(npc);
        if (target_station < 0 || target_station >= MAX_STATIONS ||
            !station_is_hauler_logistics_node(&w->stations[target_station])) {
            npc->pickup_station = -1;
            npc->pickup_commodity = COMMODITY_COUNT;
            npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
            npc->state = NPC_STATE_RETURN_TO_STATION;
            break;
        }
        station_t *dest = &w->stations[target_station];
        vec2 dock_lane = station_approach_target(dest, npc->ship->pos);
        vec2 approach = npc_target_routed_through_station_docks(w, npc, dock_lane);
        npc_steer_with_path(w, n, npc, approach, /*thrust_scale=*/1.0f, dt);
        npc_apply_physics(npc, dt, w);
        if (npc_reached_station_dock_lane(npc, dest, dock_lane)) {
            npc->ship->vel = v2(0.0f, 0.0f);
            npc->ship->pos = dock_lane;
            npc->state = NPC_STATE_UNLOADING;
            npc->state_timer = HAULER_LOAD_TIME;
        }
        break;
    }
    case NPC_STATE_UNLOADING: {
        npc->state_timer -= dt;
        npc->ship->vel = v2(0.0f, 0.0f);
        if (npc->state_timer <= 0.0f) {
            int dock_station = npc_hauler_current_target_station(npc);
            if (dock_station < 0 || dock_station >= MAX_STATIONS) {
                dock_station = npc->dest_station;
            }
            /* Dock-contact gossip with the destination station: ship
             * brings any contracts it picked up at home (or earlier
             * docks) and learns the dest's open demands. This is how
             * intel propagates one hop per round-trip. */
            gossip_dock_handshake(w, dock_station,
                                  &npc->ship->knowledge);
            gossip_hnn_exchange(w, dock_station, npc);

            if (npc_hauler_pickup_pending(npc) &&
                dock_station == npc->pickup_station) {
                contract_t *delivery_ct = NULL;
                int delivery_ci = npc_delivery_contract_index_for_route(
                    w, npc, npc->pickup_station, npc->dest_station,
                    npc->pickup_commodity, &delivery_ct);
                int moved = 0;
                if (npc->pickup_action == (uint8_t)CONTRACT_DELIVERY &&
                    delivery_ci >= 0 && delivery_ct) {
                    moved = npc_delivery_pickup_from_origin(w, n, npc,
                                                            hauler_ship,
                                                            delivery_ct,
                                                            delivery_ci);
                }
                if (moved <= 0) {
                    moved = npc_hauler_load_from_source(w, n, npc, hauler_ship,
                                                        npc->pickup_station,
                                                        npc->dest_station,
                                                        npc->pickup_commodity,
                                                        NULL);
                }
                if (moved <= 0) {
                    npc_emit_station_risk_memory(w, npc,
                                                 &w->stations[npc->pickup_station],
                                                 npc->pickup_station,
                                                 npc->pickup_action,
                                                 npc->pickup_commodity,
                                                 1.0f);
                }
                npc->pickup_station = -1;
                npc->pickup_commodity = COMMODITY_COUNT;
                npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
                if (moved > 0) {
                    npc->state = NPC_STATE_TRAVEL_TO_DEST;
                } else {
                    npc->state = NPC_STATE_RETURN_TO_STATION;
                }
                break;
            }

            int unload_station = npc->dest_station;
            station_t *dest = &w->stations[unload_station];
            (void)npc_delivery_try_deliver_bound_cargo(w, n, npc,
                                                       hauler_ship,
                                                       unload_station);
            if (hauler_ship) {
                for (int i = COMMODITY_RAW_ORE_COUNT; i < COMMODITY_COUNT; i++) {
                    commodity_t cargo = (commodity_t)i;
                    contract_t *ct = hauler_delivery_contract(
                        w, npc, npc->dest_station, cargo,
                        &hauler_ship->manifest);
                    if (!ct) continue;
                    int held = contract_fit_manifest_count(ct,
                                                           &hauler_ship->manifest);
                    if (held <= 0) continue;
                    int needed = (int)floorf(ct->quantity_needed + 0.0001f);
                    if (needed <= 0) continue;
                    int space_units = station_finished_room_units_for_hauler(
                        dest, cargo, MAX_PRODUCT_STOCK);
                    if (space_units <= 0) continue;
                    int request = held < space_units ? held : space_units;
                    if (request > needed) request = needed;
                    float payout = 0.0f;
                    int moved = hauler_unload_ship_units_for_contract(
                        w, n, hauler_ship, unload_station,
                        dest, ct, request, &payout);
                    if (moved <= 0) continue;
                    station_finished_sync(dest, cargo);
                    ship_finished_sync(hauler_ship, cargo);
                    ct->quantity_needed -= (float)moved;
                    if (ct->quantity_needed < 0.0f) ct->quantity_needed = 0.0f;
                    npc_emit_route_success_memory(w, npc, dest, cargo,
                                                  moved, payout);
                    if (ct->quantity_needed <= 0.01f)
                        ct->active = false;
                }
            }
            if (npc_delivery_clear_origin_proofs(w, n, npc, hauler_ship,
                                                 unload_station) > 0) {
                npc->dest_station = npc->home_station;
            }
            /* Hauler also feeds delivered stock into scaffold station/modules. */
            if (dest->scaffold || dest->module_count > 0) {
                if (dest->scaffold) {
                    int held = station_finished_count(dest, COMMODITY_FRAME);
                    int needed = scaffold_units_needed(dest);
                    int request = held < needed ? held : needed;
                    int delivered =
                        npc_consume_trusted_scaffold_frames(
                            w, unload_station, request);
                    if (delivered > 0) {
                        if (dest->scaffold_progress >= 1.0f)
                            activate_outpost(w, npc->dest_station,
                                                     OUTPOST_COMPLETION_NPC_DELIVERY,
                                                     NULL);
                    }
                }
                /* Feed the station cargo store directly into scaffolded
                 * modules. There is no temporary ship or float mirror. */
                (void)step_module_delivery(w, dest, npc->dest_station,
                                           NULL, COMMODITY_COUNT);
            }
            npc->state = NPC_STATE_RETURN_TO_STATION;
        }
        break;
    }
    case NPC_STATE_RETURN_TO_STATION: {
        station_t *home = &w->stations[npc->home_station];
        vec2 dock_lane = station_approach_target(home, npc->ship->pos);
        vec2 approach_home = npc_target_routed_through_station_docks(w, npc, dock_lane);
        npc_steer_with_path(w, n, npc, approach_home, /*thrust_scale=*/1.0f, dt);
        npc_apply_physics(npc, dt, w);
        if (npc_reached_station_dock_lane(npc, home, dock_lane)) {
            npc->ship->vel = v2(0.0f, 0.0f);
            npc->ship->pos = dock_lane;
            npc->state = NPC_STATE_DOCKED;
            npc->state_timer = HAULER_DOCK_TIME;
            /* Dock auto-repair: NPC owes the home station for the
             * kits it consumes. Closed loop:
             *   1. NPC delivers a contract -> dest station credits its
             *      ledger from credit_pool (ledger_earn_from_pool).
             *   2. NPC docks at home with hull damage -> home applies
             *      kits up to (kits in stock, hull missing) and
             *      force-debits the NPC's ledger for the cost.
             *
             * Force-debit so a damaged hauler ALWAYS gets repaired
             * even if its balance is empty — the debt persists and
             * gets paid back as the hauler completes future contracts.
             * Otherwise a single bad scrape could permanently strand
             * a fresh drone with no income path. The home dock still
             * needs kits in stock; if not, no repair this cycle. */
            float max_h = npc_max_hull(npc);
            ship_t *ship = npc->ship;
            float cur_hull = ship->hull;
            if (cur_hull < max_h - 0.5f
                && station_has_module(home, MODULE_DOCK)) {
                int kits = station_finished_count(home, COMMODITY_REPAIR_KIT);
                int missing = (int)ceilf(max_h - cur_hull);
                int apply = kits < missing ? kits : missing;
                if (apply > 0) {
                    int drained = station_finished_drain(home, COMMODITY_REPAIR_KIT, apply);
                    if (drained > 0) {
                        apply = drained;
                        float kit_price = station_sell_price(home, COMMODITY_REPAIR_KIT);
                        if (kit_price < 0.01f) kit_price = 1.0f;
                        float cost = (float)apply * kit_price;
                        /* Force-debit -> balance can go negative, station
                         * still gets credited. Hauler pays it back over
                         * subsequent deliveries. */
                        ledger_force_debit(home, npc->session_token, cost, ship);
                        ship->hull += (float)apply;
                        if (ship->hull > max_h) ship->hull = max_h;
                    }
                }
            }
            /* Wear-and-tear maintenance: each home-dock visit consumes
             * one repair kit regardless of damage. This is the baseline
             * demand that keeps kits flowing through the economy --
             * without it, Prospect's kit shelf never drains (haulers
             * rarely take real damage), kit-import contracts never
             * trip, and the inter-station chain stalls. Force-debit so
             * the hauler is on the hook for upkeep just like a repair. */
            if (station_has_module(home, MODULE_DOCK)
                && station_finished_count(home, COMMODITY_REPAIR_KIT) >= 1) {
                if (station_finished_drain(home, COMMODITY_REPAIR_KIT, 1) <= 0)
                    break;
                float kit_price = station_sell_price(home, COMMODITY_REPAIR_KIT);
                if (kit_price < 0.01f) kit_price = 1.0f;
                ledger_force_debit(home, npc->session_token, kit_price, ship);
            }
        }
        break;
    }
    default:
        npc->state = NPC_STATE_DOCKED;
        npc->state_timer = HAULER_DOCK_TIME;
        break;
    }
}

/* Find an open ring slot at any active player outpost that matches the
 * given module type. Used by scaffold-tow contracts to pick a delivery
 * destination for a loose scaffold. Returns -1 if none. */
static int find_destination_for_scaffold(const world_t *w, module_type_t type,
                                        int exclude_station) {
    /* Pass 1: active outposts with a placement plan for this type.
     * Planned outposts are only valid for SIGNAL_RELAY below; otherwise
     * a hopper/furnace can accidentally become the founding scaffold. */
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        if (s == exclude_station) continue;
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        for (int p = 0; p < st->placement_plan_count; p++) {
            if (st->placement_plans[p].type == type) return s;
        }
    }
    /* Pass 2: any active outpost with at least one open ring slot. */
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        if (s == exclude_station) continue;
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        for (int ring = 1; ring <= STATION_NUM_RINGS; ring++) {
            if (ring > 1 && !ring_has_dock(st, ring - 1)) continue;
            if (station_ring_free_slot(st, ring, STATION_RING_SLOTS[ring]) >= 0)
                return s;
        }
    }
    /* Pass 3: SIGNAL_RELAY is special — it founds new outposts. If the
     * player has a planned (ghost) outpost waiting, deliver the relay
     * there even without an explicit placement plan, so the chicken-
     * and-egg of "first relay needs an outpost that needs a relay" is
     * resolved by the drone. */
    if (type == MODULE_SIGNAL_RELAY) {
        for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
            if (s == exclude_station) continue;
            const station_t *st = &w->stations[s];
            if (st->planned) return s;
        }
    }
    return -1;
}

/* Find a loose scaffold near this NPC's home station that has a known
 * destination. Returns scaffold index or -1. */
static int find_loose_scaffold_for_tow(const world_t *w, const npc_ship_t *npc) {
    const station_t *home = &w->stations[npc->home_station];
    const float pickup_range_sq = 4000.0f * 4000.0f;
    int best = -1;
    float best_d = 1e18f;
    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        const scaffold_t *sc = &w->scaffolds[i];
        if (!sc->active) continue;
        if (sc->state != SCAFFOLD_LOOSE) continue;
        /* Skip scaffolds being towed by a player or another drone */
        if (scaffold_has_tractor(sc)) continue;
        /* Must be near the home shipyard */
        float d_home = v2_dist_sq(sc->pos, home->pos);
        if (d_home > pickup_range_sq) continue;
        /* Must have a place to deliver (not back to home station) */
        if (find_destination_for_scaffold(w, sc->module_type, npc->home_station) < 0) continue;
        if (d_home < best_d) { best_d = d_home; best = i; }
    }
    return best;
}

/* Scaffold tow contract: selected by the neural worker planner, then
 * executed by a hauler-class worker. Reuses the existing NPC state enum
 * but interprets the states for scaffold-tow logic.
 *
 *   TRAVEL_TO_ASTEROID → fly to scaffold position (ASTEROID = "thing to grab")
 *   TRAVEL_TO_DEST → tow it to destination outpost
 *   RETURN_TO_STATION → fly back to home shipyard
 */
static void step_scaffold_tow_contract(world_t *w, npc_ship_t *npc, int n, float dt) {
    /* If we lost our towed scaffold mid-flight (destroyed, snapped early,
     * picked up by a player), drop back to idle. */
    if (npc->ship->towed_scaffold >= 0) {
        scaffold_t *sc = &w->scaffolds[npc->ship->towed_scaffold];
        if (!sc->active || sc->state == SCAFFOLD_PLACED ||
            sc->state == SCAFFOLD_SNAPPING ||
            scaffold_tractor_npc(sc) != n) {
            world_tow_links_refresh(w);
            if (npc->state == NPC_STATE_TRAVEL_TO_DEST ||
                npc->state == NPC_STATE_UNLOADING) {
                npc->state = NPC_STATE_RETURN_TO_STATION;
            }
        }
    }

    switch (npc->state) {
    case NPC_STATE_DOCKED: {
        npc->ship->vel = v2(0.0f, 0.0f);
        npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
        npc->pickup_station = -1;
        npc->pickup_commodity = COMMODITY_COUNT;
        npc->target_asteroid = -1;
        break;
    }
    case NPC_STATE_TRAVEL_TO_ASTEROID: {
        if (npc->target_asteroid < 0 || npc->target_asteroid >= MAX_SCAFFOLDS) {
            npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
            npc->pickup_station = -1;
            npc->pickup_commodity = COMMODITY_COUNT;
            npc->state = NPC_STATE_DOCKED;
            npc->state_timer = HAULER_DOCK_TIME;
            break;
        }
        scaffold_t *sc = &w->scaffolds[npc->target_asteroid];
        if (!sc->active || sc->state != SCAFFOLD_LOOSE ||
            scaffold_has_tractor(sc)) {
            npc->target_asteroid = -1;
            npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
            npc->pickup_station = -1;
            npc->pickup_commodity = COMMODITY_COUNT;
            npc->state = NPC_STATE_DOCKED;
            npc->state_timer = HAULER_DOCK_TIME;
            break;
        }
        vec2 sc_target = npc_target_routed_through_station_docks(w, npc, sc->pos);
        npc_steer_with_path(w, n, npc, sc_target, /*thrust_scale=*/1.0f, dt);
        npc_apply_physics(npc, dt, w);
        if (v2_dist_sq(npc->ship->pos, sc->pos) < 80.0f * 80.0f) {
            /* Grab — claim the scaffold and switch to tow mode. */
            sc->state = SCAFFOLD_TOWING;
            if (!world_scaffold_set_npc_tractor(
                    w, npc->target_asteroid, n)) {
                sc->state = SCAFFOLD_LOOSE;
                break;
            }
            int dest = find_destination_for_scaffold(w, sc->module_type, npc->home_station);
            if (dest < 0) {
                /* Destination vanished while we were en route; drop and reset */
                world_scaffold_clear_tractor(w, npc->target_asteroid);
                sc->state = SCAFFOLD_LOOSE;
                npc->target_asteroid = -1;
                npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
                npc->pickup_station = -1;
                npc->pickup_commodity = COMMODITY_COUNT;
                npc->state = NPC_STATE_DOCKED;
                npc->state_timer = HAULER_DOCK_TIME;
                break;
            }
            npc->dest_station = dest;
            npc->state = NPC_STATE_TRAVEL_TO_DEST;
        }
        break;
    }
    case NPC_STATE_TRAVEL_TO_DEST: {
        if (npc->ship->towed_scaffold < 0 ||
            npc->dest_station < 0 || npc->dest_station >= MAX_STATIONS) {
            npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
            npc->pickup_station = -1;
            npc->pickup_commodity = COMMODITY_COUNT;
            npc->state = NPC_STATE_RETURN_TO_STATION;
            break;
        }
        scaffold_t *sc = &w->scaffolds[npc->ship->towed_scaffold];
        station_t *dest = &w->stations[npc->dest_station];
        /* Worker scaffolds use the same ship/body tractor as every other
         * physical tow; only their body drag and speed limit specialize it. */
        towable_body_t scaffold_body = {
            .pos = &sc->pos,
            .vel = &sc->vel,
            .inv_mass = 1.0f,
        };
        ship_apply_body_tow(npc->ship, &scaffold_body, dt);
        sc->vel = v2_scale(sc->vel, 1.0f / (1.0f + 3.0f * dt));
        sim_body_integrate((sim_body_t){
            .pos = &sc->pos, .vel = &sc->vel, .radius = sc->radius,
        }, dt, 1.0f);

        vec2 approach = station_approach_target(dest, npc->ship->pos);
        if (npc->home_station >= 0 && npc->home_station < MAX_STATIONS) {
            const station_t *home = &w->stations[npc->home_station];
            if (station_has_yard_berths(home) &&
                npc_point_inside_station_nav_envelope(home, npc->ship->pos) &&
                !npc_point_inside_station_nav_envelope(home, approach))
                approach = station_exit_target(home, npc->ship->pos);
        }
        npc_steer_with_path(w, n, npc, approach, /*thrust_scale=*/0.6f, dt);
        /* Speed cap while towing — heavy load */
        float spd = v2_len(npc->ship->vel);
        if (spd > 60.0f) npc->ship->vel = v2_scale(npc->ship->vel, 60.0f / spd);
        npc_apply_physics(npc, dt, w);
        float scaffold_arrival = dest->planned ? 700.0f : 600.0f;
        float sc_d = v2_dist_sq(sc->pos, dest->pos);
        if (sc_d < scaffold_arrival * scaffold_arrival) {
            /* Release — let the existing snap-to-slot logic in step_scaffolds
             * pick up the loose scaffold near the outpost ring. */
            world_scaffold_clear_tractor(w, npc->ship->towed_scaffold);
            sc->state = SCAFFOLD_LOOSE;
            npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
            npc->pickup_station = -1;
            npc->pickup_commodity = COMMODITY_COUNT;
            npc->state = NPC_STATE_RETURN_TO_STATION;
        }
        break;
    }
    case NPC_STATE_RETURN_TO_STATION: {
        station_t *home = &w->stations[npc->home_station];
        vec2 dock_lane = station_approach_target(home, npc->ship->pos);
        vec2 approach = npc_target_routed_through_station_docks(w, npc, dock_lane);
        npc_steer_with_path(w, n, npc, approach, /*thrust_scale=*/1.0f, dt);
        npc_apply_physics(npc, dt, w);
        if (npc_reached_station_dock_lane(npc, home, dock_lane)) {
            npc->ship->vel = v2(0.0f, 0.0f);
            npc->ship->pos = dock_lane;
            npc->state = NPC_STATE_DOCKED;
            npc->state_timer = HAULER_DOCK_TIME;
            npc->pickup_action = (uint8_t)CONTRACT_TRACTOR;
            npc->pickup_station = -1;
            npc->pickup_commodity = COMMODITY_COUNT;
            npc->target_asteroid = -1;
        }
        break;
    }
    default:
        npc->state = NPC_STATE_DOCKED;
        npc->state_timer = HAULER_DOCK_TIME;
        break;
    }
}

/* Both industrial tugs carry one physical load. Only a ferrite load may
 * end with a folded frame shell. Check origins at the actual receiver. */
static bool shuttle_payload_verified(const world_t *w, int source, int receiver,
                                     const cargo_unit_t *units, uint16_t count) {
    if (!units) return false;
    for (uint16_t i = 0; i < count; i++) {
        const cargo_unit_t *u = &units[i];
        if (u->origin_station != source || u->quantity != 1 ||
            u->commodity != (source ? COMMODITY_FRAME : COMMODITY_FERRITE_INGOT) ||
            u->recipe_id != (source ? RECIPE_FRAME_BASIC : RECIPE_SMELT) ||
            !cargo_receipt_evaluate_physical_origin_at_station(w, receiver, u).accepted)
            return false;
        for (uint16_t j = 0; j < i; j++)
            if (!memcmp(u->pub, units[j].pub, sizeof(u->pub))) return false;
    }
    return count != 0;
}

static float shuttle_free_frames(const station_t *station) {
    return station_inventory_amount(station, COMMODITY_FRAME) -
           station->_physical_frame_shell_cache;
}

/* The press produces four frames per batch. Ship the surplus immediately,
 * even when there are only one or two frames above the reserve. */
static uint16_t shuttle_first_unit(const world_t *w, const cargo_pod_t *pod,
                                   int source, int receiver) {
    if (source == 0) return 0;
    int limit = hauler_reserve_units();
    if (receiver == CORRIDOR_WORKS) {
        float surplus = shuttle_free_frames(&w->stations[source]) - HAULER_RESERVE;
        if (surplus < 1.0f) return pod->quantity;
        if (surplus < (float)limit) limit = (int)surplus;
    }
    return pod->quantity > limit ? (uint16_t)(pod->quantity - limit) : 0;
}

static int shuttle_pickup(const world_t *w, int station, int receiver,
                          const ship_t *ship, int pinned) {
    commodity_t c = station == 0 ? COMMODITY_FERRITE_INGOT : COMMODITY_FRAME;
    if (pinned >= MAX_CARGO_PODS) return -1;
    int end = pinned >= 0 ? pinned + 1 : MAX_CARGO_PODS;
    for (int i = pinned >= 0 ? pinned : 0; i < end; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        int owner, module;
        if (!pod->active || pod->commodity != c ||
            cargo_pod_custody_station(pod) != station ||
            !cargo_pod_module_tractor_indices(pod, &owner, &module) ||
            owner != station || pod->tow_owner_quarantine_record_id ||
            pod->tow_owner_principal.kind != ACTOR_PRINCIPAL_NONE ||
            !actor_principal_is_canonical(&pod->tow_owner_principal) ||
            pod->custody_charge_total || !cargo_pod_custody_charge_anchor_valid(pod) ||
            !cargo_pod_has_exact_manifest(pod, c) ||
            !cargo_pod_module_tractor_arrived(w, pod, station, module)) continue;
        uint16_t first = shuttle_first_unit(w, pod, station, receiver);
        if (first >= pod->quantity) continue;
        int load = pod->quantity - first + (!station && pod->has_shell_frame ? 1 : 0);
        if ((!station && pod->has_shell_frame &&
             (pod->shell_frame.commodity != COMMODITY_FRAME ||
              pod->shell_frame.quantity != 1)) ||
            (float)load > ship_cargo_capacity(ship) || load > SHIP_MANIFEST_DEFAULT_CAP) continue;
        if (pinned >= 0) return i;
        if (shuttle_payload_verified(w, station, receiver, pod->manifest_units + first,
                                     (uint16_t)(pod->quantity - first))) return i;
    }
    return -1;
}

static bool shuttle_load(world_t *w, ship_t *ship, int idx, int source, int receiver) {
    cargo_pod_t *pod = &w->cargo_pods[idx];
    cargo_store_t load = {0};
    if (ship->manifest.count || !cargo_store_bootstrap(&load, SHIP_MANIFEST_DEFAULT_CAP))
        return false;
    /* The Prospect tug may already have taken frames this tick. */
    if (receiver == CORRIDOR_WORKS) world_refresh_station_physical_inventories(w);
    uint16_t first = shuttle_first_unit(w, pod, source, receiver);
    if (first >= pod->quantity) goto fail;
    if (!shuttle_payload_verified(w, source, receiver, pod->manifest_units + first,
                                  (uint16_t)(pod->quantity - first))) goto fail;
    for (uint16_t i = first; i < pod->quantity; i++) {
        const cargo_unit_t *unit = &pod->manifest_units[i];
        if (!cargo_store_push_with_chain(&load, unit, NULL)) goto fail;
    }
    if (source) {
        cargo_pod_t staged = *pod;
        for (uint16_t i = first; i < pod->quantity; i++) {
            cargo_unit_t frame;
            if (!cargo_pod_take_manifest_unit(&staged, COMMODITY_FRAME, &frame)) goto fail;
        }
        *pod = staged;
        if (!pod->active) world_cargo_pod_clear_tractor(w, idx);
    } else {
        if (pod->has_shell_frame && !cargo_store_push_with_chain(&load, &pod->shell_frame, NULL)) goto fail;
        world_cargo_pod_clear_tractor(w, idx);
        memset(pod, 0, sizeof(*pod));
        cargo_pod_clear_tractor(pod);
    }
    cargo_store_cleanup(&ship->cargo_store);
    ship->cargo_store = load;
    return true;
fail:
    cargo_store_cleanup(&load);
    return false;
}

static int shuttle_intake(const station_t *st, int dest) {
    if (dest == CORRIDOR_WORKS) return station_find_hopper_for(st, COMMODITY_FRAME);
    for (int i = 0; i < st->module_count; i++) {
        const station_module_t *m = &st->modules[i];
        if (m->scaffold) continue;
        if (dest && m->type == MODULE_FRAME_PRESS) {
            int inlet = station_find_hopper_for(st, COMMODITY_FERRITE_INGOT);
            return station_modules_adjacent(st, i, inlet) ? inlet : i;
        }
        if (!dest && m->type == MODULE_FURNACE &&
            module_instance_output(m) == COMMODITY_FERRITE_INGOT) return i;
    }
    return -1;
}

static bool shuttle_unload(world_t *w, ship_t *ship, int dest, int module) {
    int source = dest == CORRIDOR_YARD ? 0 : CORRIDOR_YARD;
    const manifest_t *cargo = &ship->manifest;
    const ship_receipts_t *receipts = ship_get_receipts_const(ship);
    if (!receipts || !receipts->chains || receipts->count != cargo->count ||
        !cargo->units || !cargo->count || (source && cargo->count > hauler_reserve_units()) ||
        cargo->count > ship_cargo_capacity(ship)) return false;
    for (uint16_t i = 0; i < cargo->count; i++)
        if (receipts->chains[i].len) return false;
    const cargo_unit_t *shell = &cargo->units[cargo->count - 1];
    bool packed = source == 0 && shell->commodity == COMMODITY_FRAME;
    uint16_t payload = packed ? (uint16_t)(cargo->count - 1) : cargo->count;
    if ((packed && shell->quantity != 1) ||
        !shuttle_payload_verified(w, source, dest, cargo->units, payload)) return false;
    commodity_t c = source == 0 ? COMMODITY_FERRITE_INGOT : COMMODITY_FRAME;
    int idx = spawn_cargo_pod_with_manifest_deterministic(
        w, ship->pos, ship->vel, c, cargo->units,
        payload, CARGO_POD_CARGO, ship->angle, 0);
    if (idx < 0) return false;
    cargo_pod_t *pod = &w->cargo_pods[idx];
    if (packed) cargo_pod_set_shell_frame(pod, shell);
    cargo_pod_set_station_custody(pod, dest);
    if (!world_cargo_pod_set_module_tractor(w, idx, dest, module)) {
        memset(pod, 0, sizeof(*pod));
        cargo_pod_clear_tractor(pod);
        return false;
    }
    cargo_store_cleanup(&ship->cargo_store);
    return true;
}

static void corridor_tug_post(world_t *w, int n, uint8_t phase, uint16_t frames) {
    /* Only the successful custody handoff belongs in the station feed.
     * Posting is best-effort. A failed radio log must never repeat a sale. */
    if (phase == CORRIDOR_ARRIVED) {
        if (w->gull.flights < UINT16_MAX) w->gull.flights++;
        char line[96];
        snprintf(line, sizeof(line), "GULL-7 brought %u Kepler frame%s through the Blackglass gap.",
                 (unsigned)frames, frames == 1 ? "" : "s");
        (void)signal_channel_post(w, CORRIDOR_WORKS, line, "");
    }
    emit_event(w, (sim_event_t){
        .type = SIM_EVENT_OPERATOR_POST, .player_id = -1,
        .operator_post = {.station = CORRIDOR_WORKS, .phase = phase,
                          .npc = (uint8_t)n, .frames = (uint8_t)frames,
                          .rescue_contract_tag = phase == CORRIDOR_DISTRESS
                              ? w->npc_ships[n].rescue_contract_tag : 0},
    });
}

static bool corridor_needs_frames(const world_t *w) {
    const station_t *home = &w->stations[CORRIDOR_WORKS];
    return corridor_open(w->stations) && shuttle_free_frames(home) < HAULER_RESERVE &&
           shuttle_intake(home, CORRIDOR_WORKS) >= 0;
}

static bool corridor_tug_busy(const world_t *w) {
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        const npc_ship_t *other = &w->npc_ships[i];
        if (other->active && other->role == NPC_ROLE_TOW &&
            other->home_station == CORRIDOR_WORKS &&
            other->state == NPC_STATE_TRAVEL_TO_DEST) return true;
    }
    return false;
}

static bool shuttle_assigned(world_t *w, const npc_ship_t *npc, int n) {
    int home = npc->home_station;
    bool helios = home == CORRIDOR_WORKS;
    const ship_t *ship = npc->ship;
    if (ship->towed_scaffold >= 0 || npc_towed_fragment_index(npc) >= 0 ||
        npc->pickup_action == NPC_PICKUP_ACTION_SCAFFOLD_TOW ||
        (npc->brain_mode != SERVER_BRAIN_MODE_NEURAL_FLIGHT &&
         npc->brain_mode != SERVER_BRAIN_MODE_CONNECTOME) ||
        !station_is_active(&w->stations[helios ? CORRIDOR_WORKS : 0]) ||
        !station_is_active(&w->stations[CORRIDOR_YARD])) return false;
    ship_asset_t *asset = world_ship_asset_by_id(w, npc->ship_asset_id);
    if (!asset || asset->destroyed || asset->status != SHIP_ASSET_STATUS_ASSIGNED ||
        asset->hull_class != HULL_CLASS_DRONE_TRACTOR || asset->loaner ||
        asset->operator_kind != SHIP_ASSET_OPERATOR_NPC || asset->operator_slot != n ||
        asset->owner_quarantine_record_id) return false;
    actor_principal_t owner;
    if (!actor_principal_from_station(w, home, &owner)) return false;
    if (!actor_principal_equal(&asset->owner_principal, &owner) &&
        !npc_has_paid_assignment(w, asset, home)) return false;
    return true;
}

/* Give a pilot room to cut. A claim alone must never park the tug:
 * use the last authoritative beam hit, not a client target hint. */
static bool corridor_pilot_cutting(const world_t *w, int n) {
    int k = w->npc_ships[n].rescue_contract_tag - 1;
    if (k < 0 || k >= MAX_CONTRACTS) return false;
    const contract_t *ct = &w->contracts[k];
    int idx = ct->target_index;
    if (!ct->active || ct->rescue_tug_tag != n + 1 ||
        ct->action != CONTRACT_FRACTURE || ct->station_index != CORRIDOR_WORKS ||
        ct->claimed_by_principal.kind != ACTOR_PRINCIPAL_PLAYER ||
        !contract_ownership_is_valid(ct) || ct->claimed_by_quarantine_record_id ||
        idx < 0 || idx >= MAX_ASTEROIDS || !w->asteroids[idx].active ||
        !contract_target_pub_is_set(ct) ||
        !contract_asteroid_target_matches(ct, &w->asteroids[idx])) return false;
    actor_resolution_result_t owner =
        world_resolve_player_principal(w, &ct->claimed_by_principal);
    if (owner.state != ACTOR_RESOLUTION_ONLINE) return false;
    const server_player_t *pilot = &w->players[owner.slot];
    return !pilot->docked && pilot->beam_active && pilot->beam_hit &&
           !pilot->beam_ineffective && pilot->hover_asteroid == idx;
}

static bool step_industry_shuttle(world_t *w, npc_ship_t *npc, int n, float dt) {
    int home = npc->home_station;
    bool helios = home == CORRIDOR_WORKS;
    if (npc->role != NPC_ROLE_TOW || (home != CORRIDOR_YARD && !helios)) return false;
    ship_t *ship = npc->ship;
    bool loaded = ship->manifest.count > 0;
    bool travelling = npc->state == NPC_STATE_TRAVEL_TO_DEST;
    /* Only dispatch on whole seconds. Check the asset on every flight tick. */
    if (!travelling && (w->tick % 120 != 0 || loaded ||
        (npc->state != NPC_STATE_IDLE && npc->state != NPC_STATE_DOCKED))) return false;
    if (!shuttle_assigned(w, npc, n)) return false;
    if (!travelling) {
        int idx = -1, source = 0;
        if (helios) {
            if (!corridor_needs_frames(w) || corridor_tug_busy(w)) return false;
            source = CORRIDOR_YARD;
            idx = shuttle_pickup(w, source, home, ship, -1);
        } else {
            const station_t *prospect = &w->stations[0];
            float frames = shuttle_free_frames(prospect);
            bool near_yard = v2_dist_sq(ship->pos, w->stations[1].pos) <
                             v2_dist_sq(ship->pos, prospect->pos);
            if (near_yard && frames < HAULER_RESERVE)
                idx = shuttle_pickup(w, 1, 0, ship, -1);
            if (idx >= 0) source = 1;
            else if (station_inventory_amount(&w->stations[1], COMMODITY_FRAME) < MAX_PRODUCT_STOCK)
                idx = shuttle_pickup(w, 0, 1, ship, -1);
            if (idx < 0 && !near_yard && frames < HAULER_RESERVE) {
                idx = shuttle_pickup(w, 1, 0, ship, -1);
                source = 1;
            }
        }
        if (idx < 0) return false;
        npc->shuttle_pod_tag = (uint8_t)(idx + 1);
        npc->dest_station = source;
        npc->state = NPC_STATE_TRAVEL_TO_DEST;
        npc->target_asteroid = -1;
        npc->state_timer = HAULER_LOAD_TIME;
    }
    int dest = npc->dest_station;
    if (helios ? dest != (loaded ? CORRIDOR_WORKS : CORRIDOR_YARD)
               : (dest < 0 || dest > 1)) return false;
    int receiver = helios ? CORRIDOR_WORKS : 1 - dest;
    int module = shuttle_intake(&w->stations[dest], dest);
    int idx = loaded ? -1 : shuttle_pickup(w, dest, receiver, ship, npc->shuttle_pod_tag - 1);
    if (helios && loaded && !npc->corridor_crossed &&
        corridor_in_lane(w->stations, ship->pos) && corridor_open(w->stations) &&
        ship->manifest.count <= hauler_reserve_units() &&
        shuttle_payload_verified(w, CORRIDOR_YARD, home, ship->manifest.units, ship->manifest.count)) {
        npc->corridor_crossed = true;
        corridor_tug_post(w, n, CORRIDOR_CROSSED, ship->manifest.count);
    }
    if (module < 0 || (!loaded && idx < 0)) {
        npc->shuttle_pod_tag = 0;
        if (!loaded) npc->state = NPC_STATE_IDLE;
        return true;
    }
    if (!loaded) npc->shuttle_pod_tag = (uint8_t)(idx + 1);
    const station_module_t *m = &w->stations[dest].modules[module];
    vec2 target = loaded ? module_world_pos_ring(&w->stations[dest], m->ring, m->slot)
                         : w->cargo_pods[idx].pos;
    float reach = loaded ? HOPPER_PULL_RANGE : ship_tractor_range(ship);
    const station_t *port = &w->stations[dest];
    bool returning = loaded && dest == 0 && station_has_refinery_cluster(port);
    bool inlet = loaded && dest == 1 && m->type == MODULE_HOPPER;
    if (returning || inlet) {
        if (returning) target = station_refinery_berth_position(port, REFINERY_FRAME_BERTH);
        reach = HOPPER_PULL_RANGE * (returning ? 0.25f : 0.5f);
        vec2 outward = v2_norm(v2_sub(target, port->pos));
        target = v2_add(target, v2_scale(outward, reach));
    }
    bool docked_pickup = false;
    if (!loaded && dest == 0) {
        int dock_station, holder;
        const station_t *st = &w->stations[dest];
        docked_pickup = cargo_pod_module_tractor_indices(&w->cargo_pods[idx], &dock_station, &holder) &&
            dock_station == dest && holder >= 0 && holder < st->module_count &&
            st->modules[holder].type == MODULE_DOCK &&
            v2_dist_sq(ship->pos, st->pos) <= st->dock_radius * st->dock_radius;
    }
    if (!docked_pickup && v2_dist_sq(ship->pos, target) > reach * reach) {
        if (helios && loaded && corridor_pilot_cutting(w, n)) {
            npc_apply_flight_cmd(npc, (flight_cmd_t){.thrust = -1.0f}, dt);
            npc_apply_physics(npc, dt, w);
            return true;
        }
        const station_t *yard = &w->stations[1];
        float radius = station_collision_envelope_radius(yard);
        if (dest != CORRIDOR_YARD && station_has_yard_berths(yard) &&
            v2_dist_sq(ship->pos, yard->pos) < radius * radius) {
            target = station_exit_target(yard, ship->pos);
        } else if (returning || (inlet && station_has_yard_berths(yard))) {
            vec2 rel = v2_sub(ship->pos, port->pos);
            vec2 radial = v2_norm(rel);
            vec2 bearing = v2_norm(v2_sub(target, port->pos));
            if (v2_dot(radial, bearing) < 0.65f) {
                /* Round the station before turning in to the exposed berth. */
                vec2 tangent = v2(-radial.y, radial.x);
                float side = v2_dot(tangent, bearing) < 0 ? -1.0f : 1.0f;
                vec2 lane = v2_add(v2_scale(radial, 0.5f), v2_scale(tangent, side * 0.8660254f));
                if (returning)
                    target = v2_add(port->pos, v2_scale(lane, v2_len(v2_sub(target, port->pos)) + reach));
                else if (v2_len_sq(rel) < radius * radius)
                    target = station_exit_target(yard, ship->pos);
                else
                    target = v2_add(yard->pos, v2_scale(lane, radius + 160.0f));
            }
        }
        npc_steer_with_path(w, n, npc, target, 1.0f, dt);
        npc_apply_physics(npc, dt, w);
        return true;
    }
    ship->vel = v2(0, 0);
    if (npc->state_timer > 0) { npc->state_timer -= dt; return true; }
    npc->shuttle_pod_tag = 0;
    if (loaded) {
        uint16_t count = ship->manifest.count;
        if (shuttle_unload(w, ship, dest, module)) {
            npc->state = NPC_STATE_IDLE;
            /* An already-loaded tug resumes delivery after a restart, but
             * only announce success for a crossing actually witnessed. */
            if (helios && npc->corridor_crossed)
                corridor_tug_post(w, n, CORRIDOR_ARRIVED, count);
            npc->corridor_crossed = false;
        }
    } else if ((!helios || corridor_needs_frames(w)) &&
               shuttle_load(w, ship, idx, dest, receiver)) {
        npc->dest_station = receiver;
        if (helios) {
            npc->corridor_crossed = false;
            corridor_tug_post(w, n, CORRIDOR_DEPARTED, ship->manifest.count);
        }
    } else {
        npc->state = NPC_STATE_IDLE;
    }
    npc->state_timer = HAULER_LOAD_TIME;
    return true;
}

/* Cooldown between auto-respawn attempts. 15 s feels recoverable
 * (full chain-wipe of 7 NPCs comes back over ~100 s) without making
 * the rocks-vs-NPC PvP feature feel toothless. */
#define NPC_RESPAWN_INTERVAL 3.0f
#define NPC_CONTACT_GOSSIP_INTERVAL_TICKS 120u

void step_npc_ships(world_t *w, float dt) {
    if (!w) return;
    if (w->tick % 120 == 0) {
        for (uint32_t i = 0; i < w->fly_purchase_count; i++) {
            const fly_purchase_t *p = &w->fly_purchases[i];
            ship_asset_t *asset = world_ship_asset_by_id(w, p->asset_id);
            if (asset) (void)ship_asset_launch_fly_worker(w, asset, p->station);
        }
    }

    /* Replenish dead haulers/miners on a slow drip. The first call
     * after world_reset waits the full interval so the seeded roster
     * isn't immediately doubled. */
    if (w->npc_respawn_timer <= 0.0f) w->npc_respawn_timer = NPC_RESPAWN_INTERVAL;
    w->npc_respawn_timer -= dt;
    if (w->npc_respawn_timer <= 0.0f) {
        w->npc_respawn_timer = NPC_RESPAWN_INTERVAL;
        (void)replenish_npc_roster(w);
    }

    /* Sponsored workers destroyed this tick, relaunched after the loop with
     * their ledger identity preserved. */
    uint32_t rebuild_assets[8];
    uint8_t rebuild_tokens[8][8];
    int16_t rebuild_home[8];
    int rebuild_count = 0;
    npc_contacts_t contacts;
    contacts.ready = false;

    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        npc_ship_t *npc = &w->npc_ships[n];
        if (!npc->active) continue;
        /* Despawn-on-destroy: the spawn loop replaces dead slots on
         * the next tick. Cargo is lost (the chain takes a hit when a
         * loaded hauler dies — that's the cost of letting them get
         * smashed by asteroids). Read ship.hull (authoritative since
         * Slice 9-11) so external damage delivered between ticks via
         * apply_npc_ship_damage despawns immediately rather than
         * limping one extra tick. */
        if (npc->ship->hull <= 0.0f) {
            SIM_LOG("[npc] %d (role=%d) destroyed — hull 0\n", n, (int)npc->role);
            npc_detach_fragment(w, n, npc);
            int scaffold_idx = npc->ship->towed_scaffold;
            if (scaffold_idx >= 0 && scaffold_idx < MAX_SCAFFOLDS &&
                scaffold_tractor_npc(&w->scaffolds[scaffold_idx]) == n) {
                world_scaffold_clear_tractor(w, scaffold_idx);
                w->scaffolds[scaffold_idx].state = SCAFFOLD_LOOSE;
            }
            if (npc->ship_asset_id != SHIP_ASSET_ID_NONE) {
                (void)world_ship_asset_sync_from_npc(w, n);
                ship_asset_t *asset = world_ship_asset_by_id(w, npc->ship_asset_id);
                if (asset && asset->provenance == SHIP_ASSET_PROVENANCE_FLY_PURCHASE) {
                    /* Sponsored worker: recover with debt rather than lose it
                     * forever, mirroring emergency_recover_ship. Charge the
                     * rebuild fee to the worker's own ledger and relaunch it
                     * preserving that identity, so its earnings repay it. */
                    int home = npc->home_station;
                    if (home < 0 || home >= MAX_STATIONS) home = 0;
                    int fee = station_spawn_fee(&w->stations[home]);
                    ledger_force_debit(&w->stations[home], npc->session_token,
                                       (float)fee, npc->ship);
                    asset->destroyed = false;
                    asset->status = SHIP_ASSET_STATUS_STORED;
                    asset->operator_kind = SHIP_ASSET_OPERATOR_NONE;
                    asset->operator_slot = -1;
                    asset->stored_ship.hull = hull_max_for_class(asset->hull_class);
                    /* Persist the ledger identity so even a deferred rebuild
                     * (or one after a restart) carries the debt. */
                    memcpy(asset->worker_token, npc->session_token, 8);
                    if (rebuild_count < (int)(sizeof(rebuild_assets) /
                                              sizeof(rebuild_assets[0]))) {
                        rebuild_assets[rebuild_count] = asset->asset_id;
                        memcpy(rebuild_tokens[rebuild_count],
                               npc->session_token, 8);
                        rebuild_home[rebuild_count] = (int16_t)home;
                        rebuild_count++;
                    }
                    SIM_LOG("[npc] %d destroyed asset=%u provenance=fly_purchase "
                            "rebuild_fee=%d charged as debt\n",
                            n, asset->asset_id, fee);
                } else if (asset) {
                    asset->destroyed = true;
                    asset->status = SHIP_ASSET_STATUS_DESTROYED;
                    asset->operator_kind = SHIP_ASSET_OPERATOR_NONE;
                    asset->operator_slot = -1;
                    SIM_LOG("[npc] %d destroyed asset=%u provenance=%u\n",
                            n, asset->asset_id, (unsigned)asset->provenance);
                }
                npc->ship_asset_id = SHIP_ASSET_ID_NONE;
                world_refresh_station_hull_inventories(w);
            }
            npc->active = false;
            character_free_for_npc(w, n);
            continue;
        }
        npc->thrusting = false;
        npc->ship->tractor_active = false;
        npc_normalize_brain_mode(npc);
        npc_enforce_role_hull(w, n, npc);
        refresh_npc_character_registration(w, n);
        npc_validate_stations(w, npc);
        if (step_industry_shuttle(w, npc, n, dt)) {
            npc_resolve_station_collisions(w, npc);
            npc_resolve_asteroid_collisions(w, npc, &contacts);
            continue;
        }
        npc_choose_assignment(w, n, npc, dt);

        /* Holographic pilots own their flight controller outside the
         * role-specific state machines. Neural checkpoint pilots keep
         * the normal miner/hauler contract state machine; their steering
         * is swapped in inside npc_steer_with_path when a model is loaded. */
        if (npc->brain_mode == SERVER_BRAIN_MODE_HOLOGRAPHIC) {
            if (npc->state != NPC_STATE_DOCKED) {
                signal_intelligence_drive_npc(w, npc, dt);
                /* Apply the brain's turn/thrust output to the ship */
                step_ship_rotation(npc->ship, dt, npc->input.turn);
                {
                    vec2 fwd = ship_forward(npc->ship->angle);
                    step_ship_thrust(npc->ship, dt, npc->input.thrust,
                                     fwd, false, 0.0f, false);
                }
                npc_apply_physics(npc, dt, w);
                npc_resolve_station_collisions(w, npc);
                npc_resolve_asteroid_collisions(w, npc, &contacts);
                continue;
            }
            /* DOCKED: fall through to state machine for dock gossip */
        }

        if (npc->pickup_action == NPC_PICKUP_ACTION_SCAFFOLD_TOW ||
            npc->ship->towed_scaffold >= 0) {
            step_scaffold_tow_contract(w, npc, n, dt);
            if (npc->state != NPC_STATE_DOCKED) {
                npc_resolve_station_collisions(w, npc);
                npc_resolve_asteroid_collisions(w, npc, &contacts);
            }
            continue;
        }

        if (npc->role == NPC_ROLE_HAULER) {
            step_hauler(w, npc, n, dt);
            if (npc->state != NPC_STATE_DOCKED) {
                npc_resolve_station_collisions(w, npc);
                npc_resolve_asteroid_collisions(w, npc, &contacts);
            }
            continue;
        }

        const hull_def_t *hull = npc_hull_def(npc);
        switch (npc->state) {
        case NPC_STATE_DOCKED: {
            npc->state_timer -= dt;
            npc->ship->vel = v2(0.0f, 0.0f);
            if (npc->state_timer <= 0.0f) {
                /* Holographic experience exchange at dock */
                gossip_hnn_exchange(w, npc->home_station, npc);

                /* Prefer towing a loose fragment over fracturing fresh
                 * rock, but only if the fragment is inside this ship's
                 * actual tractor range. NPC miners do not get a remote
                 * claim/pull channel. */
                if (npc_try_claim_loose_fragment(w, n, npc, 0.0f)) {
                    npc->state = NPC_STATE_RETURN_TO_STATION;
                    break;
                }
                /* No useful ore demand? Don't add more mass — IDLE and
                 * wait for fragments to drift through, or for the local
                 * chain to drain back into a useful state. */
                if (npc_home_has_no_ore_need(w, npc)) {
                    npc->state = NPC_STATE_IDLE;
                    npc->state_timer = 5.0f;
                    break;
                }
                int target = npc_find_mineable_asteroid(w, npc);
                if (target >= 0) {
                    npc->target_asteroid = target;
                    npc->state = NPC_STATE_TRAVEL_TO_ASTEROID;
                } else {
                    npc->state = NPC_STATE_IDLE;
                    npc->state_timer = 2.0f;
                }
            }
            break;
        }
        case NPC_STATE_TRAVEL_TO_ASTEROID: {
            if (!npc_target_valid(w, npc)) {
                /* Same fragment-first rule when the current target dies
                 * (someone else fractured it, etc.). */
                if (npc_try_claim_loose_fragment(w, n, npc, 0.0f)) {
                    npc->target_asteroid = -1;
                    npc->state = NPC_STATE_RETURN_TO_STATION;
                    break;
                }
                if (npc_home_has_no_ore_need(w, npc)) {
                    npc->target_asteroid = -1;
                    npc->state = NPC_STATE_RETURN_TO_STATION;
                    break;
                }
                int target = npc_find_mineable_asteroid(w, npc);
                if (target >= 0) npc->target_asteroid = target;
                else { npc->target_asteroid = -1; npc->state = NPC_STATE_RETURN_TO_STATION; break; }
            }
            /* Pre-empt for FRACTURE distress: a stuck hauler may have
             * posted a distress contract since we left dock. Switch
             * only if the distress target is SIGNIFICANTLY closer than
             * our current target (≥50% nearer) — keeps the response
             * fast for genuine shortcut detours but prevents thrashing
             * mid-approach when the current target is close enough that
             * any FRACTURE rock looks "closer" each tick. */
            if (npc_towed_fragment_index(npc) < 0 && npc_target_valid(w, npc)) {
                vec2 cur_pos = w->asteroids[npc->target_asteroid].pos;
                float cur_d2 = v2_dist_sq(npc->ship->pos, cur_pos);
                const float MAX_DISTRESS_PREEMPT_SQ = 2500.0f * 2500.0f;
                for (int k = 0; k < MAX_CONTRACTS; k++) {
                    if (!w->contracts[k].active) continue;
                    if (w->contracts[k].action != CONTRACT_FRACTURE) continue;
                    const contract_t *call = &w->contracts[k];
                    int idx = call->target_index;
                    if (idx < 0 || idx >= MAX_ASTEROIDS) continue;
                    const asteroid_t *rock = &w->asteroids[idx];
                    if (!rock->active || !contract_asteroid_target_matches(call, rock)) continue;
                    if (idx == npc->target_asteroid) break;
                    float new_d2 = v2_dist_sq(npc->ship->pos, rock->pos);
                    if (new_d2 > MAX_DISTRESS_PREEMPT_SQ || new_d2 >= cur_d2 * 0.25f ||
                        !mining_level_can_fracture_asteroid(npc->ship->mining_level, rock) ||
                        !npc_contract_can_claim(w, npc, call)) continue;
                    /* Finish comparing nearby calls before committing to
                     * a detour. Avoid diverting a whole convoy of miners. */
                    bool assigned = false;
                    for (int j = 0; j < MAX_NPC_SHIPS; j++) {
                        const npc_ship_t *other = &w->npc_ships[j];
                        if (j != n && other->active && other->role == NPC_ROLE_MINER &&
                            other->target_asteroid == idx) { assigned = true; break; }
                    }
                    if (!assigned) { npc->target_asteroid = idx; break; }
                }
            }
            asteroid_t *a = &w->asteroids[npc->target_asteroid];
            if (v2_dist_sq(npc->ship->pos, a->pos) < MINING_RANGE * MINING_RANGE) {
                flight_cmd_t cmd = flight_hover_near(w, npc->ship, a->pos, a->radius + 60.0f);
                npc_apply_flight_cmd(npc, cmd, dt);
            } else {
                vec2 ast_target = npc_target_routed_through_station_docks(w, npc, a->pos);
                npc_steer_with_path(w, n, npc, ast_target, /*thrust_scale=*/1.0f, dt);
            }
            npc_apply_physics(npc, dt, w);
            if (v2_dist_sq(npc->ship->pos, a->pos) < MINING_RANGE * MINING_RANGE)
                npc->state = NPC_STATE_MINING;
            break;
        }
        case NPC_STATE_MINING: {
            if (!npc_target_valid(w, npc)) {
                /* Target gone — look for a fragment to tow, or find new target */
                if (npc_towed_fragment_index(npc) >= 0) {
                    npc->state = NPC_STATE_RETURN_TO_STATION;
                } else if (npc_try_claim_loose_fragment(w, n, npc, 0.0f)) {
                    npc->state = NPC_STATE_RETURN_TO_STATION;
                } else if (npc_home_has_no_ore_need(w, npc)) {
                    /* Hopper full and no fragment in range — head home
                     * and IDLE there until the smelter drains. */
                    npc->state = NPC_STATE_RETURN_TO_STATION;
                } else {
                    int target = npc_find_mineable_asteroid(w, npc);
                    if (target >= 0) { npc->target_asteroid = target; npc->state = NPC_STATE_TRAVEL_TO_ASTEROID; }
                    else npc->state = NPC_STATE_RETURN_TO_STATION;
                }
                break;
            }
            if (!npc_claim_fracture_contracts_for_target(
                    w, npc, npc->target_asteroid)) {
                npc->target_asteroid = -1;
                npc->state = NPC_STATE_RETURN_TO_STATION;
                break;
            }
            asteroid_t *a = &w->asteroids[npc->target_asteroid];
            float dist_sq = v2_dist_sq(npc->ship->pos, a->pos);
            float standoff = a->radius + 60.0f;

            /* If we got shoved past mining range entirely (NPC↔NPC
             * collision, fracture knockback, gravity), drop back to
             * TRAVEL so the renderer doesn't keep drawing a beam to a
             * target we can't actually fire at. The MINING state is
             * for ships in firing position, not for "approaching from
             * across the map". */
            if (dist_sq > MINING_RANGE * MINING_RANGE) {
                npc->state = NPC_STATE_TRAVEL_TO_ASTEROID;
                break;
            }

            /* Hover near the rock via flight controller. The away-push
             * and extra damping below are role-specific overlays that
             * sit on top of shared sim_ship physics — same pattern as
             * player tow drag in game_sim.c. They're intentional, not a
             * leftover from the unification: hover wants different
             * brake semantics than flight_steer_to (push radially away
             * from the target, not reverse along velocity), and the 4.0
             * extra damping is what holds the standoff distance. */
            {
                flight_cmd_t cmd = flight_hover_near(w, npc->ship, a->pos, standoff);
                if (cmd.thrust < 0.0f) {
                    vec2 away = v2_norm(v2_sub(npc->ship->pos, a->pos));
                    npc->ship->vel = v2_add(npc->ship->vel, v2_scale(away, hull->accel * 0.5f * dt));
                    cmd.thrust = 0.0f;
                }
                npc_apply_flight_cmd(npc, cmd, dt);
                /* Hover never lights the engine flame — keep prior visual. */
                npc->thrusting = false;
            }
            npc->ship->vel = v2_scale(npc->ship->vel, 1.0f / (1.0f + (4.0f * dt)));
            npc_apply_physics(npc, dt, w);

            /* Strict range+cone gate before firing — same metric the player
             * uses. Without this, NPCs that get shoved (NPC↔NPC collision,
             * gravity, fracture knockback) used to keep the MINING state
             * and beam-render across the map. If we lost the firing line,
             * fall back to TRAVEL so steering pulls us back into range. */
            vec2 forward = v2_from_angle(npc->ship->angle);
            vec2 muzzle = ship_muzzle(npc->ship->pos, npc->ship->angle, npc->ship);
            int mining_level = npc->ship->mining_level;
            float sig_eff = signal_mining_efficiency(signal_strength_at(w, npc->ship->pos));
            mining_beam_t mb = sim_mining_beam_step(w, muzzle, forward,
                npc->target_asteroid, mining_level,
                ship_mining_rate(npc->ship), sig_eff, /*fracturer*/ -1, dt);

            if (!mb.hit) {
                npc->state = NPC_STATE_TRAVEL_TO_ASTEROID;
                break;
            }

            if (!mb.fired && !mb.fractured) {
                break;
            }

            if (mb.fractured) {
                contacts.ready = false;
                npc->target_asteroid = -1;

                /* The closest shard may already be towed or smelting.
                 * Use the same demand and custody checks as idle miners. */
                if (npc_try_claim_loose_fragment(w, n, npc, 0.0f))
                    npc->state = NPC_STATE_RETURN_TO_STATION;
            }
            break;
        }
        case NPC_STATE_RETURN_TO_STATION: {
            station_t *home = &w->stations[npc->home_station];

            /* Deliver to the same open cradle the smelter
             * beam uses. Picking the first furnace strands crystal at
             * Helios when the first furnace is cuprite-tagged. */
            vec2 delivery_target = home->pos;
            bool have_delivery_target = false;
            int towed_fragment = npc_towed_fragment_index(npc);
            if (towed_fragment >= 0) {
                asteroid_t *tow = &w->asteroids[towed_fragment];
                if (tow->active) {
                    if (!asteroid_has_tractor(tow))
                        (void)world_asteroid_set_npc_tractor(
                            w, towed_fragment, n);
                    if (asteroid_tractor_npc(tow) != n) {
                        world_tow_links_refresh(w);
                        npc->state = NPC_STATE_IDLE;
                        npc->state_timer = 2.0f;
                        break;
                    }
                    have_delivery_target = npc_home_has_smelt_endpoint_for_fragment(
                        w, npc, tow, &delivery_target);
                    if (!have_delivery_target) {
                        npc_detach_fragment(w, n, npc);
                        npc->state = NPC_STATE_IDLE;
                        npc->state_timer = 2.0f;
                        break;
                    }
                } else {
                    npc_detach_fragment(w, n, npc);
                    towed_fragment = -1;
                }
            }
            if (!have_delivery_target) {
                delivery_target = station_approach_target(home, npc->ship->pos);
            }

            /* Slow down when towing so the fragment can keep up */
            float tow_thrust_scale = (npc_towed_fragment_index(npc) >= 0) ? 0.5f : 1.0f;
            vec2 waypoint = npc_target_routed_through_station_docks(w, npc, delivery_target);
            npc_steer_with_path(w, n, npc, waypoint, tow_thrust_scale, dt);
            npc_apply_physics(npc, dt, w);

            /* Speed cap when towing */
            if (npc_towed_fragment_index(npc) >= 0) {
                npc->ship->tractor_active = true;
                float spd = v2_len(npc->ship->vel);
                float max_tow_speed = 80.0f;
                if (spd > max_tow_speed)
                    npc->ship->vel = v2_scale(npc->ship->vel, max_tow_speed / spd);
            }

            /* Tow the fragment with the same elastic band used by player
             * ships. NPC miners must keep the rock inside their actual
             * tractor envelope; if they outrun it, the band snaps. */
            towed_fragment = npc_towed_fragment_index(npc);
            if (towed_fragment >= 0) {
                asteroid_t *tow = &w->asteroids[towed_fragment];
                if (tow->active) {
                    float tractor_r = ship_tractor_range(npc->ship);
                    float dist = v2_len(v2_sub(npc->ship->pos, tow->pos));
                    if (tractor_r <= 0.0f || dist > tractor_r * 1.5f) {
                        npc_detach_fragment(w, n, npc);
                        break;
                    }
                    ship_apply_fragment_tow(npc->ship, tow, dt);
                } else {
                    npc_detach_fragment(w, n, npc);
                }
            }

            /* Once fragment is delivered (or lost), go find more ore */
            if (npc_towed_fragment_index(npc) < 0) {
                /* Drift away from the furnace, then look for next target */
                npc->state = NPC_STATE_IDLE;
                npc->state_timer = 2.0f;
                npc->target_asteroid = -1;
            }
            break;
        }
        case NPC_STATE_IDLE: {
            /* Nothing in sight is not nothing to do. Follow the ore scent
             * up-gradient and keep re-smelling: the heading is recomputed
             * every tick, so the fly tracks a curving plume instead of
             * committing to a bearing it took once. When the field is flat
             * it gets no heading and simply drifts, which is the cast --
             * and drifting moves it to a new sample point, which is how a
             * cast finds a plume in the first place. */
            vec2 scent_target;
            if (npc_scent_seek_heading(w, npc, &scent_target))
                npc_steer_with_path(w, n, npc, scent_target,
                                    /*thrust_scale=*/0.55f, dt);
            npc_apply_physics(npc, dt, w);
            npc->state_timer -= dt;
            if (npc->state_timer <= 0.0f) {
                /* IDLE → fragment first, fracture second. */
                if (npc_try_claim_loose_fragment(w, n, npc, 0.0f)) {
                    npc->state = NPC_STATE_RETURN_TO_STATION;
                    break;
                }
                /* No useful ore demand → stay idle until either a
                 * fragment drifts into range or the local chain drains. */
                if (npc_home_has_no_ore_need(w, npc)) {
                    npc->state_timer = 5.0f;
                    break;
                }
                int target = npc_find_mineable_asteroid(w, npc);
                if (target >= 0) { npc->target_asteroid = target; npc->state = NPC_STATE_TRAVEL_TO_ASTEROID; }
                /* Short re-look: the fly is moving up-gradient between
                 * checks, so the view changes even when nothing else does. */
                else npc->state_timer = 0.6f;
            }
            break;
        }
        default: break;
        }

        refresh_npc_character_registration(w, n);

        /* NPC collision with stations and asteroids */
        if (npc->state != NPC_STATE_DOCKED) {
            npc_resolve_station_collisions(w, npc);
            npc_resolve_asteroid_collisions(w, npc, &contacts);
        }
        npc_update_manifest_rarity_tint(npc, dt);
    }

    /* Relaunch sponsored workers that died this tick. Doing it after the loop
     * keeps the NPC iteration stable, and passing the old session token keeps
     * the rebuild debt on the account the worker earns into. */
    for (int r = 0; r < rebuild_count; r++) {
        ship_asset_t *asset = world_ship_asset_by_id(w, rebuild_assets[r]);
        if (!asset) continue;
        npc_role_t role = rebuild_home[r] == 1 ? NPC_ROLE_TOW : NPC_ROLE_MINER;
        if (npc_claim_selected_asset(w, rebuild_home[r], role, asset,
                                     rebuild_tokens[r]) < 0) {
            SIM_LOG("[npc] rebuild of asset=%u deferred\n",
                    rebuild_assets[r]);
        } else {
            SIM_LOG("[npc] rebuilt asset=%u at station %d (debt carried)\n",
                    rebuild_assets[r], rebuild_home[r]);
        }
    }

    /* Advance the fly swarm once per tick: drives, stakes, injection,
     * and the brain-budget market. No-op when the mode is off. */
    signal_connectome_tick(w);
    if (w->tick % NPC_CONTACT_GOSSIP_INTERVAL_TICKS == 0u)
        (void)gossip_ship_contact_exchange(w);
}

static bool corridor_tug_loaded(const npc_ship_t *npc) {
    return npc->active && npc->role == NPC_ROLE_TOW &&
           npc->home_station == CORRIDOR_WORKS && npc->dest_station == CORRIDOR_WORKS &&
           npc->state == NPC_STATE_TRAVEL_TO_DEST && npc->ship && npc->ship->hull > 0.0f &&
           npc->ship->manifest.count > 0 && npc->ship->manifest.count <= hauler_reserve_units();
}

/* Run the full custody check only at rescue boundaries, never every tick. */
static bool corridor_tug_verified(world_t *w, int n) {
    if (!w || n < 0 || n >= MAX_NPC_SHIPS) return false;
    const npc_ship_t *npc = &w->npc_ships[n];
    return corridor_tug_loaded(npc) && shuttle_assigned(w, npc, n) &&
           shuttle_payload_verified(w, CORRIDOR_YARD, CORRIDOR_WORKS,
                                    npc->ship->manifest.units, npc->ship->manifest.count);
}

/* A real obstruction intersects the loaded tug's approach to the Helios
 * hopper. A rock beside or behind the ship is not a rescue target. */
static bool corridor_blocker(const npc_ship_t *npc, vec2 direction, const asteroid_t *rock) {
    vec2 offset = v2_sub(rock->pos, npc->ship->pos);
    return v2_dot(offset, direction) > 0.0f &&
           fabsf(v2_cross(offset, direction)) <= rock->radius + npc_hull_def(npc)->ship_radius &&
           (contract_fit_has_bytes(rock->rock_pub) || contract_fit_has_bytes(rock->fragment_pub));
}

static bool corridor_distress_direction(world_t *w, int n, vec2 *direction);

/* A normal fracture job can outlive the emergency. Detach the rescue if
 * either slot has changed hands or the tug has found its own way clear. */
static bool corridor_distress_live(world_t *w, int n, bool loaded) {
    npc_ship_t *npc = &w->npc_ships[n];
    int slot = npc->rescue_contract_tag - 1;
    if (slot >= 0 && slot < MAX_CONTRACTS) {
        contract_t *ct = &w->contracts[slot];
        if (ct->rescue_tug_tag == n + 1) {
            int idx = ct->target_index;
            vec2 direction;
            if (loaded && ct->active && ct->action == CONTRACT_FRACTURE &&
                ct->station_index == CORRIDOR_WORKS && idx >= 0 && idx < MAX_ASTEROIDS &&
                w->asteroids[idx].active && contract_target_pub_is_set(ct) &&
                contract_asteroid_target_matches(ct, &w->asteroids[idx]) &&
                v2_dist_sq(npc->ship->pos, w->asteroids[idx].pos) < 250.0f * 250.0f &&
                v2_len_sq(npc->ship->vel) < 35.0f * 35.0f &&
                corridor_distress_direction(w, n, &direction) &&
                corridor_blocker(npc, direction, &w->asteroids[idx])) {
                /* Keep an open call on the board without spamming radio.
                 * Claimed jobs expire normally so a missing pilot cannot lock the rock. */
                if (ct->age >= 59.0f && contract_ownership_is_open(ct) &&
                    corridor_tug_verified(w, n)) ct->age = 0.0f;
                if (v2_dist_sq(ct->target_pos, w->asteroids[idx].pos) > 16.0f * 16.0f)
                    ct->target_pos = w->asteroids[idx].pos;
                return true;
            }
            ct->rescue_tug_tag = 0;
        }
    }
    npc->rescue_contract_tag = 0;
    return false;
}

static bool corridor_distress_direction(world_t *w, int n, vec2 *direction) {
    npc_ship_t *npc = &w->npc_ships[n];
    const station_t *works = &w->stations[CORRIDOR_WORKS];
    int inlet = shuttle_intake(works, CORRIDOR_WORKS);
    if (inlet < 0) return false;
    /* Ignore normal docking, waiting at the yard, and station traffic. */
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (station_exists(st) && !st->planned &&
            npc_point_inside_station_nav_envelope(st, npc->ship->pos)) return false;
    }
    const station_module_t *m = &works->modules[inlet];
    *direction = v2_norm(v2_sub(module_world_pos_ring(works, m->ring, m->slot), npc->ship->pos));
    return true;
}

/* Credit belongs to the verified miner at the fracture itself. A contract
 * sweep cannot tell a broken rock from an expired or recycled target. */
void corridor_on_fracture(world_t *w, int idx, int pilot) {
    if (pilot < 0 || pilot >= MAX_PLAYERS) return;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        contract_t *ct = &w->contracts[k];
        int n = ct->rescue_tug_tag - 1;
        if (n < 0 || n >= MAX_NPC_SHIPS || ct->target_index != idx ||
            !ct->active || ct->action != CONTRACT_FRACTURE ||
            !contract_ownership_matches_player(ct, w, pilot)) continue;
        npc_ship_t *npc = &w->npc_ships[n];
        uint8_t key[32];
        if (npc->rescue_contract_tag != k + 1 || !corridor_tug_verified(w, n) ||
            !corridor_distress_live(w, n, true) ||
            !server_player_copy_verified_pubkey(&w->players[pilot], key)) continue;

        ct->active = false;
        ct->rescue_tug_tag = npc->rescue_contract_tag = 0;
        npc->corridor_stall = 0.0f;
        nav_force_replan(nav_npc_path(n));
        if (w->gull.rescues < UINT16_MAX) w->gull.rescues++;
        int i = 0;
        while (i < w->gull.count && memcmp(w->gull.pilots[i], key, sizeof(key))) i++;
        bool returning = i < w->gull.count;
        if (!returning) {
            if (i == (int)(sizeof(w->gull.pilots) / sizeof(w->gull.pilots[0]))) i--;
            else w->gull.count++;
        }
        memmove(w->gull.pilots + 1, w->gull.pilots, (size_t)i * sizeof(key));
        memcpy(w->gull.pilots[0], key, sizeof(key));
        emit_event(w, (sim_event_t){
            .type = SIM_EVENT_OPERATOR_POST, .player_id = pilot,
            .operator_post = {.station = CORRIDOR_WORKS, .phase = CORRIDOR_RESCUED,
                              .npc = (uint8_t)n, .remembered = returning},
        });
        (void)signal_channel_post(w, CORRIDOR_WORKS,
            "GULL-7 // Rock cleared. Trying the run to Helios again.", "");
        return;
    }
}

void generate_npc_distress_contracts(world_t *w, float dt) {
    const float STUCK_CONTRACT_DELAY = 6.0f;
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        npc_ship_t *npc = &w->npc_ships[n];
        bool tug = corridor_tug_loaded(npc);
        if (npc->rescue_contract_tag && corridor_distress_live(w, n, tug)) continue;
        if (!tug && npc->corridor_stall != 0.0f) npc->corridor_stall = 0.0f;
        if (!npc->active || (!tug && npc->role != NPC_ROLE_HAULER)) continue;
        if (npc->state != NPC_STATE_TRAVEL_TO_DEST && npc->state != NPC_STATE_RETURN_TO_STATION) continue;
        /* The industrial tug uses state_timer for loading and unloading. */
        float *stall = tug ? &npc->corridor_stall : &npc->state_timer;
        int route_station = (npc->state == NPC_STATE_TRAVEL_TO_DEST)
            ? npc->dest_station
            : npc->home_station;
        if (v2_len_sq(npc->ship->vel) > 15.0f * 15.0f ||
            (route_station >= 0 && route_station < MAX_STATIONS &&
             station_is_active(&w->stations[route_station]) &&
             npc_point_inside_station_nav_envelope(&w->stations[route_station], npc->ship->pos))) {
            *stall = 0.0f;
            continue;
        }
        *stall += dt;
        if (*stall < STUCK_CONTRACT_DELAY) continue;
        /* Retry once per stall interval for both haulers and tugs. A
         * full board or existing call must not trigger a scan every tick. */
        *stall = 0.0f;
        vec2 direction = {0};
        if (tug && !corridor_distress_direction(w, n, &direction)) continue;
        /* Find nearest blocking asteroid */
        int blocker = -1;
        float best_d = 200.0f * 200.0f; /* within 200u */
        for (int i = 0; i < MAX_ASTEROIDS; i++) {
            if (!w->asteroids[i].active || asteroid_is_collectible(&w->asteroids[i])) continue;
            float d = v2_dist_sq(npc->ship->pos, w->asteroids[i].pos);
            if (d < best_d && (!tug || corridor_blocker(npc, direction, &w->asteroids[i]))) {
                best_d = d;
                blocker = i;
            }
        }
        if (blocker < 0) continue;
        /* Check if a FRACTURE contract already exists for this asteroid. */
        bool exists = false;
        for (int k = 0; k < MAX_CONTRACTS; k++) {
            if (w->contracts[k].active &&
                w->contracts[k].action == CONTRACT_FRACTURE &&
                w->contracts[k].target_index == blocker &&
                contract_asteroid_target_matches(&w->contracts[k],
                                                 &w->asteroids[blocker])) {
                exists = true; break;
            }
        }
        if (exists) continue;
        if (tug && !corridor_tug_verified(w, n)) continue;
        /* Post distress contract */
        for (int k = 0; k < MAX_CONTRACTS; k++) {
            if (contract_slot_available_for_post(
                    &w->contracts[k])) {
                w->contracts[k] = (contract_t){
                    .active = true, .action = CONTRACT_FRACTURE,
                    .station_index = (uint8_t)npc->home_station,
                    .target_pos = w->asteroids[blocker].pos,
                    .target_index = blocker,
                    .base_price = 20.0f, .age = 0.0f,
                    .claimed_by = -1,
                };
                contract_set_target_pub_from_asteroid(&w->contracts[k],
                                                      &w->asteroids[blocker]);
                if (tug) {
                    npc->rescue_contract_tag = (uint8_t)(k + 1);
                    w->contracts[k].rescue_tug_tag = (uint8_t)(n + 1);
                    corridor_tug_post(w, n, CORRIDOR_DISTRESS, npc->ship->manifest.count);
                }
                break;
            }
        }
    }
}
