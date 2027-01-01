#include "test_harness.h"
#include "broken_corridor.h"
#include "signal_brain.h"
#include "signal_intelligence.h"
#include "sim_mining.h"
#include "sim_physics.h"
#include "sim_ship.h"
#include "sim_asteroid.h"
#include "cargo_receipt_issue.h"
#include "cargo_receipt_trust.h"
#include "contract_fit.h"
#include "faction.h"
#include "gossip.h"
#include "neural_checkpoint.h"
#include "npc_identity.h"
#include "actor_principal_resolver.h"
#include "contract_ownership.h"
#include <stdio.h>

#define TEST_FLIGHT_CKPT_DATA _Users_ratimics_develop_crlplrimes_build_float_signal_flight_longhorizon_live_signal_flight_nnckpt
#define TEST_FLIGHT_CKPT_LEN  _Users_ratimics_develop_crlplrimes_build_float_signal_flight_longhorizon_live_signal_flight_nnckpt_len

static bool test_load_embedded_flight_brain(void) {
    const char *path = TMP("signal-test-flight-brain.nnckpt");
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    size_t wrote = fwrite(TEST_FLIGHT_CKPT_DATA, 1, TEST_FLIGHT_CKPT_LEN, fp);
    bool io_ok = wrote == (size_t)TEST_FLIGHT_CKPT_LEN && fclose(fp) == 0;
    if (!io_ok) {
        remove(path);
        return false;
    }
    char err[256] = {0};
    bool ok = signal_brain_load_checkpoint(path, err, sizeof(err));
    remove(path);
    if (!ok) fprintf(stderr, "embedded neural checkpoint load failed: %s\n", err);
    return ok;
}

static int test_spawn_hauler_at(world_t *w, int station_idx) {
    return spawn_npc(w, station_idx, NPC_ROLE_HAULER);
}

static bool test_make_verified_player_principal(
    server_player_t *sp,
    uint8_t discriminator,
    actor_principal_t *out) {
    if (!sp || !out) return false;
    sp->connected = true;
    sp->grace_period = false;
    sp->session_ready = true;
    memset(sp->session_token, discriminator,
           sizeof(sp->session_token));
    sp->pubkey_set = true;
    sp->pubkey_proof_ok = true;
    sp->pubkey_challenge_consumed = true;
    sp->pubkey_identity_finalized = true;
    for (size_t i = 0; i < sizeof(sp->pubkey); i++)
        sp->pubkey[i] = (uint8_t)(discriminator + i);
    return actor_principal_from_verified_player(sp, out);
}

static bool test_make_principal(actor_principal_kind_t kind,
                                uint8_t discriminator,
                                actor_principal_t *out) {
    uint8_t stable_id[ACTOR_PRINCIPAL_ID_SIZE];
    for (size_t i = 0; i < sizeof(stable_id); i++)
        stable_id[i] = (uint8_t)(discriminator + i);
    return actor_principal_from_stable_id(kind, stable_id, out);
}

static bool test_assign_station_principal(world_t *w,
                                          int station_idx,
                                          uint8_t discriminator,
                                          actor_principal_t *out) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS || !out)
        return false;
    actor_principal_t principal = actor_principal_none();
    if (!test_make_principal(
            ACTOR_PRINCIPAL_STATION, discriminator, &principal)) {
        return false;
    }
    memcpy(w->stations[station_idx].station_actor_id, principal.id,
           sizeof(w->stations[station_idx].station_actor_id));
    if (w->stations[station_idx].id == 0) {
        if (w->next_station_id == 0) w->next_station_id = 1;
        w->stations[station_idx].id = w->next_station_id++;
    }
    *out = principal;
    return true;
}

static int test_claim_fresh_npc_hull(world_t *w, int station_idx,
                                     npc_role_t role,
                                     hull_class_t hull_class) {
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        ship_cleanup(w->npc_ships[n].ship);
        memset(&w->npc_ships[n], 0, sizeof(w->npc_ships[n]));
    }
    int character_cap = (int)(sizeof(w->characters) / sizeof(w->characters[0]));
    for (int c = 0; c < character_cap; c++)
        w->characters[c].active = false;
    for (int a = 0; a < MAX_SHIP_ASSETS; a++) {
        ship_asset_t *asset = &w->ship_assets[a];
        if (!asset->active ||
            asset->owner_principal.kind != ACTOR_PRINCIPAL_STATION ||
            asset->loaner) {
            continue;
        }
        if (asset->ship) ship_cleanup(asset->ship);
        memset(asset, 0, sizeof(*asset));
    }
    actor_principal_t station_owner = actor_principal_none();
    if (!actor_principal_from_station(
            w, station_idx, &station_owner)) {
        return -1;
    }
    ship_asset_t *asset = world_ship_asset_mint(
        w, hull_class, &station_owner, station_idx,
        SHIP_ASSET_PROVENANCE_GENESIS, false, station_idx);
    if (!asset) return -1;
    return ship_asset_claim_for_npc(w, station_idx, role);
}

static int test_active_ship_asset_count(const world_t *w) {
    int count = 0;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++)
        if (w->ship_assets[i].active) count++;
    return count;
}

static int test_count_exact_pod_units(const world_t *w, commodity_t c) {
    int total = 0;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active || pod->kind != CARGO_POD_CARGO) continue;
        if (pod->shipment_id != 0 || pod->commodity != c) continue;
        if (pod->manifest_count == 0 || pod->manifest_count != pod->quantity)
            continue;
        bool exact = true;
        for (uint16_t u = 0; u < pod->manifest_count; u++) {
            if ((commodity_t)pod->manifest_units[u].commodity != c) {
                exact = false;
                break;
            }
        }
        if (exact) total += (int)pod->manifest_count;
    }
    return total;
}

static const cargo_pod_t *test_first_exact_pod_with_units(const world_t *w,
                                                          commodity_t c,
                                                          uint16_t units) {
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active || pod->kind != CARGO_POD_CARGO) continue;
        if (pod->shipment_id != 0 || pod->commodity != c) continue;
        if (pod->manifest_count != units || pod->quantity != units) continue;
        bool exact = true;
        for (uint16_t u = 0; u < pod->manifest_count; u++) {
            if ((commodity_t)pod->manifest_units[u].commodity != c) {
                exact = false;
                break;
            }
        }
        if (exact) return pod;
    }
    return NULL;
}

static bool test_anchor_smelt_unit(
    world_t *w, int station_idx,
    cargo_unit_t *unit) {
    if (!w || !unit || station_idx < 0 ||
        station_idx >= w->station_count ||
        station_idx >= MAX_STATIONS ||
        unit->recipe_id != (uint16_t)RECIPE_SMELT) {
        return false;
    }
    unit->origin_station = (uint8_t)station_idx;
    chain_payload_smelt_t payload = {0};
    if (!chain_payload_smelt_bind_output(
            &payload, unit->parent_merkle, 0, unit)) {
        return false;
    }
    return chain_log_emit(
               w, &w->stations[station_idx],
               CHAIN_EVT_SMELT,
               &payload, sizeof(payload)) != 0;
}

static bool test_anchor_all_station_legacy_cargo(world_t *w) {
    if (!w) return false;
    int count = w->station_count;
    if (count > MAX_STATIONS) count = MAX_STATIONS;
    for (int station_idx = 0; station_idx < count; station_idx++) {
        if (!station_exists(&w->stations[station_idx])) continue;
        if (!test_anchor_station_legacy_cargo(w, station_idx))
            return false;
    }
    return true;
}

static bool test_hopper_pos_for(const station_t *st,
                                commodity_t commodity,
                                vec2 *out_pos) {
    if (!st || !out_pos || commodity >= COMMODITY_COUNT) return false;
    for (int i = 0; i < st->module_count; i++) {
        const station_module_t *m = &st->modules[i];
        if (m->scaffold || m->type != MODULE_HOPPER) continue;
        if ((commodity_t)m->commodity != commodity) continue;
        *out_pos = module_world_pos_ring(st, m->ring, m->slot);
        return true;
    }
    return false;
}

static int test_spawn_exact_pod(world_t *w,
                                vec2 pos,
                                commodity_t commodity,
                                uint16_t units) {
    if (!w || commodity >= COMMODITY_COUNT ||
        units == 0 || units > CARGO_POD_MANIFEST_CAP) {
        return -1;
    }
    cargo_unit_t cargo[CARGO_POD_MANIFEST_CAP];
    memset(cargo, 0, sizeof(cargo));
    const uint8_t origin[8] = { 'T','E','S','T','P','O','D','S' };
    for (uint16_t i = 0; i < units; i++) {
        if (!hash_legacy_migrate_unit(origin, commodity, i, &cargo[i]))
            return -1;
    }
    return spawn_cargo_pod_with_manifest(
        w, pos, v2(0.0f, 0.0f), commodity, cargo, units,
        CARGO_POD_CARGO);
}

static int test_spawn_frame_pod(world_t *w, vec2 pos, uint16_t units) {
    if (!w || units == 0 || units > CARGO_POD_MANIFEST_CAP) return -1;
    cargo_unit_t frames[CARGO_POD_MANIFEST_CAP];
    memset(frames, 0, sizeof(frames));
    const uint8_t origin[8] = { 'T','E','S','T','F','R','M','E' };
    for (uint16_t i = 0; i < units; i++) {
        if (!hash_legacy_migrate_unit(origin, COMMODITY_FRAME, i,
                                      &frames[i])) {
            return -1;
        }
    }
    return spawn_cargo_pod_with_manifest(
        w, pos, v2(0.0f, 0.0f), COMMODITY_FRAME, frames, units,
        CARGO_POD_CARGO);
}

static int test_first_dock_module_idx(const station_t *st) {
    if (!st) return -1;
    for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
        if (st->modules[m].type == MODULE_DOCK &&
            !st->modules[m].scaffold) {
            return m;
        }
    }
    return -1;
}

static bool test_first_dock_berth_pos(const station_t *st, vec2 *out);

static station_t *test_reset_single_active_station(world_t *w,
                                                   int station_idx) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS) return NULL;
    for (int s = 0; s < MAX_STATIONS; s++)
        w->stations[s].signal_range = 0.0f;
    station_t *st = &w->stations[station_idx];
    st->scaffold = false;
    st->planned = false;
    st->pos = v2(0.0f, 0.0f);
    st->radius = 36.0f;
    st->dock_radius = 0.0f;
    st->signal_range = 4000.0f;
    st->module_count = 0;
    memset(st->modules, 0, sizeof(st->modules));
    return st;
}

static int test_spawn_station_market_exact_pod(world_t *w,
                                               int station_idx,
                                               commodity_t commodity,
                                               uint16_t units) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS)
        return -1;
    station_t *st = &w->stations[station_idx];
    int dock_idx = test_first_dock_module_idx(st);
    if (dock_idx < 0) return -1;
    vec2 pos = module_world_pos_ring(st, st->modules[dock_idx].ring,
                                     st->modules[dock_idx].slot);
    int pod_idx = test_spawn_exact_pod(w, pos, commodity, units);
    if (pod_idx < 0) return -1;
    return world_cargo_pod_set_module_tractor(
               w, pod_idx, station_idx, dock_idx) ? pod_idx : -1;
}

static server_player_t *test_prepare_undocked_tractor_player(world_t *w,
                                                             vec2 pos) {
    if (!w) return NULL;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w->npc_ships[i].active = false;
    server_player_t *sp = &w->players[0];
    player_init_ship(sp, w);
    sp->connected = true;
    sp->id = 0;
    sp->session_ready = true;
    memset(sp->session_token, 0x74, sizeof(sp->session_token));
    sp->docked = false;
    sp->current_station = -1;
    sp->nearby_station = -1;
    sp->in_dock_range = false;
    sp->ship->pos = pos;
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->ship->hull = ship_max_hull(sp->ship);
    sp->ship->tractor_level = 0;
    sp->input.tractor_hold = true;
    return sp;
}

static void test_move_pod_past_station_charge_boundary(world_t *w,
                                                       int station_idx,
                                                       int pod_idx) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS ||
        pod_idx < 0 || pod_idx >= MAX_CARGO_PODS) {
        return;
    }
    station_t *st = &w->stations[station_idx];
    vec2 base = st->pos;
    int dock_idx = test_first_dock_module_idx(st);
    if (dock_idx >= 0) {
        base = module_world_pos_ring(st, st->modules[dock_idx].ring,
                                     st->modules[dock_idx].slot);
    }
    w->cargo_pods[pod_idx].pos =
        v2_add(base, v2(CARGO_POD_DOCK_TRACTOR_RANGE +
                        HOPPER_INTAKE_STAGING_RANGE + 80.0f, 0.0f));
    w->cargo_pods[pod_idx].vel = v2(0.0f, 0.0f);
}

static int test_destroy_stored_station_loaners(world_t *w, int station_idx) {
    actor_principal_t station_owner = actor_principal_none();
    if (!actor_principal_from_station(
            w, station_idx, &station_owner)) {
        return 0;
    }
    int count = 0;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_asset_t *asset = &w->ship_assets[i];
        if (!asset->active || asset->destroyed) continue;
        if (!asset->loaner) continue;
        if (!actor_principal_equal(
                &asset->owner_principal, &station_owner)) {
            continue;
        }
        if (asset->status != SHIP_ASSET_STATUS_STORED) continue;
        if (asset->custody_station != station_idx) continue;
        asset->destroyed = true;
        asset->status = SHIP_ASSET_STATUS_DESTROYED;
        asset->operator_kind = SHIP_ASSET_OPERATOR_NONE;
        asset->operator_slot = -1;
        count++;
    }
    return count;
}

static bool test_has_station_hull_request(const world_t *w, int requester_station,
                                          hull_class_t hull_class) {
    actor_principal_t requester = actor_principal_none();
    if (!actor_principal_from_station(
            w, requester_station, &requester)) {
        return false;
    }
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        for (int p = 0; p < st->pending_ship_build_count; p++) {
            if (actor_principal_equal(
                    &st->pending_ship_builds[p].owner_principal,
                    &requester) &&
                st->pending_ship_builds[p].hull_class == hull_class) {
                return true;
            }
        }
    }
    return false;
}

static bool test_view_has_market_memory(const knowledge_view_t *view,
                                        uint8_t kind,
                                        int station_a,
                                        int station_b,
                                        uint8_t commodity,
                                        market_memory_t *out) {
    if (!view) return false;
    int count = view->count;
    if (count > KNOWLEDGE_VIEW_MAX_CAP) count = KNOWLEDGE_VIEW_MAX_CAP;
    for (int i = 0; i < count; i++) {
        market_memory_t memory;
        if (!market_memory_from_knowledge_item(&view->items[i], &memory))
            continue;
        if (memory.memory_kind != kind) continue;
        if (station_a >= 0 && memory.station_a != (uint8_t)station_a) continue;
        if (station_b >= 0 && memory.station_b != (uint8_t)station_b) continue;
        if (memory.commodity != commodity) continue;
        if (out) *out = memory;
        return true;
    }
    return false;
}

static bool test_issue_world_station_receipt(
    world_t *w, int station_idx, cargo_unit_t *unit,
    uint16_t smelt_output_index, uint64_t event_id,
    const uint8_t recipient[32],
    cargo_receipt_chain_t *out_chain) {
    if (!w || !unit || !recipient || !out_chain ||
        station_idx < 0 ||
        station_idx >= w->station_count ||
        station_idx >= MAX_STATIONS) {
        return false;
    }
    station_t *st = &w->stations[station_idx];
    unit->origin_station = (uint8_t)station_idx;
    if (unit->recipe_id ==
        (uint16_t)RECIPE_LEGACY_MIGRATE) {
        if (!test_anchor_legacy_cargo_unit(
                w, station_idx, unit)) {
            return false;
        }
    } else if (unit->recipe_id ==
               (uint16_t)RECIPE_SMELT) {
        chain_payload_smelt_t payload = {0};
        if (!chain_payload_smelt_bind_output(
                &payload, unit->parent_merkle,
                smelt_output_index, unit)) {
            return false;
        }
        if (chain_log_emit(
                w, st, CHAIN_EVT_SMELT,
                &payload, sizeof(payload)) == 0) {
            return false;
        }
    } else {
        return false;
    }
    cargo_receipt_origin_proof_t origin = {0};
    if (cargo_receipt_resolve_local_origin(
            st, unit->pub, &origin) !=
        CARGO_RECEIPT_ORIGIN_RESOLVE_VERIFIED) {
        return false;
    }
    memset(out_chain, 0, sizeof(*out_chain));
    if (!cargo_receipt_issue(
            st, 1, event_id, unit->pub, recipient,
            origin.event_hash, &out_chain->links[0])) {
        return false;
    }
    out_chain->len = 1;
    return cargo_receipt_chain_verify(out_chain->links, out_chain->len,
                                      unit->pub) == CARGO_RECEIPT_OK;
}

static bool test_cargo_store_matches(
    const cargo_store_t *actual,
    const cargo_store_t *expected) {
    if (!actual || !expected ||
        actual->manifest.count != expected->manifest.count ||
        actual->manifest.cap != expected->manifest.cap) {
        return false;
    }
    if (actual->manifest.count > 0 &&
        (!actual->manifest.units ||
         !expected->manifest.units ||
         memcmp(actual->manifest.units,
                expected->manifest.units,
                (size_t)actual->manifest.count *
                    sizeof(*actual->manifest.units)) != 0)) {
        return false;
    }
    const ship_receipts_t *actual_receipts =
        cargo_store_receipts_const(actual);
    const ship_receipts_t *expected_receipts =
        cargo_store_receipts_const(expected);
    if ((actual_receipts == NULL) !=
        (expected_receipts == NULL)) {
        return false;
    }
    if (!actual_receipts) return true;
    if (actual_receipts->count != expected_receipts->count ||
        actual_receipts->cap != expected_receipts->cap ||
        actual_receipts->semantic_generation !=
            expected_receipts->semantic_generation) {
        return false;
    }
    return actual_receipts->count == 0 ||
           (actual_receipts->chains &&
            expected_receipts->chains &&
            memcmp(actual_receipts->chains,
                   expected_receipts->chains,
                   (size_t)actual_receipts->count *
                       sizeof(*actual_receipts->chains)) == 0);
}

static bool test_add_trusted_smelt_ingots(
    world_t *w, server_player_t *sp, int count,
    uint8_t source_tag, uint64_t receipt_event_base) {
    if (!w || !sp || !sp->ship || count <= 0 ||
        count > UINT16_MAX ||
        !ship_manifest_bootstrap(sp->ship)) {
        return false;
    }
    uint8_t fragment_pub[32];
    for (size_t i = 0; i < sizeof(fragment_pub); i++)
        fragment_pub[i] =
            (uint8_t)(source_tag + (uint8_t)i);

    for (int i = 0; i < count; i++) {
        cargo_unit_t unit = {0};
        if (!hash_ingot(
                COMMODITY_FERRITE_INGOT,
                MINING_GRADE_COMMON,
                fragment_pub, (uint16_t)i,
                &unit)) {
            return false;
        }
        cargo_receipt_chain_t chain = {0};
        if (!test_issue_world_station_receipt(
                w, 0, &unit, (uint16_t)i,
                receipt_event_base + (uint64_t)i,
                sp->pubkey, &chain)) {
            return false;
        }
        cargo_receipt_station_evaluation_t trust =
            cargo_receipt_evaluate_at_station(
                w, 1, &unit, &chain);
        if (!trust.accepted ||
            !ship_manifest_push_with_chain(
                sp->ship, &unit, &chain)) {
            return false;
        }
    }
    ship_finished_sync(
        sp->ship, COMMODITY_FERRITE_INGOT);
    return true;
}

TEST(test_world_reset_creates_stations) {
    WORLD_DECL;
    world_reset(&w);
    ASSERT_STR_EQ(w.stations[0].name, "Prospect Refinery");
    ASSERT(station_has_module(&w.stations[0], MODULE_FURNACE));
    ASSERT_STR_EQ(w.stations[1].name, "Kepler Yard");
    ASSERT_STR_EQ(w.stations[2].name, "Helios Works");
    ASSERT(station_has_module(&w.stations[2], MODULE_SHIPYARD));
    ASSERT_STR_EQ(w.stations[SIGNAL_FREEPORT_STATION_INDEX].name, "Blackglass Freeport");
    ASSERT(station_has_module(&w.stations[SIGNAL_FREEPORT_STATION_INDEX], MODULE_DOCK));
    ASSERT(!station_has_module(&w.stations[SIGNAL_FREEPORT_STATION_INDEX],
                               MODULE_SIGNAL_RELAY));
    ASSERT_EQ_INT(w.station_count, SIGNAL_SEEDED_STATION_COUNT);
}

TEST(test_world_reset_spawns_asteroids) {
    WORLD_DECL;
    world_reset(&w);
    int count = 0;
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        if (w.asteroids[i].active) count++;
    ASSERT(count >= 20);
}

TEST(test_world_reset_spawns_npcs) {
    /* Starter NPC roster is a neural worker pool. Workers begin as miner
     * hulls, then specialize into hauler hulls for shipment or scaffold
     * tow contracts. */
    WORLD_DECL;
    world_reset(&w);
    int miners = 0, haulers = 0, tows = 0;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (!w.npc_ships[i].active) continue;
        if (w.npc_ships[i].role == NPC_ROLE_MINER) {
            miners++;
            ASSERT_EQ_INT(w.npc_ships[i].brain_mode, SERVER_BRAIN_MODE_NEURAL_FLIGHT);
        }
        if (w.npc_ships[i].role == NPC_ROLE_HAULER) {
            haulers++;
            ASSERT_EQ_INT(w.npc_ships[i].brain_mode, SERVER_BRAIN_MODE_NEURAL_FLIGHT);
        }
        if (w.npc_ships[i].role == NPC_ROLE_TOW) {
            tows++;
        }
    }
    ASSERT_EQ_INT(miners, 2);
    ASSERT_EQ_INT(haulers, 0);
    ASSERT_EQ_INT(tows, 3);
}

TEST(test_world_reset_ship_assets_back_active_hulls) {
    WORLD_DECL;
    world_reset(&w);
    int assigned_assets = 0;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        npc_ship_t *npc = &w.npc_ships[i];
        if (!npc->active) continue;
        ASSERT(npc->ship_asset_id != SHIP_ASSET_ID_NONE);
        const ship_asset_t *asset =
            world_ship_asset_by_id_const(&w, npc->ship_asset_id);
        ASSERT(asset != NULL);
        ASSERT_EQ_INT(asset->provenance, SHIP_ASSET_PROVENANCE_GENESIS);
        ASSERT_EQ_INT(asset->status, SHIP_ASSET_STATUS_ASSIGNED);
        ASSERT_EQ_INT(asset->operator_kind, SHIP_ASSET_OPERATOR_NPC);
        ASSERT_EQ_INT(asset->operator_slot, i);
        ASSERT_EQ_INT(asset->hull_class, npc->ship->hull_class);
        ASSERT_EQ_INT(asset->ship->hull_class, npc->ship->hull_class);
        assigned_assets++;
    }
    ASSERT_EQ_INT(assigned_assets, 5);
    ASSERT(world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER) >= MAX_PLAYERS);
}

TEST(test_station_hull_inventory_cache_tracks_asset_registry) {
    WORLD_DECL;
    world_reset(&w);

    int initial = world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER);
    ASSERT_EQ_INT(w.stations[0].stored_hull_count[HULL_CLASS_MINER], initial);
    ASSERT(initial > 0);

    player_init_ship(&w.players[0], &w);
    ASSERT_EQ_INT(w.stations[0].stored_hull_count[HULL_CLASS_MINER],
                  initial - 1);
    ASSERT_EQ_INT(w.stations[0].stored_hull_count[HULL_CLASS_MINER],
                  world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER));

    ASSERT(world_player_release_ship_asset(&w, 0));
    ASSERT_EQ_INT(w.stations[0].stored_hull_count[HULL_CLASS_MINER],
                  initial);
    ASSERT_EQ_INT(w.stations[0].stored_hull_count[HULL_CLASS_MINER],
                  world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER));
}

TEST(test_player_init_claims_station_loaner_asset) {
    WORLD_DECL;
    world_reset(&w);
    int asset_count_before = test_active_ship_asset_count(&w);
    int stored_before = world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER);
    actor_principal_t station_owner = actor_principal_none();
    ASSERT(actor_principal_from_station(&w, 0, &station_owner));

    player_init_ship(&w.players[0], &w);

    ASSERT_EQ_INT(test_active_ship_asset_count(&w), asset_count_before);
    ASSERT_EQ_INT(world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER),
                  stored_before - 1);
    ASSERT(w.players[0].ship_asset_id != SHIP_ASSET_ID_NONE);
    ship_asset_t *asset = world_ship_asset_by_id(&w, w.players[0].ship_asset_id);
    ASSERT(asset != NULL);
    ASSERT(actor_principal_equal(
        &asset->owner_principal, &station_owner));
    actor_resolution_result_t resolved =
        world_resolve_station_principal(&w, &asset->owner_principal);
    ASSERT_EQ_INT(resolved.state, ACTOR_RESOLUTION_ONLINE);
    ASSERT_EQ_INT(resolved.slot, 0);
    ASSERT(asset->loaner);
    ASSERT_EQ_INT(asset->status, SHIP_ASSET_STATUS_ASSIGNED);
    ASSERT_EQ_INT(asset->operator_kind, SHIP_ASSET_OPERATOR_PLAYER);
    ASSERT_EQ_INT(asset->operator_slot, 0);
}

TEST(test_token_only_session_claims_loaner_without_durable_ownership) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    sp->connected = true;
    sp->session_ready = true;
    memset(sp->session_token, 0x3A, sizeof(sp->session_token));

    actor_principal_t player_owner = actor_principal_none();
    ASSERT(!actor_principal_from_verified_player(
        sp, &player_owner));

    player_init_ship(sp, &w);

    const ship_asset_t *asset =
        world_ship_asset_by_id_const(&w, sp->ship_asset_id);
    ASSERT(asset != NULL);
    ASSERT(asset->loaner);
    actor_principal_t station_owner = actor_principal_none();
    ASSERT(actor_principal_from_station(&w, 0, &station_owner));
    ASSERT(actor_principal_equal(
        &asset->owner_principal, &station_owner));
    ASSERT(!actor_principal_equal(
        &asset->owner_principal, &player_owner));
}

TEST(test_player_init_bound_asset_preserves_custody_station) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    actor_principal_t player_owner = actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        sp, 0x42, &player_owner));
    ship_asset_t *asset = world_ship_asset_mint(
        &w, HULL_CLASS_HAULER, &player_owner, 1,
        SHIP_ASSET_PROVENANCE_SHIPYARD, false, 1);
    ASSERT(asset != NULL);
    sp->ship_asset_id = asset->asset_id;

    player_init_ship(sp, &w);

    ASSERT_EQ_INT(sp->ship_asset_id, asset->asset_id);
    ASSERT_EQ_INT(sp->current_station, 1);
    ASSERT_EQ_INT(sp->nearby_station, 1);
    ASSERT_EQ_INT(sp->ship->hull_class, HULL_CLASS_HAULER);
    ASSERT_EQ_INT(asset->custody_station, 1);
    ASSERT(actor_principal_equal(
        &asset->owner_principal, &player_owner));
    actor_resolution_result_t resolved =
        world_resolve_player_principal(
            &w, &asset->owner_principal);
    ASSERT_EQ_INT(resolved.state, ACTOR_RESOLUTION_ONLINE);
    ASSERT_EQ_INT(resolved.slot, 0);
    ASSERT_EQ_INT(asset->operator_kind, SHIP_ASSET_OPERATOR_PLAYER);
    ASSERT_EQ_INT(asset->operator_slot, 0);
}

TEST(test_player_init_ignores_foreign_bound_asset) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    actor_principal_t player_owner = actor_principal_none();
    actor_principal_t foreign_owner = actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        sp, 0x11, &player_owner));
    ASSERT(test_make_principal(
        ACTOR_PRINCIPAL_PLAYER, 0x22, &foreign_owner));
    ASSERT(!actor_principal_equal(&player_owner, &foreign_owner));
    ship_asset_t *foreign = world_ship_asset_mint(
        &w, HULL_CLASS_HAULER, &foreign_owner, 1,
        SHIP_ASSET_PROVENANCE_SHIPYARD, false, 1);
    ASSERT(foreign != NULL);
    sp->ship_asset_id = foreign->asset_id;
    int asset_count_before = test_active_ship_asset_count(&w);
    int stored_before = world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER);

    player_init_ship(sp, &w);

    ASSERT_EQ_INT(test_active_ship_asset_count(&w), asset_count_before);
    ASSERT_EQ_INT(world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER),
                  stored_before - 1);
    ASSERT(sp->ship_asset_id != foreign->asset_id);
    ASSERT_EQ_INT(foreign->status, SHIP_ASSET_STATUS_STORED);
    ASSERT_EQ_INT(foreign->operator_kind, SHIP_ASSET_OPERATOR_NONE);
    ASSERT_EQ_INT(foreign->operator_slot, -1);
    ASSERT(actor_principal_equal(
        &foreign->owner_principal, &foreign_owner));
    actor_resolution_result_t foreign_resolution =
        world_resolve_player_principal(
            &w, &foreign->owner_principal);
    ASSERT_EQ_INT(foreign_resolution.state, ACTOR_RESOLUTION_OFFLINE);
    ASSERT_EQ_INT(foreign_resolution.slot, -1);
    ship_asset_t *claimed = world_ship_asset_by_id(&w, sp->ship_asset_id);
    ASSERT(claimed != NULL);
    actor_principal_t station_owner = actor_principal_none();
    ASSERT(actor_principal_from_station(&w, 0, &station_owner));
    ASSERT(actor_principal_equal(
        &claimed->owner_principal, &station_owner));
    ASSERT(claimed->loaner);
    ASSERT_EQ_INT(claimed->status, SHIP_ASSET_STATUS_ASSIGNED);
    ASSERT_EQ_INT(claimed->operator_kind, SHIP_ASSET_OPERATOR_PLAYER);
    ASSERT_EQ_INT(claimed->operator_slot, 0);
}

TEST(test_player_init_issues_personal_triangle_without_claiming_foreign_hull) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    actor_principal_t player_owner = actor_principal_none();
    actor_principal_t foreign_owner = actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        sp, 0x12, &player_owner));
    ASSERT(test_make_principal(
        ACTOR_PRINCIPAL_PLAYER, 0x23, &foreign_owner));
    ASSERT(!actor_principal_equal(&player_owner, &foreign_owner));
    ship_asset_t *foreign = world_ship_asset_mint(
        &w, HULL_CLASS_HAULER, &foreign_owner, 1,
        SHIP_ASSET_PROVENANCE_SHIPYARD, false, 1);
    ASSERT(foreign != NULL);
    sp->ship_asset_id = foreign->asset_id;
    for (int s = 0; s < SIGNAL_ROOT_STATION_COUNT; s++)
        ASSERT(test_destroy_stored_station_loaners(&w, s) > 0);
    ASSERT_EQ_INT(world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER), 0);

    int asset_count_before = test_active_ship_asset_count(&w);

    player_init_ship(sp, &w);

    ASSERT_EQ_INT(test_active_ship_asset_count(&w), asset_count_before + 1);
    ship_asset_t *pilot = world_ship_asset_by_id(&w, sp->ship_asset_id);
    ASSERT(pilot && !pilot->loaner && pilot->ship == sp->ship);
    ASSERT(actor_principal_equal(&pilot->owner_principal, &player_owner));
    ASSERT(player_issue_triangle(&w, sp));
    ASSERT_EQ_INT(sp->ship_asset_id, pilot->asset_id);
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), asset_count_before + 1);
    ASSERT(sp->docked);
    ASSERT_EQ_INT(sp->current_station, 0);
    ASSERT_EQ_INT(sp->nearby_station, 0);
    ASSERT_EQ_INT(sp->ship->hull_class, HULL_CLASS_TRIANGLE);
    ASSERT_EQ_FLOAT(sp->ship->hull, ship_max_hull(sp->ship), 0.001f);
    ASSERT_EQ_INT(foreign->status, SHIP_ASSET_STATUS_STORED);
    ASSERT_EQ_INT(foreign->operator_kind, SHIP_ASSET_OPERATOR_NONE);
    ASSERT(actor_principal_equal(
        &foreign->owner_principal, &foreign_owner));
    ASSERT(!test_has_station_hull_request(&w, 0, HULL_CLASS_MINER));
}

TEST(test_player_reconnect_transfer_moves_ship_asset_binding) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *src = &w.players[0];
    server_player_t *dst = &w.players[1];
    src->id = 0;
    dst->id = 1;
    src->connected = true;
    dst->connected = true;
    player_init_ship(src, &w);
    player_init_ship(dst, &w);
    uint32_t src_asset_id = src->ship_asset_id;
    uint32_t dst_asset_id = dst->ship_asset_id;
    ASSERT(src_asset_id != SHIP_ASSET_ID_NONE);
    ASSERT(dst_asset_id != SHIP_ASSET_ID_NONE);
    ASSERT(src_asset_id != dst_asset_id);
    int asset_count_before = test_active_ship_asset_count(&w);

    src->current_station = 1;
    src->nearby_station = 1;
    src->docked = true;
    src->in_dock_range = true;
    src->docking_approach = true;
    src->dock_berth = 2;
    src->ship->hull = 42.0f;
    src->ship->pos = v2(9999.0f, -8888.0f);
    src->ship->angle = 1.25f;
    int pod_idx = test_spawn_exact_pod(
        &w, src->ship->pos, COMMODITY_FERRITE_INGOT, 1);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));

    ASSERT(world_player_transfer_ship_state(&w, 1, 0));

    ASSERT_EQ_INT(test_active_ship_asset_count(&w), asset_count_before);
    ASSERT_EQ_INT(src->ship_asset_id, SHIP_ASSET_ID_NONE);
    ASSERT_EQ_INT(dst->ship_asset_id, src_asset_id);
    ASSERT_EQ_INT(dst->current_station, 1);
    ASSERT_EQ_INT(dst->nearby_station, 1);
    ASSERT(dst->docked);
    ASSERT(dst->in_dock_range);
    ASSERT(!dst->docking_approach);
    ASSERT_EQ_INT(dst->dock_berth, 2);
    ASSERT_EQ_FLOAT(dst->ship->hull, 42.0f, 0.001f);
    ASSERT(v2_dist_sq(dst->ship->pos, w.stations[1].pos) < 1000.0f * 1000.0f);
    ASSERT_EQ_INT(dst->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(dst->ship->towed_pods[0], pod_idx);
    ASSERT_EQ_INT(src->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), 1);
    entity_ref_t pod_ref = world_entity_ref_for_slot(
        &w, ENTITY_KIND_CARGO_POD, pod_idx, -1);
    const tow_link_t *tow = world_tow_link_for_target_const(&w, pod_ref);
    ASSERT(tow != NULL);
    ASSERT(entity_ref_equal(tow->source, dst->ship_ref));

    const ship_asset_t *moved = world_ship_asset_by_id_const(&w, src_asset_id);
    ASSERT(moved != NULL);
    ASSERT_EQ_INT(moved->status, SHIP_ASSET_STATUS_ASSIGNED);
    ASSERT_EQ_INT(moved->operator_kind, SHIP_ASSET_OPERATOR_PLAYER);
    ASSERT_EQ_INT(moved->operator_slot, 1);
    ASSERT_EQ_INT(moved->custody_station, 1);
    ASSERT_EQ_FLOAT(moved->ship->hull, 42.0f, 0.001f);

    const ship_asset_t *released = world_ship_asset_by_id_const(&w, dst_asset_id);
    ASSERT(released != NULL);
    ASSERT_EQ_INT(released->status, SHIP_ASSET_STATUS_STORED);
    ASSERT_EQ_INT(released->operator_kind, SHIP_ASSET_OPERATOR_NONE);
    ASSERT_EQ_INT(released->operator_slot, -1);
}

TEST(test_ship_asset_sync_rejects_non_world_player_pointer) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    sp->id = 0;
    player_init_ship(sp, &w);
    uint32_t asset_id = sp->ship_asset_id;
    ASSERT(asset_id != SHIP_ASSET_ID_NONE);

    SERVER_PLAYER_DECL(outsider);
    ASSERT(ship_copy(outsider.ship, sp->ship));
    outsider.ship_asset_id = asset_id;
    outsider.ship->hull = 7.0f;
    ASSERT(!world_ship_asset_sync_from_player(&w, &outsider));
    const ship_asset_t *asset = world_ship_asset_by_id_const(&w, asset_id);
    ASSERT(asset != NULL);
    ASSERT_EQ_INT(asset->operator_slot, 0);
    ASSERT_EQ_FLOAT(asset->ship->hull, sp->ship->hull, 0.001f);
}

TEST(test_server_player_clear_transient_input_resets_spawn_motion) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    sp->id = 0;
    player_init_ship(sp, &w);

    sp->input.thrust = -1.0f;
    sp->input.turn = 1.0f;
    sp->input.mine = true;
    sp->input.reverse_thrust = true;
    sp->input.boost = true;
    sp->input.tractor_hold = true;
    sp->input.mining_target_hint = 12;
    sp->input.service_sell_only = COMMODITY_FERRITE_ORE;
    sp->input.service_sell_grade = MINING_GRADE_RARE;
    sp->movement_queue_count = 1;
    sp->movement_queue[0].intent.thrust = -1.0f;
    sp->last_input_seq = 42;
    sp->last_input_tick = 1234;
    sp->boost_hold_timer = 2.0f;
    sp->actual_thrusting = true;
    sp->docking_approach = true;
    sp->beam_active = true;
    sp->scan_active = true;
    sp->scan_target_index = 9;
    sp->ship->tractor_active = true;

    server_player_clear_transient_input(sp);

    ASSERT_EQ_FLOAT(sp->input.thrust, 0.0f, 0.001f);
    ASSERT_EQ_FLOAT(sp->input.turn, 0.0f, 0.001f);
    ASSERT(!sp->input.mine);
    ASSERT(!sp->input.reverse_thrust);
    ASSERT(!sp->input.boost);
    ASSERT(!sp->input.tractor_hold);
    ASSERT_EQ_INT(sp->input.mining_target_hint, -1);
    ASSERT_EQ_INT(sp->input.service_sell_only, COMMODITY_COUNT);
    ASSERT_EQ_INT(sp->input.service_sell_grade, MINING_GRADE_COUNT);
    ASSERT_EQ_INT(sp->movement_queue_count, 0);
    ASSERT_EQ_INT(sp->last_input_seq, 0);
    ASSERT_EQ_INT((int)sp->last_input_tick, 0);
    ASSERT_EQ_FLOAT(sp->boost_hold_timer, 0.0f, 0.001f);
    ASSERT(!sp->actual_thrusting);
    ASSERT(!sp->docking_approach);
    ASSERT(!sp->beam_active);
    ASSERT(!sp->scan_active);
    ASSERT_EQ_INT(sp->scan_target_index, -1);
    ASSERT(!sp->ship->tractor_active);
}

TEST(test_player_release_returns_provisional_loaner_to_storage) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = false;
    int asset_count_before = test_active_ship_asset_count(&w);
    int stored_before = world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER);

    player_init_ship(sp, &w);

    uint32_t asset_id = sp->ship_asset_id;
    ASSERT(asset_id != SHIP_ASSET_ID_NONE);
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), asset_count_before);
    ASSERT_EQ_INT(world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER),
                  stored_before - 1);
    const ship_asset_t *assigned = world_ship_asset_by_id_const(&w, asset_id);
    ASSERT(assigned != NULL);
    ASSERT_EQ_INT(assigned->status, SHIP_ASSET_STATUS_ASSIGNED);
    ASSERT_EQ_INT(assigned->operator_kind, SHIP_ASSET_OPERATOR_PLAYER);
    ASSERT_EQ_INT(assigned->operator_slot, 0);

    ASSERT(world_player_release_ship_asset(&w, 0));

    ASSERT_EQ_INT(sp->ship_asset_id, SHIP_ASSET_ID_NONE);
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), asset_count_before);
    ASSERT_EQ_INT(world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER),
                  stored_before);
    const ship_asset_t *released = world_ship_asset_by_id_const(&w, asset_id);
    ASSERT(released != NULL);
    ASSERT(released->loaner);
    actor_principal_t station_owner = actor_principal_none();
    ASSERT(actor_principal_from_station(&w, 0, &station_owner));
    ASSERT(actor_principal_equal(
        &released->owner_principal, &station_owner));
    ASSERT_EQ_INT(released->status, SHIP_ASSET_STATUS_STORED);
    ASSERT_EQ_INT(released->operator_kind, SHIP_ASSET_OPERATOR_NONE);
    ASSERT_EQ_INT(released->operator_slot, -1);
    ASSERT_EQ_INT(released->custody_station, 0);
}

TEST(test_player_release_stores_owned_hull_for_reclaim) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = true;
    sp->pubkey_set = true;
    sp->pubkey_proof_ok = true;
    sp->pubkey_challenge_consumed = true;
    sp->pubkey_identity_finalized = true;
    memset(sp->session_token, 0x41, sizeof(sp->session_token));
    memset(sp->pubkey, 0x82, sizeof(sp->pubkey));

    actor_principal_t player_owner = actor_principal_none();
    ASSERT(actor_principal_from_verified_player(
        sp, &player_owner));
    ship_asset_t *asset = world_ship_asset_mint(
        &w, HULL_CLASS_HAULER, &player_owner, 1,
        SHIP_ASSET_PROVENANCE_SHIPYARD, false, 1);
    ASSERT(asset != NULL);
    int asset_count_before = test_active_ship_asset_count(&w);

    player_init_ship(sp, &w);
    ASSERT_EQ_INT(sp->ship_asset_id, asset->asset_id);
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), asset_count_before);
    sp->current_station = 1;
    sp->nearby_station = 1;
    sp->docked = true;
    sp->ship->hull = 37.5f;
    sp->ship->angle = 0.75f;

    ASSERT(world_player_release_ship_asset(&w, 0));

    ASSERT_EQ_INT(sp->ship_asset_id, SHIP_ASSET_ID_NONE);
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), asset_count_before);
    ASSERT(actor_principal_equal(
        &asset->owner_principal, &player_owner));
    ASSERT_EQ_INT(asset->status, SHIP_ASSET_STATUS_STORED);
    ASSERT_EQ_INT(asset->operator_kind, SHIP_ASSET_OPERATOR_NONE);
    ASSERT_EQ_INT(asset->operator_slot, -1);
    ASSERT_EQ_INT(asset->custody_station, 1);
    ASSERT_EQ_FLOAT(asset->ship->hull, 37.5f, 0.001f);
    ASSERT_EQ_FLOAT(asset->ship->angle, 0.75f, 0.001f);

    ship_cleanup(sp->ship);
    memset(sp, 0, sizeof(*sp));
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = true;
    sp->pubkey_set = true;
    sp->pubkey_proof_ok = true;
    sp->pubkey_challenge_consumed = true;
    sp->pubkey_identity_finalized = true;
    memset(sp->session_token, 0x41, sizeof(sp->session_token));
    memset(sp->pubkey, 0x82, sizeof(sp->pubkey));

    player_init_ship(sp, &w);

    ASSERT_EQ_INT(sp->ship_asset_id, asset->asset_id);
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), asset_count_before);
    ASSERT_EQ_INT(asset->status, SHIP_ASSET_STATUS_ASSIGNED);
    ASSERT_EQ_INT(asset->operator_kind, SHIP_ASSET_OPERATOR_PLAYER);
    ASSERT_EQ_INT(asset->operator_slot, 0);
    ASSERT(actor_principal_equal(
        &asset->owner_principal, &player_owner));
    ASSERT_EQ_INT(sp->current_station, 1);
    ASSERT_EQ_FLOAT(sp->ship->hull, 37.5f, 0.001f);
}

TEST(test_player_init_ship_null_context_safe) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(NULL, &w);

    SERVER_PLAYER_DECL(sp);
    player_init_ship(&sp, NULL);
    ASSERT_EQ_INT(sp.ship->hull_class, HULL_CLASS_MINER);
    ASSERT(sp.ship->hull > 0.0f);
    ASSERT(sp.docked);
    ASSERT_EQ_INT(sp.current_station, 0);

    anchor_ship_in_station(NULL, &w);
    sp.ship->vel = v2(12.0f, -7.0f);
    anchor_ship_in_station(&sp, NULL);
    ASSERT_EQ_FLOAT(sp.ship->vel.x, 0.0f, 0.001f);
    ASSERT_EQ_FLOAT(sp.ship->vel.y, 0.0f, 0.001f);
}

TEST(test_player_respawn_retires_asset_and_claims_loaner) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    uint32_t old_asset_id = w.players[0].ship_asset_id;
    ASSERT(old_asset_id != SHIP_ASSET_ID_NONE);
    w.players[0].ship->cargo[COMMODITY_FERRITE_INGOT] = 3.0f;
    w.players[0].docked = false;
    w.players[0].in_dock_range = false;
    w.players[0].input.reset = true;

    world_sim_step(&w, SIM_DT);

    ASSERT(w.players[0].ship_asset_id != SHIP_ASSET_ID_NONE);
    ASSERT(w.players[0].ship_asset_id != old_asset_id);
    const ship_asset_t *old_asset =
        world_ship_asset_by_id_const(&w, old_asset_id);
    ASSERT(old_asset != NULL);
    ASSERT(old_asset->destroyed);
    ASSERT_EQ_INT(old_asset->status, SHIP_ASSET_STATUS_DESTROYED);
    const ship_asset_t *new_asset =
        world_ship_asset_by_id_const(&w, w.players[0].ship_asset_id);
    ASSERT(new_asset != NULL);
    ASSERT(new_asset->loaner);
    ASSERT_EQ_INT(new_asset->operator_kind, SHIP_ASSET_OPERATOR_PLAYER);
}

TEST(test_player_respawn_without_loaner_waits_for_shipyard_asset) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    server_player_t *sp = &w.players[0];
    sp->connected = true;
    uint32_t old_asset_id = sp->ship_asset_id;
    ASSERT(old_asset_id != SHIP_ASSET_ID_NONE);

    for (int s = 0; s < SIGNAL_ROOT_STATION_COUNT; s++)
        ASSERT(test_destroy_stored_station_loaners(&w, s) > 0);
    ASSERT_EQ_INT(world_station_stored_hull_count(&w, 0, HULL_CLASS_MINER), 0);
    int frames = 0, lasers = 0, tractors = 0;
    ASSERT(shipyard_hull_cost(HULL_CLASS_MINER, &frames, &lasers, &tractors));
    ASSERT(station_finished_mint(&w.stations[1], COMMODITY_FRAME, frames, NULL) == frames);
    ASSERT(station_finished_mint(&w.stations[1], COMMODITY_LASER_MODULE, lasers, NULL) == lasers);
    ASSERT(station_finished_mint(&w.stations[1], COMMODITY_TRACTOR_MODULE, tractors, NULL) == tractors);
    ASSERT(test_anchor_station_legacy_cargo(&w, 1));
    int active_before_death = test_active_ship_asset_count(&w);

    sp->docked = false;
    sp->in_dock_range = false;
    sp->input.reset = true;
    world_sim_step(&w, SIM_DT);

    const ship_asset_t *old_asset = world_ship_asset_by_id_const(&w, old_asset_id);
    ASSERT(old_asset != NULL);
    ASSERT(old_asset->destroyed);
    ASSERT_EQ_INT(old_asset->status, SHIP_ASSET_STATUS_DESTROYED);
    ASSERT_EQ_INT(sp->ship_asset_id, SHIP_ASSET_ID_NONE);
    ASSERT(sp->docked);
    ASSERT_EQ_INT(sp->current_station, 0);
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), active_before_death);
    ASSERT(test_has_station_hull_request(&w, 0, HULL_CLASS_MINER));

    sp->input.launch = true;
    world_sim_step(&w, SIM_DT);
    ASSERT(sp->docked);
    ASSERT_EQ_INT(sp->ship_asset_id, SHIP_ASSET_ID_NONE);

    world_sim_step(&w, 120.0f);
    ASSERT(sp->docked);
    ASSERT(sp->ship_asset_id != SHIP_ASSET_ID_NONE);
    const ship_asset_t *replacement =
        world_ship_asset_by_id_const(&w, sp->ship_asset_id);
    ASSERT(replacement != NULL);
    ASSERT(replacement->loaner);
    ASSERT_EQ_INT(replacement->provenance, SHIP_ASSET_PROVENANCE_SHIPYARD);
    ASSERT_EQ_INT(replacement->operator_kind, SHIP_ASSET_OPERATOR_PLAYER);
    ASSERT_EQ_INT(replacement->operator_slot, 0);
    ASSERT_EQ_INT(replacement->custody_station, 0);

    sp->input.launch = true;
    world_sim_step(&w, SIM_DT);
    ASSERT(!sp->docked);
    ASSERT_EQ_INT(sp->ship_asset_id, replacement->asset_id);
}

TEST(test_crash_respawn_uses_available_station_loaner) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    actor_principal_t player = actor_principal_none();
    ASSERT(test_make_verified_player_principal(sp, 0x42, &player));
    ASSERT(test_destroy_stored_station_loaners(&w, 1) > 0);

    /* Helios's remaining loaners belong to another borrower. */
    actor_principal_t borrower = actor_principal_none();
    ASSERT(test_make_principal(ACTOR_PRINCIPAL_PLAYER, 0x53, &borrower));
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_asset_t *asset = &w.ship_assets[i];
        if (asset->active && asset->loaner &&
            asset->custody_station == 2 &&
            asset->status == SHIP_ASSET_STATUS_STORED)
            asset->borrower_principal = borrower;
    }
    float balance_before = ledger_balance_by_pubkey(&w.stations[0], sp->pubkey);
    float crash_station_balance = ledger_balance_by_pubkey(&w.stations[1], sp->pubkey);
    uint32_t old_asset_id = sp->ship_asset_id;
    sp->docked = false;
    sp->in_dock_range = false;
    sp->ship->hull = 1.0f;
    vec2 module = module_world_pos_ring(&w.stations[1], 1, 1);
    sp->ship->pos = v2(module.x + 60.0f, module.y);
    sp->ship->vel = v2(-2000.0f, 0.0f);

    bool died = false;
    for (int tick = 0; tick < 10 && !died; tick++) {
        world_sim_step(&w, SIM_DT);
        for (int i = 0; i < w.events.count; i++) {
            const sim_event_t *ev = &w.events.events[i];
            if (ev->type != SIM_EVENT_DEATH || ev->player_id != sp->id) continue;
            died = true;
            ASSERT_EQ_INT(ev->death.respawn_station, 0);
            ASSERT_EQ_FLOAT(ev->death.respawn_fee,
                            (float)station_spawn_fee(&w.stations[0]), 0.01f);
        }
    }
    ASSERT(died);
    ASSERT(sp->docked);
    ASSERT_EQ_INT(sp->current_station, 0);
    ASSERT(sp->ship_asset_id != SHIP_ASSET_ID_NONE);
    ASSERT(sp->ship_asset_id != old_asset_id);
    ASSERT(sp->ship->hull > 0.0f);
    ASSERT_EQ_FLOAT(ledger_balance_by_pubkey(&w.stations[0], sp->pubkey),
                    balance_before - (float)station_spawn_fee(&w.stations[0]), 0.01f);
    ASSERT_EQ_FLOAT(ledger_balance_by_pubkey(&w.stations[1], sp->pubkey),
                    crash_station_balance, 0.01f);
    sp->input.launch = true;
    world_sim_step(&w, SIM_DT);
    ASSERT(!sp->docked);
}

TEST(test_waiting_player_can_launch_with_another_station_loaner) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->session_ready = true;
    ship_asset_t *old = world_ship_asset_by_id(&w, sp->ship_asset_id);
    ASSERT(old != NULL);
    old->destroyed = true;
    old->status = SHIP_ASSET_STATUS_DESTROYED;
    sp->ship_asset_id = SHIP_ASSET_ID_NONE;
    sp->ship->hull = 0.0f;
    ASSERT(test_destroy_stored_station_loaners(&w, 0) > 0);
    int nearest = v2_dist_sq(w.stations[0].pos, w.stations[1].pos) <=
                  v2_dist_sq(w.stations[0].pos, w.stations[2].pos) ? 1 : 2;
    sp->input.launch = true;
    world_sim_step(&w, SIM_DT);
    ASSERT(!sp->docked);
    ASSERT_EQ_INT(sp->current_station, nearest);
    ASSERT(sp->ship_asset_id != SHIP_ASSET_ID_NONE);
    ASSERT(sp->ship->hull > 0.0f);
}

TEST(test_ship_asset_mint_reclaims_destroyed_unreferenced_slots) {
    WORLD_DECL;
    actor_principal_t station_owner = actor_principal_none();
    ASSERT(test_make_principal(
        ACTOR_PRINCIPAL_STATION, 0x51, &station_owner));
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_asset_t *asset = world_ship_asset_mint(
            &w, HULL_CLASS_MINER, &station_owner, 0,
            SHIP_ASSET_PROVENANCE_GENESIS, false, 0);
        ASSERT(asset != NULL);
    }
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), MAX_SHIP_ASSETS);

    uint32_t first_id = w.ship_assets[0].asset_id;
    w.ship_assets[0].owner_quarantine_record_id = UINT64_C(99);
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        w.ship_assets[i].destroyed = true;
        w.ship_assets[i].status = SHIP_ASSET_STATUS_DESTROYED;
        w.ship_assets[i].operator_kind = SHIP_ASSET_OPERATOR_NONE;
        w.ship_assets[i].operator_slot = -1;
    }

    ship_asset_t *fresh = world_ship_asset_mint(
        &w, HULL_CLASS_HAULER, &station_owner, 0,
        SHIP_ASSET_PROVENANCE_SHIPYARD, false, 0);
    ASSERT(fresh != NULL);
    ASSERT(fresh->asset_id != first_id);
    ASSERT(!fresh->destroyed);
    ASSERT_EQ_INT(fresh->status, SHIP_ASSET_STATUS_STORED);
    ASSERT_EQ_INT(fresh->hull_class, HULL_CLASS_HAULER);
    ASSERT(fresh->owner_quarantine_record_id == 0);
}

TEST(test_spawn_npc_bootstrap_does_not_queue_shipyard_build) {
    WORLD_DECL;
    world_reset(&w);
    int active_before = test_active_ship_asset_count(&w);
    int pending_before = w.stations[1].pending_ship_build_count;
    ASSERT_EQ_INT(world_station_stored_hull_count(&w, 1, HULL_CLASS_HAULER), 0);

    int slot = spawn_npc(&w, 1, NPC_ROLE_HAULER);

    ASSERT(slot >= 0);
    ASSERT_EQ_INT(w.stations[1].pending_ship_build_count, pending_before);
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), active_before + 1);
    const npc_ship_t *npc = &w.npc_ships[slot];
    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT(npc->ship_asset_id != SHIP_ASSET_ID_NONE);
    const ship_asset_t *asset = world_ship_asset_by_id_const(&w, npc->ship_asset_id);
    ASSERT(asset != NULL);
    actor_principal_t station_owner = actor_principal_none();
    ASSERT(actor_principal_from_station(
        &w, 1, &station_owner));
    ASSERT(actor_principal_equal(
        &asset->owner_principal, &station_owner));
    ASSERT_EQ_INT(asset->provenance, SHIP_ASSET_PROVENANCE_LEGACY);
    ASSERT_EQ_INT(asset->status, SHIP_ASSET_STATUS_ASSIGNED);
    ASSERT_EQ_INT(asset->operator_kind, SHIP_ASSET_OPERATOR_NPC);
    ASSERT_EQ_INT(asset->operator_slot, slot);
}

TEST(test_npc_asset_claim_requires_controller_registry_slot) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (!w.npc_ships[i].active) continue;
        w.npc_ships[i].active = false;
        w.npc_ships[i].ship_asset_id = SHIP_ASSET_ID_NONE;
    }
    int character_cap = (int)(sizeof(w.characters) / sizeof(w.characters[0]));
    for (int i = 0; i < character_cap; i++) {
        w.characters[i].active = true;
        w.characters[i].kind = CHARACTER_KIND_PLAYER;
        w.characters[i].actor_slot = -1;
    }
    actor_principal_t station_owner = actor_principal_none();
    ASSERT(actor_principal_from_station(
        &w, 0, &station_owner));
    ship_asset_t *asset = world_ship_asset_mint(
        &w, HULL_CLASS_NPC_MINER, &station_owner, 0,
        SHIP_ASSET_PROVENANCE_GENESIS, false, 0);
    ASSERT(asset != NULL);
    int active_assets_before = test_active_ship_asset_count(&w);

    int slot = ship_asset_claim_for_npc(&w, 0, NPC_ROLE_MINER);

    ASSERT_EQ_INT(slot, -1);
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), active_assets_before);
    ASSERT(!asset->destroyed);
    ASSERT_EQ_INT(asset->status, SHIP_ASSET_STATUS_STORED);
    ASSERT_EQ_INT(asset->operator_kind, SHIP_ASSET_OPERATOR_NONE);
    ASSERT_EQ_INT(asset->operator_slot, -1);
    for (int i = 0; i < MAX_NPC_SHIPS; i++)
        ASSERT(!w.npc_ships[i].active);
}

TEST(test_shipyard_keeps_completed_build_when_asset_registry_full) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    int frames = 0, lasers = 0, tractors = 0;
    ASSERT(shipyard_hull_cost(HULL_CLASS_MINER, &frames, &lasers, &tractors));
    ASSERT(station_finished_mint(st, COMMODITY_FRAME, frames, NULL) == frames);
    ASSERT(station_finished_mint(st, COMMODITY_LASER_MODULE, lasers, NULL) == lasers);
    ASSERT(station_finished_mint(st, COMMODITY_TRACTOR_MODULE, tractors, NULL) == tractors);
    ASSERT(test_anchor_station_legacy_cargo(&w, 1));
    ASSERT(shipyard_queue_station_hull_request(&w, 1, HULL_CLASS_MINER));
    ASSERT_EQ_INT(st->pending_ship_build_count, 1);
    actor_principal_t requester = actor_principal_none();
    ASSERT(actor_principal_from_station(&w, 1, &requester));
    ASSERT(actor_principal_equal(
        &st->pending_ship_builds[0].owner_principal, &requester));
    actor_principal_t station_owner = actor_principal_none();
    ASSERT(actor_principal_from_station(
        &w, 0, &station_owner));

    while (test_active_ship_asset_count(&w) < MAX_SHIP_ASSETS) {
        ship_asset_t *asset = world_ship_asset_mint(
            &w, HULL_CLASS_MINER, &station_owner, 0,
            SHIP_ASSET_PROVENANCE_GENESIS, false, 0);
        ASSERT(asset != NULL);
    }
    ASSERT_EQ_INT(test_active_ship_asset_count(&w), MAX_SHIP_ASSETS);

    world_sim_step(&w, 120.0f);

    ASSERT_EQ_INT(st->pending_ship_build_count, 1);
    ASSERT_EQ_INT(st->pending_ship_builds[0].hull_class, HULL_CLASS_MINER);
    ASSERT(st->pending_ship_builds[0].build_progress >= 1.0f);
}

TEST(test_world_reset_prospect_workers_leave_idle) {
    WORLD_DECL;
    world_reset(&w);

    for (int i = 0; i < 480; i++)
        world_sim_step(&w, SIM_DT);

    int prospect_workers = 0;
    int active_assignments = 0;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        const npc_ship_t *npc = &w.npc_ships[i];
        if (!npc->active || npc->home_station != 0) continue;
        if (npc->role != NPC_ROLE_MINER &&
            npc->role != NPC_ROLE_HAULER &&
            npc->role != NPC_ROLE_TOW)
            continue;
        prospect_workers++;
        if (npc->state != NPC_STATE_DOCKED &&
            npc->state != NPC_STATE_IDLE) {
            active_assignments++;
        }
    }
    ASSERT_EQ_INT(prospect_workers, 2);
    ASSERT(active_assignments > 0);
}

TEST(test_neural_worker_refits_only_from_home_credit_and_modules) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_MINER,
                                         HULL_CLASS_NPC_MINER);
    ASSERT(slot >= 0);
    npc_ship_t *worker = &w.npc_ships[slot];
    ship_t *ship = world_npc_ship_for(&w, slot);
    ASSERT(ship != NULL);
    worker->state = NPC_STATE_DOCKED;
    worker->state_timer = 0.0f;
    worker->ship->mining_level = 0;
    ship->mining_level = 0;
    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_LASER_MODULE, 8));
    ledger_earn(&w.stations[0], worker->session_token, 1000.0f);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(ship->mining_level, 1);
    ASSERT_EQ_INT(worker->ship->mining_level, 1);
    ASSERT_EQ_INT(station_finished_count(&w.stations[0],
                                         COMMODITY_LASER_MODULE), 0);
    ASSERT(ledger_balance(&w.stations[0], worker->session_token) < 1000.0f);
}

TEST(test_neural_worker_posts_home_refit_import_contract) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_LASER_MODULE, 0));
    ASSERT(test_set_station_finished_units(&w.stations[2],
                                           COMMODITY_LASER_MODULE, 16));

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_MINER,
                                         HULL_CLASS_NPC_MINER);
    ASSERT(slot >= 0);
    npc_ship_t *worker = &w.npc_ships[slot];
    worker->state = NPC_STATE_DOCKED;
    worker->state_timer = 0.0f;
    memset(&worker->ship->knowledge, 0, sizeof(worker->ship->knowledge));
    knowledge_view_configure(&worker->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    step_npc_ships(&w, SIM_DT);

    int found = 0;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        const contract_t *ct = &w.contracts[k];
        if (!ct->active || ct->action != CONTRACT_TRACTOR) continue;
        if (ct->station_index != 0) continue;
        if (ct->commodity != COMMODITY_LASER_MODULE) continue;
        ASSERT(ct->quantity_needed >= 8.0f);
        found++;
    }
    ASSERT_EQ_INT(found, 1);
}

TEST(test_ship_death_drops_cargo_pods) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    sp->docked = false;
    sp->ship->pos = v2_add(w.stations[0].pos, v2(120.0f, 0.0f));
    sp->ship->cargo[COMMODITY_FERRITE_ORE] = 45.0f;
    sp->input.reset = true;

    world_sim_step(&w, SIM_DT);

    int pods = 0;
    int total = 0;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w.cargo_pods[i];
        if (!pod->active) continue;
        ASSERT_EQ_INT(pod->kind, CARGO_POD_CARGO);
        ASSERT_EQ_INT(pod->commodity, COMMODITY_FERRITE_ORE);
        pods++;
        total += pod->quantity;
    }
    ASSERT_EQ_INT(pods,
                  (45 + CARGO_POD_UNIT_CAPACITY - 1) /
                  CARGO_POD_UNIT_CAPACITY);
    ASSERT_EQ_INT(total, 45);
}

TEST(test_held_pickup_leaves_sold_cargo_until_fresh_press) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = &w.stations[1];
    int hopper = station_find_hopper_for(st, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper >= 0);
    vec2 center = module_world_pos_ring(st, st->modules[hopper].ring, st->modules[hopper].slot);
    vec2 radial = v2_norm(v2_sub(center, st->pos));
    vec2 mouth = v2_add(center, v2_scale(radial, 65.0f));
    server_player_t *sp = test_prepare_undocked_tractor_player(&w, v2_add(mouth, v2_scale(radial, 70)));
    int pod = test_spawn_exact_pod(&w, mouth, COMMODITY_FERRITE_INGOT, 7);
    ASSERT(pod >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod, 0));
    float before = ledger_balance(st, sp->session_token);
    world_sim_step(&w, SIM_DT);
    float paid = ledger_balance(st, sp->session_token);
    ASSERT(paid > before);
    for (int i = 0; i < 12; i++) {
        ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod]), -1);
        ASSERT_EQ_INT(cargo_pod_custody_station(&w.cargo_pods[pod]), 1);
        world_sim_step(&w, SIM_DT);
    }
    ASSERT_EQ_FLOAT(ledger_balance(st, sp->session_token), paid, 0.001f);
    sp->input.tractor_hold = false;
    world_sim_step(&w, SIM_DT);
    sp->input.tractor_hold = true;
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod]), 0);
    ASSERT_EQ_FLOAT(ledger_balance(st, sp->session_token), paid, 0.001f);
}

TEST(test_towed_cargo_pod_sells_at_matching_intake) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x55, sizeof(sp->session_token));
    station_t *st = &w.stations[1];
    st->base_price[COMMODITY_FERRITE_INGOT] = 10.0f;
    float before = station_inventory_amount(st, COMMODITY_FERRITE_INGOT);
    int hopper_idx = station_find_hopper_for(st, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper_idx >= 0);
    vec2 hopper_pos = module_world_pos_ring(
        st, st->modules[hopper_idx].ring, st->modules[hopper_idx].slot);

    int pod_idx = test_spawn_exact_pod(&w, hopper_pos,
                                       COMMODITY_FERRITE_INGOT, 7);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));

    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT_EQ_INT(w.cargo_pods[pod_idx].commodity, COMMODITY_FERRITE_INGOT);
    ASSERT_EQ_INT(w.cargo_pods[pod_idx].quantity, 7);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                            1, hopper_idx));
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_FLOAT(station_inventory_amount(
                        st, COMMODITY_FERRITE_INGOT),
                    before + 7.0f, 0.01f);
    ASSERT(sp->ship->stat_credits_earned >= 70.0f);
}

TEST(test_kepler_ingot_hopper_auto_trades_and_feeds_frame_press) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++)
        w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    station_t *kepler = &w.stations[1];
    server_player_t *sp = &w.players[0];
    int dock_idx = test_first_dock_module_idx(kepler);
    int press_idx = -1;
    for (int m = 0; m < kepler->module_count; m++) {
        if (!kepler->modules[m].scaffold &&
            kepler->modules[m].type == MODULE_FRAME_PRESS) {
            press_idx = m;
            break;
        }
    }
    int hopper_idx = station_find_hopper_for(
        kepler, COMMODITY_FERRITE_INGOT);
    int work_index = -1;
    for (int contract = 0; contract < MAX_CONTRACTS; contract++) {
        if (w.contracts[contract].active &&
            starter_refit_work_order_matches(
                &w.contracts[contract])) {
            work_index = contract;
            break;
        }
    }
    ASSERT(dock_idx >= 0);
    ASSERT(press_idx >= 0);
    ASSERT(hopper_idx >= 0);
    ASSERT(work_index >= 0);

    /* Put Kepler's ingot intake on the far side from its dock. A normal dock
     * must not consume this cargo: the player has to tow it to the matching
     * hopper, where the physical handoff is the sale. */
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        kepler->arm_speed[arm] = 0.0f;
        kepler->arm_omega[arm] = 0.0f;
    }
    kepler->arm_rotation[0] = 0.0f;
    kepler->arm_rotation[1] = PI_F;
    kepler->arm_rotation[2] = PI_F;
    vec2 dock_pos = module_world_pos_ring(
        kepler, kepler->modules[dock_idx].ring,
        kepler->modules[dock_idx].slot);
    vec2 press_pos = module_world_pos_ring(
        kepler, kepler->modules[press_idx].ring,
        kepler->modules[press_idx].slot);
    vec2 hopper_pos = module_world_pos_ring(
        kepler, kepler->modules[hopper_idx].ring,
        kepler->modules[hopper_idx].slot);
    ASSERT(v2_dist_sq(dock_pos, press_pos) >
           HOPPER_PULL_RANGE * HOPPER_PULL_RANGE);
    ASSERT(v2_dist_sq(dock_pos, hopper_pos) >
           HOPPER_PULL_RANGE * HOPPER_PULL_RANGE);

    manifest_clear(&kepler->manifest);
    memset(kepler->_inventory_cache, 0,
           sizeof(kepler->_inventory_cache));
    memset(kepler->_finished_residue, 0,
           sizeof(kepler->_finished_residue));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        kepler->modules[m].input_buffer = 0.0f;
        kepler->modules[m].output_buffer = 0.0f;
        kepler->modules[m].craft_progress = 0.0f;
    }

    enum { INGOT_BATCH = 8 };
    cargo_unit_t ingots[INGOT_BATCH] = {0};
    for (int unit = 0; unit < INGOT_BATCH; unit++) {
        uint8_t fragment_pub[32] = {0};
        fragment_pub[30] = 0x5d;
        fragment_pub[31] = (uint8_t)unit;
        ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT,
                          MINING_GRADE_FINE,
                          fragment_pub, 0, &ingots[unit]));
        ASSERT(test_anchor_smelt_unit(
            &w, 0, &ingots[unit]));
    }
    int pod_idx = spawn_cargo_pod_with_manifest(
        &w, dock_pos, v2(0.0f, 0.0f),
        COMMODITY_FERRITE_INGOT, ingots, INGOT_BATCH,
        CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);

    player_init_ship(sp, &w);
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = true;
    memset(sp->session_token, 0x5d,
           sizeof(sp->session_token));
    ASSERT(world_cargo_pod_set_player_tractor(
        &w, pod_idx, 0));
    float balance_before = ledger_balance(
        kepler, sp->session_token);

    step_station_cargo_pod_tractors(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(cargo_pod_player_tractor(
                      &w.cargo_pods[pod_idx]), 0);
    ASSERT_EQ_FLOAT(ledger_balance(kepler, sp->session_token),
                    balance_before, 0.001f);

    w.cargo_pods[pod_idx].pos = hopper_pos;
    w.cargo_pods[pod_idx].vel = v2(0.0f, 0.0f);
    step_station_cargo_pod_tractors(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(
                      &w.cargo_pods[pod_idx]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(
        &w.cargo_pods[pod_idx], 1, hopper_idx));
    ASSERT_EQ_INT(cargo_pod_custody_station(
                      &w.cargo_pods[pod_idx]), 1);
    ASSERT(ledger_balance(kepler, sp->session_token) >
           balance_before);
    ASSERT(!w.contracts[work_index].active);
    ASSERT(w.contracts[work_index].quantity_needed <=
           FLOAT_EPSILON);

    bool described_handoff = false;
    for (int event = 0; event < w.events.count; event++) {
        const sim_event_t *ev = &w.events.events[event];
        if (ev->type != SIM_EVENT_SELL ||
            ev->player_id != sp->id ||
            ev->sell.station != 1) continue;
        ASSERT_EQ_INT(ev->sell.commodity,
                      COMMODITY_FERRITE_INGOT);
        ASSERT_EQ_INT(ev->sell.origin_station, 0);
        ASSERT_EQ_INT(ev->sell.quantity, INGOT_BATCH);
        ASSERT_EQ_INT(ev->sell.module, hopper_idx);
        described_handoff = true;
    }
    ASSERT(described_handoff);

    /* The adjacent press can draw only after the delivery arrives. */
    vec2 hopper_hold = v2(0.0f, 0.0f);
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[pod_idx], 1,
        hopper_idx, &hopper_hold));
    w.cargo_pods[pod_idx].pos = hopper_hold;
    w.cargo_pods[pod_idx].vel = station_ring_point_velocity(
        kepler, kepler->modules[hopper_idx].ring,
        hopper_hold);
    for (int unit = 0; unit < INGOT_BATCH; unit++)
        sim_step_station_production(&w, 1.0f);
    world_refresh_station_physical_inventories(&w);

    ASSERT_EQ_INT(test_count_exact_pod_units(
                      &w, COMMODITY_FERRITE_INGOT), 0);
    ASSERT_EQ_FLOAT(station_inventory_amount(
                        kepler, COMMODITY_FRAME),
                    (float)(INGOT_BATCH * CELL_STRUTS_PER_INGOT),
                    0.001f);
}

TEST(test_towed_shell_pod_keeps_shell_after_intake_custody_sale) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    station_t *st = &w.stations[1];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x5a, sizeof(sp->session_token));
    st->base_price[COMMODITY_FERRITE_INGOT] = 10.0f;
    int hopper_idx = station_find_hopper_for(st, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper_idx >= 0);
    vec2 hopper_pos = module_world_pos_ring(
        st, st->modules[hopper_idx].ring, st->modules[hopper_idx].slot);

    cargo_unit_t ingot = {0};
    cargo_unit_t shell = {0};
    uint8_t fragment_pub[32] = {0};
    const uint8_t shell_origin[8] = { 'S','H','E','L','L','S','A','L' };
    fragment_pub[31] = 0x5a;
    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_pub, 0, &ingot));
    ASSERT(hash_legacy_migrate_unit(shell_origin, COMMODITY_FRAME, 0,
                                    &shell));

    int pod_idx = spawn_cargo_pod_with_manifest(
        &w, hopper_pos, v2(0.0f, 0.0f), COMMODITY_FERRITE_INGOT,
        &ingot, 1, CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    cargo_pod_set_shell_frame(&w.cargo_pods[pod_idx], &shell);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));

    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT_EQ_INT(w.cargo_pods[pod_idx].commodity, COMMODITY_FERRITE_INGOT);
    ASSERT_EQ_INT(w.cargo_pods[pod_idx].quantity, 1);
    ASSERT_EQ_INT(w.cargo_pods[pod_idx].manifest_count, 1);
    ASSERT(w.cargo_pods[pod_idx].has_shell_frame);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                            1, hopper_idx));
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT(memcmp(w.cargo_pods[pod_idx].manifest_units[0].pub,
                  ingot.pub, 32) == 0);
    ASSERT(memcmp(w.cargo_pods[pod_idx].shell_frame.pub,
                  shell.pub, 32) == 0);
    ASSERT_EQ_INT(station_finished_count(st, COMMODITY_FERRITE_INGOT), 0);
}

TEST(test_player_keeps_source_crate_until_explicit_release) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    server_player_t *sp = &w.players[0];
    station_t *st = &w.stations[1];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->session_ready = true;
    memset(sp->session_token, 0x44, sizeof(sp->session_token));
    int furnace = -1;
    for (int i = 0; i < st->module_count; i++)
        if (st->modules[i].type == MODULE_FRAME_PRESS) { furnace = i; break; }
    ASSERT(furnace >= 0);
    station_module_t *module = &st->modules[furnace];
    vec2 position = module_world_pos_ring(st, module->ring, module->slot);
    int index = test_spawn_exact_pod(&w, position, COMMODITY_FRAME, 6);
    ASSERT(index >= 0);
    cargo_pod_t *pod = &w.cargo_pods[index];
    for (uint16_t i = 0; i < pod->manifest_count; i++)
        pod->manifest_units[i].origin_station = 1;
    cargo_pod_set_station_custody(pod, 1);
    ASSERT(world_cargo_pod_set_player_tractor(&w, index, 0));
    float before = ledger_balance(st, sp->session_token);
    for (int i = 0; i < 10; i++) step_station_cargo_pod_tractors(&w, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(pod), 0);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_FLOAT(ledger_balance(st, sp->session_token), before, 0.001f);
    world_cargo_pod_clear_tractor(&w, index);
    step_station_cargo_pod_tractors(&w, 0);
    ASSERT(cargo_pod_has_module_tractor(pod));
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_FLOAT(ledger_balance(st, sp->session_token), before, 0.001f);
}

TEST(test_docked_yard_keeps_paid_frame_tow_for_presentation) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *yard = &w.stations[1];
    vec2 dock = module_world_pos_ring(yard, 1, 0);
    server_player_t *sp = test_prepare_undocked_tractor_player(&w, dock);
    sp->docked = true;
    sp->current_station = 1;
    int idx = test_spawn_frame_pod(&w, dock, 6);
    ASSERT(idx >= 0);
    cargo_pod_t *pod = &w.cargo_pods[idx];
    for (int i = 0; i < pod->manifest_count; i++)
        pod->manifest_units[i].origin_station = 1;
    ASSERT(test_anchor_pod_legacy_cargo(&w, 1, idx));
    ASSERT(world_cargo_pod_set_player_tractor(&w, idx, 0));
    ASSERT_EQ_INT(cargo_pod_custody_station(pod), -1);
    for (int i = 0; i < 120; i++) step_station_cargo_pod_tractors(&w, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(pod), 0);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    sp->docked = false;
    step_station_cargo_pod_tractors(&w, 0);
    ASSERT(cargo_pod_has_module_tractor(pod));
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
}

TEST(test_buy_station_held_pod_transfers_custody_to_ship) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    station_t *st = &w.stations[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x44, sizeof(sp->session_token));
    sp->docked = true;
    sp->current_station = 0;
    st->base_price[COMMODITY_FERRITE_INGOT] = 10.0f;
    ledger_earn(st, sp->session_token, 1000.0f);

    int dock_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (st->modules[m].type == MODULE_DOCK &&
            !st->modules[m].scaffold) {
            dock_idx = m;
            break;
        }
    }
    ASSERT(dock_idx >= 0);

    int pod_idx = test_spawn_exact_pod(
        &w, st->pos, COMMODITY_FERRITE_INGOT, 5);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_idx, 0, dock_idx));

    float before = ledger_balance(st, sp->session_token);
    sp->input.buy_product = true;
    sp->input.buy_commodity = COMMODITY_FERRITE_INGOT;
    sp->input.buy_grade = MINING_GRADE_COUNT;

    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), 0);
    ASSERT(!cargo_pod_has_module_tractor(&w.cargo_pods[pod_idx]));
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], pod_idx);
    ASSERT_EQ_INT(cargo_pod_custody_station(&w.cargo_pods[pod_idx]), 0);
    ASSERT_EQ_FLOAT(ledger_balance(st, sp->session_token), before, 0.001f);

    test_move_pod_past_station_charge_boundary(&w, 0, pod_idx);
    world_sim_step(&w, SIM_DT);
    ASSERT(ledger_balance(st, sp->session_token) < before);
}

TEST(test_buy_selected_station_held_pod_transfers_that_pod) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    station_t *st = &w.stations[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x71, sizeof(sp->session_token));
    sp->docked = true;
    sp->current_station = 0;
    st->base_price[COMMODITY_FERRITE_INGOT] = 10.0f;
    ledger_earn(st, sp->session_token, 1000.0f);

    int dock_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (st->modules[m].type == MODULE_DOCK &&
            !st->modules[m].scaffold) {
            dock_idx = m;
            break;
        }
    }
    ASSERT(dock_idx >= 0);

    int first = test_spawn_exact_pod(
        &w, st->pos, COMMODITY_FERRITE_INGOT, 3);
    int selected = test_spawn_exact_pod(
        &w, v2_add(st->pos, v2(12.0f, 0.0f)),
        COMMODITY_FERRITE_INGOT, 5);
    ASSERT(first >= 0);
    ASSERT(selected >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(&w, first, 0, dock_idx));
    ASSERT(world_cargo_pod_set_module_tractor(&w, selected, 0, dock_idx));

    sp->input.buy_product = true;
    sp->input.buy_commodity = COMMODITY_FERRITE_INGOT;
    sp->input.buy_grade = MINING_GRADE_COUNT;
    sp->input.buy_station_pod = true;
    sp->input.buy_station_pod_index = (uint16_t)selected;

    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], selected);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[selected]), 0);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[first],
                                            0, dock_idx));
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[first]), -1);
}

TEST(test_tractor_pull_auto_buys_station_market_pod_on_exit) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++)
        w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    station_t *st = &w.stations[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->session_ready = true;
    sp->id = 0;
    memset(sp->session_token, 0x72,
           sizeof(sp->session_token));
    sp->docked = false;
    sp->current_station = 0;
    sp->nearby_station = 0;
    sp->in_dock_range = true;
    sp->input.tractor_hold = true;
    ledger_earn(st, sp->session_token, 1000.0f);

    int dock_idx = test_first_dock_module_idx(st);
    ASSERT(dock_idx >= 0);
    vec2 dock_pos = module_world_pos_ring(
        st, st->modules[dock_idx].ring,
        st->modules[dock_idx].slot);
    int pod_idx = test_spawn_exact_pod(
        &w, dock_pos, COMMODITY_REPAIR_KIT, 2);
    ASSERT(pod_idx >= 0);
    cargo_pod_set_station_custody(
        &w.cargo_pods[pod_idx], 0);
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, pod_idx, 0, dock_idx));
    sp->ship->pos = dock_pos;
    sp->ship->vel = v2(0.0f, 0.0f);
    float balance_before = ledger_balance(
        st, sp->session_token);

    /* No buy intent or station panel action: the physical tractor pull is
     * the purchase request. Custody stays with the station until the crate
     * actually clears its boundary, so an accidental touch is reversible. */
    ASSERT(!sp->input.buy_product);
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], pod_idx);
    ASSERT_EQ_INT(cargo_pod_player_tractor(
                      &w.cargo_pods[pod_idx]), 0);
    ASSERT_EQ_INT(cargo_pod_custody_station(
                      &w.cargo_pods[pod_idx]), 0);
    ASSERT_EQ_FLOAT(ledger_balance(st, sp->session_token),
                    balance_before, 0.001f);

    test_move_pod_past_station_charge_boundary(
        &w, 0, pod_idx);
    world_sim_step(&w, SIM_DT);
    ASSERT(ledger_balance(st, sp->session_token) <
           balance_before);
    ASSERT_EQ_INT(cargo_pod_custody_station(
                      &w.cargo_pods[pod_idx]), -1);
}

TEST(test_docked_towed_cargo_pod_stays_parked_at_ship) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    sp->session_ready = true;
    sp->docked = true;
    sp->current_station = 0;
    sp->nearby_station = 0;
    sp->in_dock_range = true;
    anchor_ship_in_station(sp, &w);

    int dock_idx = test_first_dock_module_idx(&w.stations[0]);
    ASSERT(dock_idx >= 0);
    int pod_idx = test_spawn_exact_pod(
        &w, v2_add(sp->ship->pos, v2(120.0f, 60.0f)),
        COMMODITY_FERRITE_INGOT, 2);
    ASSERT(pod_idx >= 0);
    w.cargo_pods[pod_idx].vel = v2(520.0f, -180.0f);
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_idx, 0, dock_idx));
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));

    for (int i = 0; i < 24; i++)
        world_sim_step(&w, SIM_DT);

    vec2 expected = v2_add(sp->ship->pos,
                           v2_scale(v2_from_angle(sp->ship->angle + PI_F),
                                    46.0f));
    ASSERT(sp->docked);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], pod_idx);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), 0);
    ASSERT(!cargo_pod_has_module_tractor(&w.cargo_pods[pod_idx]));
    ASSERT_EQ_FLOAT(w.cargo_pods[pod_idx].pos.x, expected.x, 0.01f);
    ASSERT_EQ_FLOAT(w.cargo_pods[pod_idx].pos.y, expected.y, 0.01f);
    ASSERT_EQ_FLOAT(v2_len(w.cargo_pods[pod_idx].vel), 0.0f, 0.001f);
}

TEST(test_cargo_pods_collide_and_separate) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    vec2 pos = v2(5000.0f, 5000.0f);
    int pod_a = spawn_cargo_pod(&w, pos, v2(0.0f, 0.0f),
                                COMMODITY_FRAME, 1, CARGO_POD_CARGO);
    int pod_b = spawn_cargo_pod(&w, pos, v2(0.0f, 0.0f),
                                COMMODITY_FRAME, 1, CARGO_POD_CARGO);
    ASSERT(pod_a >= 0);
    ASSERT(pod_b >= 0);
    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_a].active);
    ASSERT(w.cargo_pods[pod_b].active);
    float dist = v2_len(v2_sub(w.cargo_pods[pod_b].pos,
                               w.cargo_pods[pod_a].pos));
    ASSERT(dist >= w.cargo_pods[pod_a].radius +
                   w.cargo_pods[pod_b].radius);
}

static int test_count_pod_module_tractor_interactions(const world_t *w,
                                                      int pod_idx,
                                                      int station_idx,
                                                      int module_idx) {
    int count = 0;
    if (!w) return 0;
    for (int i = 0; i < w->interactions.count; i++) {
        const sim_interaction_t *it = &w->interactions.items[i];
        if (it->type != SIM_INTERACTION_TRACTOR_BEAM) continue;
        if (it->visual != SIM_INTERACTION_VISUAL_CARGO_POD_MODULE_TRACTOR)
            continue;
        if (it->source.type != SIM_INTERACTION_ENTITY_STATION_MODULE ||
            it->source.index != station_idx || it->source.aux != module_idx) {
            continue;
        }
        if (it->target.type != SIM_INTERACTION_ENTITY_CARGO_POD ||
            it->target.index != pod_idx) {
            continue;
        }
        if (it->intensity <= 0.0f || it->range <= 0.0f) continue;
        count++;
    }
    return count;
}

static bool test_pod_module_tractor_source(const world_t *w,
                                           int pod_idx,
                                           vec2 *out_source) {
    if (!w) return false;
    for (int i = 0; i < w->interactions.count; i++) {
        const sim_interaction_t *it = &w->interactions.items[i];
        if (it->type != SIM_INTERACTION_TRACTOR_BEAM ||
            it->visual != SIM_INTERACTION_VISUAL_CARGO_POD_MODULE_TRACTOR ||
            it->target.type != SIM_INTERACTION_ENTITY_CARGO_POD ||
            it->target.index != pod_idx) {
            continue;
        }
        if (out_source) *out_source = it->source_pos;
        return true;
    }
    return false;
}

TEST(test_station_dock_tractor_spreads_market_pods) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    station_t *st = &w.stations[0];
    int dock_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (st->modules[m].type == MODULE_DOCK &&
            !st->modules[m].scaffold) {
            dock_idx = m;
            break;
        }
    }
    ASSERT(dock_idx >= 0);

    const station_module_t *dock = &st->modules[dock_idx];
    vec2 module_pos = module_world_pos_ring(st, dock->ring, dock->slot);
    vec2 outward = v2_sub(module_pos, st->pos);
    float out_len = v2_len(outward);
    ASSERT(out_len > 0.001f);
    outward = v2_scale(outward, 1.0f / out_len);
    vec2 hold = v2_add(module_pos, v2_scale(outward,
        STATION_MODULE_COL_RADIUS + 26.0f));

    int pod_a = spawn_cargo_pod(&w, hold, v2(0.0f, 0.0f),
                                COMMODITY_FERRITE_INGOT, 3,
                                CARGO_POD_CARGO);
    int pod_b = spawn_cargo_pod(&w, hold, v2(0.0f, 0.0f),
                                COMMODITY_FERRITE_INGOT, 4,
                                CARGO_POD_CARGO);
    ASSERT(pod_a >= 0);
    ASSERT(pod_b >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_a, 0, dock_idx));
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_b, 0, dock_idx));

    for (int i = 0; i < 60; i++)
        world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_a].active);
    ASSERT(w.cargo_pods[pod_b].active);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_a],
                                            0, dock_idx));
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_b],
                                            0, dock_idx));
    ASSERT_EQ_INT(test_count_pod_module_tractor_interactions(
                      &w, pod_a, 0, dock_idx), 1);
    ASSERT_EQ_INT(test_count_pod_module_tractor_interactions(
                      &w, pod_b, 0, dock_idx), 1);
    vec2 emitter = v2(0.0f, 0.0f);
    vec2 source_a = v2(0.0f, 0.0f);
    vec2 source_b = v2(0.0f, 0.0f);
    vec2 anchor_a = v2(0.0f, 0.0f);
    vec2 anchor_b = v2(0.0f, 0.0f);
    ASSERT(station_module_tractor_emitter(
        &w, 0, dock_idx, w.cargo_pods[pod_a].pos, &emitter));
    ASSERT(test_pod_module_tractor_source(&w, pod_a, &source_a));
    ASSERT(test_pod_module_tractor_source(&w, pod_b, &source_b));
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[pod_a], 0, dock_idx, &anchor_a));
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[pod_b], 0, dock_idx, &anchor_b));
    ASSERT_EQ_FLOAT(source_a.x, emitter.x, 0.001f);
    ASSERT_EQ_FLOAT(source_a.y, emitter.y, 0.001f);
    ASSERT(station_module_tractor_emitter(
        &w, 0, dock_idx, w.cargo_pods[pod_b].pos, &emitter));
    ASSERT_EQ_FLOAT(source_b.x, emitter.x, 0.001f);
    ASSERT_EQ_FLOAT(source_b.y, emitter.y, 0.001f);
    ASSERT(v2_dist_sq(anchor_a, anchor_b) > 1.0f);
    ASSERT_EQ_FLOAT(v2_len(v2_sub(emitter, module_pos)),
                    STATION_MODULE_COL_RADIUS, 0.001f);
    float dist = v2_len(v2_sub(w.cargo_pods[pod_b].pos,
                               w.cargo_pods[pod_a].pos));
    ASSERT(dist >= w.cargo_pods[pod_a].radius +
                   w.cargo_pods[pod_b].radius);
}

TEST(test_station_tractor_hold_slots_do_not_shift_when_pod_leaves) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = &w.stations[0];
    int dock_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (!st->modules[m].scaffold &&
            st->modules[m].type == MODULE_DOCK) {
            dock_idx = m;
            break;
        }
    }
    ASSERT(dock_idx >= 0);
    for (int a = 0; a < MAX_ARMS; a++) {
        st->arm_speed[a] = 0.0f;
        st->arm_omega[a] = 0.0f;
    }
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++)
        st->modules[m].active_pulse = 0.0f;

    const station_module_t *dock = &st->modules[dock_idx];
    vec2 module_pos = module_world_pos_ring(st, dock->ring, dock->slot);
    vec2 outward = v2_norm(v2_sub(module_pos, st->pos));
    vec2 mouth = v2_add(module_pos, v2_scale(
        outward, STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    int pod_a = spawn_cargo_pod(&w, mouth, v2(0.0f, 0.0f),
                                COMMODITY_FERRITE_INGOT, 1,
                                CARGO_POD_CARGO);
    int pod_b = spawn_cargo_pod(&w, mouth, v2(0.0f, 0.0f),
                                COMMODITY_FERRITE_INGOT, 1,
                                CARGO_POD_CARGO);
    ASSERT(pod_a >= 0);
    ASSERT(pod_b >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_a, 0, dock_idx));
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_b, 0, dock_idx));

    world_sim_step(&w, SIM_DT);
    vec2 source_before = v2(0.0f, 0.0f);
    vec2 expected_source = v2(0.0f, 0.0f);
    vec2 anchor_before = v2(0.0f, 0.0f);
    ASSERT(test_pod_module_tractor_source(&w, pod_b, &source_before));
    ASSERT(station_module_tractor_emitter(
        &w, 0, dock_idx, w.cargo_pods[pod_b].pos, &expected_source));
    ASSERT_EQ_FLOAT(source_before.x, expected_source.x, 0.001f);
    ASSERT_EQ_FLOAT(source_before.y, expected_source.y, 0.001f);
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[pod_b], 0, dock_idx, &anchor_before));

    w.cargo_pods[pod_a].active = false;
    for (int a = 0; a < MAX_ARMS; a++) {
        st->arm_speed[a] = 0.0f;
        st->arm_omega[a] = 0.0f;
    }
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++)
        st->modules[m].active_pulse = 0.0f;
    world_sim_step(&w, SIM_DT);
    vec2 source_after = v2(0.0f, 0.0f);
    vec2 anchor_after = v2(0.0f, 0.0f);
    ASSERT(test_pod_module_tractor_source(&w, pod_b, &source_after));
    ASSERT(station_module_tractor_emitter(
        &w, 0, dock_idx, w.cargo_pods[pod_b].pos, &expected_source));
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[pod_b], 0, dock_idx, &anchor_after));
    ASSERT_EQ_FLOAT(source_after.x, expected_source.x, 0.001f);
    ASSERT_EQ_FLOAT(source_after.y, expected_source.y, 0.001f);
    ASSERT_EQ_FLOAT(anchor_after.x, anchor_before.x, 0.001f);
    ASSERT_EQ_FLOAT(anchor_after.y, anchor_before.y, 0.001f);
}

TEST(test_station_tractor_pool_slots_do_not_alias_after_sixteen_pods) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = &w.stations[0];
    int dock_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (!st->modules[m].scaffold &&
            st->modules[m].type == MODULE_DOCK) {
            dock_idx = m;
            break;
        }
    }
    ASSERT(dock_idx >= 0);

    const station_module_t *dock = &st->modules[dock_idx];
    vec2 module_pos = module_world_pos_ring(st, dock->ring, dock->slot);
    vec2 outward = v2_norm(v2_sub(module_pos, st->pos));
    vec2 mouth = v2_add(module_pos, v2_scale(
        outward, STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    int pod_zero = spawn_cargo_pod(&w, mouth, v2(0.0f, 0.0f),
                                   COMMODITY_FERRITE_INGOT, 1,
                                   CARGO_POD_CARGO);
    ASSERT_EQ_INT(pod_zero, 0);
    w.cargo_pods[16] = w.cargo_pods[pod_zero];
    w.cargo_pods[16].active = true;
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_zero, 0, dock_idx));
    ASSERT(world_cargo_pod_set_module_tractor(&w, 16, 0, dock_idx));

    vec2 anchor_zero = v2(0.0f, 0.0f);
    vec2 anchor_sixteen = v2(0.0f, 0.0f);
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[pod_zero], 0, dock_idx, &anchor_zero));
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[16], 0, dock_idx, &anchor_sixteen));
    ASSERT(v2_dist_sq(anchor_zero, anchor_sixteen) > 1.0f);

    vec2 emitter_zero = v2(0.0f, 0.0f);
    vec2 emitter_sixteen = v2(0.0f, 0.0f);
    ASSERT(station_module_tractor_emitter(
        &w, 0, dock_idx, w.cargo_pods[pod_zero].pos, &emitter_zero));
    ASSERT(station_module_tractor_emitter(
        &w, 0, dock_idx, w.cargo_pods[16].pos, &emitter_sixteen));
    ASSERT_EQ_FLOAT(emitter_zero.x, emitter_sixteen.x, 0.001f);
    ASSERT_EQ_FLOAT(emitter_zero.y, emitter_sixteen.y, 0.001f);
    ASSERT_EQ_FLOAT(v2_len(v2_sub(emitter_zero, module_pos)),
                    STATION_MODULE_COL_RADIUS, 0.001f);
}

TEST(test_interaction_endpoints_follow_live_rotating_module_surface) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = &w.stations[0];
    int dock_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (!st->modules[m].scaffold &&
            st->modules[m].type == MODULE_DOCK) {
            dock_idx = m;
            break;
        }
    }
    ASSERT(dock_idx >= 0);

    station_module_t *dock = &st->modules[dock_idx];
    vec2 module_before = module_world_pos_ring(st, dock->ring, dock->slot);
    w.cargo_pods[0] = (cargo_pod_t){
        .active = true,
        .kind = CARGO_POD_CARGO,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity = 1,
        .pos = v2_add(module_before, v2(240.0f, 95.0f)),
        .radius = 18.0f,
    };
    sim_interaction_t interaction = {
        .type = SIM_INTERACTION_TRACTOR_BEAM,
        .visual = SIM_INTERACTION_VISUAL_CARGO_POD_MODULE_TRACTOR,
        .source = {
            .type = SIM_INTERACTION_ENTITY_STATION_MODULE,
            .index = 0,
            .aux = (int16_t)dock_idx,
        },
        .target = {
            .type = SIM_INTERACTION_ENTITY_CARGO_POD,
            .index = 0,
            .aux = -1,
        },
        /* Deliberately stale coordinates: live entity bindings must win. */
        .source_pos = v2(-999.0f, -999.0f),
        .target_pos = v2(999.0f, 999.0f),
    };

    vec2 source_before = v2(0.0f, 0.0f);
    vec2 target_before = v2(0.0f, 0.0f);
    ASSERT(sim_interaction_resolve_live_endpoints(
        &w, &interaction, &source_before, &target_before));
    ASSERT_EQ_FLOAT(target_before.x, w.cargo_pods[0].pos.x, 0.001f);
    ASSERT_EQ_FLOAT(target_before.y, w.cargo_pods[0].pos.y, 0.001f);
    ASSERT_EQ_FLOAT(v2_len(v2_sub(source_before, module_before)),
                    STATION_MODULE_COL_RADIUS, 0.001f);

    vec2 shared_surface = v2(0.0f, 0.0f);
    ASSERT(station_module_surface_point_toward(
        st, dock_idx, target_before, &shared_surface));
    ASSERT_EQ_FLOAT(source_before.x, shared_surface.x, 0.001f);
    ASSERT_EQ_FLOAT(source_before.y, shared_surface.y, 0.001f);

    ASSERT(dock->ring > 0 && dock->ring <= MAX_ARMS);
    st->arm_rotation[dock->ring - 1] += 0.4f;
    vec2 module_after = module_world_pos_ring(st, dock->ring, dock->slot);
    vec2 source_after = v2(0.0f, 0.0f);
    vec2 target_after = v2(0.0f, 0.0f);
    ASSERT(sim_interaction_resolve_live_endpoints(
        &w, &interaction, &source_after, &target_after));
    ASSERT_EQ_FLOAT(target_after.x, w.cargo_pods[0].pos.x, 0.001f);
    ASSERT_EQ_FLOAT(target_after.y, w.cargo_pods[0].pos.y, 0.001f);
    ASSERT_EQ_FLOAT(v2_len(v2_sub(source_after, module_after)),
                    STATION_MODULE_COL_RADIUS, 0.001f);
    ASSERT(v2_dist_sq(source_before, source_after) > 1.0f);

    w.cargo_pods[0].active = false;
    ASSERT(!sim_interaction_resolve_live_endpoints(
        &w, &interaction, &source_after, &target_after));
}

TEST(test_station_tractor_arrival_requires_relative_velocity_capture) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = &w.stations[0];
    int dock_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (!st->modules[m].scaffold &&
            st->modules[m].type == MODULE_DOCK) {
            dock_idx = m;
            break;
        }
    }
    ASSERT(dock_idx >= 0);
    const station_module_t *dock = &st->modules[dock_idx];
    vec2 module_pos = module_world_pos_ring(st, dock->ring, dock->slot);
    vec2 outward = v2_norm(v2_sub(module_pos, st->pos));
    vec2 mouth = v2_add(module_pos, v2_scale(
        outward, STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    int pod_idx = spawn_cargo_pod(&w, mouth, v2(0.0f, 0.0f),
                                  COMMODITY_FERRITE_INGOT, 1,
                                  CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_idx, 0, dock_idx));

    vec2 anchor = v2(0.0f, 0.0f);
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[pod_idx], 0, dock_idx, &anchor));
    vec2 anchor_vel = station_ring_point_velocity(st, dock->ring, anchor);
    w.cargo_pods[pod_idx].pos = anchor;
    w.cargo_pods[pod_idx].vel = v2_add(anchor_vel, v2(120.0f, 0.0f));
    ASSERT(!cargo_pod_module_tractor_arrived(
        &w, &w.cargo_pods[pod_idx], 0, dock_idx));
    w.cargo_pods[pod_idx].vel = anchor_vel;
    ASSERT(cargo_pod_module_tractor_arrived(
        &w, &w.cargo_pods[pod_idx], 0, dock_idx));
}

TEST(test_cargo_tractor_interaction_evicts_fragment_when_buffer_full) {
    WORLD_DECL;
    world_reset(&w);
    w.interactions.count = SIM_MAX_INTERACTIONS;
    for (int i = 0; i < SIM_MAX_INTERACTIONS; i++) {
        w.interactions.items[i] = (sim_interaction_t){
            .type = SIM_INTERACTION_TRACTOR_BEAM,
            .visual = SIM_INTERACTION_VISUAL_STATION_FRAGMENT_TRACTOR,
        };
    }

    sim_interaction_t cargo = {
        .type = SIM_INTERACTION_TRACTOR_BEAM,
        .visual = SIM_INTERACTION_VISUAL_CARGO_POD_MODULE_TRACTOR,
        .target = {
            .type = SIM_INTERACTION_ENTITY_CARGO_POD,
            .index = 7,
        },
    };
    sim_emit_interaction(&w, cargo);

    ASSERT_EQ_INT(w.interactions.count, SIM_MAX_INTERACTIONS);
    bool found = false;
    for (int i = 0; i < w.interactions.count; i++) {
        if (w.interactions.items[i].visual ==
                SIM_INTERACTION_VISUAL_CARGO_POD_MODULE_TRACTOR &&
            w.interactions.items[i].target.index == 7) {
            found = true;
            break;
        }
    }
    ASSERT(found);
}

TEST(test_station_tractor_uses_rotating_anchor_velocity) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = &w.stations[0];
    int dock_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (!st->modules[m].scaffold &&
            st->modules[m].type == MODULE_DOCK) {
            dock_idx = m;
            break;
        }
    }
    ASSERT(dock_idx >= 0);
    const station_module_t *dock = &st->modules[dock_idx];
    st->arm_omega[dock->ring - 1] = 0.16f;

    vec2 module_pos = module_world_pos_ring(st, dock->ring, dock->slot);
    vec2 outward = v2_norm(v2_sub(module_pos, st->pos));
    vec2 mouth = v2_add(module_pos, v2_scale(
        outward, STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    int pod_idx = spawn_cargo_pod(
        &w, v2_add(mouth, v2_scale(outward, 10.0f)), v2(0.0f, 0.0f),
        COMMODITY_FERRITE_INGOT, 1, CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_idx, 0, dock_idx));
    w.cargo_pods[pod_idx].spin = 6.0f;

    vec2 anchor_vel = station_ring_point_velocity(st, dock->ring, mouth);
    step_station_cargo_pod_tractors(&w, SIM_DT);
    ASSERT(v2_dot(w.cargo_pods[pod_idx].vel, anchor_vel) > 0.0f);
    ASSERT_EQ_FLOAT(w.cargo_pods[pod_idx].spin, 0.0f, 0.000001f);
}

TEST(test_station_dock_tractor_clears_after_pod_moves_out_of_range) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    station_t *st = &w.stations[0];
    int dock_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (st->modules[m].type == MODULE_DOCK &&
            !st->modules[m].scaffold) {
            dock_idx = m;
            break;
        }
    }
    ASSERT(dock_idx >= 0);

    const station_module_t *dock = &st->modules[dock_idx];
    vec2 module_pos = module_world_pos_ring(st, dock->ring, dock->slot);
    vec2 outward = v2_norm(v2_sub(module_pos, st->pos));
    vec2 hold = v2_add(module_pos, v2_scale(outward,
        STATION_MODULE_COL_RADIUS + 26.0f));

    int pod_idx = spawn_cargo_pod(&w, hold, v2_scale(outward, 10000.0f),
                                  COMMODITY_FERRITE_INGOT, 3,
                                  CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_idx, 0, dock_idx));

    world_sim_step(&w, 2.0f);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT(!cargo_pod_has_module_tractor(&w.cargo_pods[pod_idx]));
    ASSERT_EQ_INT(test_count_pod_module_tractor_interactions(
                      &w, pod_idx, 0, dock_idx), 0);
}

TEST(test_station_dock_adopts_finished_output_pod_for_market) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    station_t *st = &w.stations[0];
    for (int a = 0; a < MAX_ARMS; a++) {
        st->arm_speed[a] = 0.0f;
        st->arm_omega[a] = 0.0f;
        st->arm_rotation[a] = 0.0f;
    }

    int dock_idx = -1;
    int furnace_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (st->modules[m].type == MODULE_DOCK &&
            !st->modules[m].scaffold) {
            dock_idx = m;
        }
        if (st->modules[m].type == MODULE_FURNACE &&
            !st->modules[m].scaffold) {
            furnace_idx = m;
        }
    }
    ASSERT(dock_idx >= 0);
    ASSERT(furnace_idx >= 0);

    vec2 furnace_pos = module_world_pos_ring(
        st, st->modules[furnace_idx].ring, st->modules[furnace_idx].slot);
    vec2 furnace_out = v2_norm(v2_sub(furnace_pos, st->pos));
    if (v2_len_sq(furnace_out) < 0.5f)
        furnace_out = v2_from_angle(module_angle_ring(
            st, st->modules[furnace_idx].ring, st->modules[furnace_idx].slot));
    vec2 output_pos = v2_add(furnace_pos, v2_scale(
        furnace_out, STATION_MODULE_COL_RADIUS + 18.0f + 20.0f));
    int pod_idx = test_spawn_exact_pod(
        &w, output_pos, COMMODITY_FERRITE_INGOT, 6);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_idx, 0, furnace_idx));

    for (int i = 0; i < 240; i++)
        world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                            0, dock_idx));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->session_ready = true;
    memset(sp->session_token, 0xE8, sizeof(sp->session_token));
    sp->docked = true;
    sp->current_station = 0;
    sp->ship->pos = st->pos;
    ledger_earn(st, sp->session_token, 100000.0f);
    float before = ledger_balance(st, sp->session_token);

    sp->input.buy_product = true;
    sp->input.buy_commodity = COMMODITY_FERRITE_INGOT;
    sp->input.buy_grade = MINING_GRADE_COUNT;
    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), 0);
    ASSERT(!cargo_pod_has_module_tractor(&w.cargo_pods[pod_idx]));
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], pod_idx);
    ASSERT_EQ_INT(cargo_pod_custody_station(&w.cargo_pods[pod_idx]), 0);
    ASSERT_EQ_FLOAT(ledger_balance(st, sp->session_token), before, 0.001f);

    test_move_pod_past_station_charge_boundary(&w, 0, pod_idx);
    world_sim_step(&w, SIM_DT);
    ASSERT(ledger_balance(st, sp->session_token) < before);
}

TEST(test_cargo_pod_high_speed_station_impact_destroys_shell) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    const station_t *st = &w.stations[0];
    cargo_unit_t ingot = {0};
    cargo_unit_t shell = {0};
    uint8_t fragment_pub[32] = {0};
    const uint8_t shell_origin[8] = { 'S','M','A','S','H','P','O','D' };
    fragment_pub[31] = 0x6a;
    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_pub, 0, &ingot));
    ASSERT(hash_legacy_migrate_unit(shell_origin, COMMODITY_FRAME, 0,
                                    &shell));

    vec2 relay_pos = module_world_pos_ring(st, 1, 1);
    int pod_idx = spawn_cargo_pod_with_manifest(
        &w, v2_add(relay_pos, v2(-20.0f, 0.0f)),
        v2(420.0f, 0.0f), COMMODITY_FERRITE_INGOT,
        &ingot, 1, CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    cargo_pod_set_shell_frame(&w.cargo_pods[pod_idx], &shell);

    world_sim_step(&w, SIM_DT);

    ASSERT(!w.cargo_pods[pod_idx].active);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT), 0);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FRAME), 0);
}

TEST(test_cargo_pod_bounces_off_station_corridor_span) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    station_t *st = &w.stations[0];
    for (int a = 0; a < MAX_ARMS; a++) {
        st->arm_speed[a] = 0.0f;
        st->arm_omega[a] = 0.0f;
        st->arm_rotation[a] = 0.0f;
    }

    vec2 relay = module_world_pos_ring(st, 1, 1);
    vec2 midpoint = v2_scale(v2_add(st->pos, relay), 0.5f);
    vec2 axis = v2_norm(v2_sub(relay, st->pos));
    vec2 normal = v2(-axis.y, axis.x);
    int pod_idx = test_spawn_exact_pod(&w, st->pos,
                                       COMMODITY_LASER_MODULE, 1);
    ASSERT(pod_idx >= 0);
    /* Isolate corridor response from the station's automatic cargo tractor,
     * which would align a manifested pod before collision resolution. The
     * assertion compares against the pre-step hex support radius. */
    w.cargo_pods[pod_idx].manifest_count = 0;
    w.cargo_pods[pod_idx].spin = 0.0f;
    cargo_pod_t *pod = &w.cargo_pods[pod_idx];
    float edge = STATION_CORRIDOR_HW + cargo_pod_support_radius(pod, normal);
    pod->pos = v2_add(midpoint, v2_scale(normal, edge - 4.0f));
    pod->vel = v2_scale(normal, -110.0f);

    world_sim_step(&w, SIM_DT);

    ASSERT(pod->active);
    ASSERT(v2_dot(v2_sub(pod->pos, midpoint), normal) >= edge - 0.001f);
    ASSERT(v2_dot(pod->vel, normal) > 0.0f);
}

TEST(test_cargo_pod_bounces_off_outer_ring_module_at_collision_envelope) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    station_t *st = &w.stations[0];
    for (int a = 0; a < MAX_ARMS; a++) {
        st->arm_speed[a] = 0.0f;
        st->arm_omega[a] = 0.0f;
        st->arm_rotation[a] = 0.0f;
    }
    st->module_count = 1;
    st->modules[0].type = MODULE_SIGNAL_RELAY;
    st->modules[0].ring = STATION_NUM_RINGS;
    st->modules[0].slot = 0;
    st->modules[0].scaffold = false;

    vec2 module_pos = module_world_pos_ring(
        st, STATION_NUM_RINGS, st->modules[0].slot);
    vec2 radial = v2_norm(v2_sub(module_pos, st->pos));
    int pod_idx = test_spawn_exact_pod(&w, module_pos,
                                       COMMODITY_LASER_MODULE, 1);
    ASSERT(pod_idx >= 0);
    float hull_r = cargo_pod_support_radius(&w.cargo_pods[pod_idx], radial);
    float contact = STATION_MODULE_COL_RADIUS + hull_r;
    w.cargo_pods[pod_idx].pos = v2_add(
        module_pos, v2_scale(radial, contact - 4.0f));
    w.cargo_pods[pod_idx].vel = v2_scale(radial, -110.0f);

    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT(v2_dist_sq(w.cargo_pods[pod_idx].pos, module_pos) >=
           contact * contact);
    ASSERT(v2_dot(w.cargo_pods[pod_idx].vel, radial) > 0.0f);
}

TEST(test_cargo_pod_collision_inherits_rotating_module_velocity) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    station_t *st = &w.stations[0];
    int module_idx = -1;
    for (int m = 0; m < st->module_count; m++) {
        if (!st->modules[m].scaffold &&
            st->modules[m].type != MODULE_DOCK &&
            st->modules[m].ring >= 1) {
            module_idx = m;
            break;
        }
    }
    ASSERT(module_idx >= 0);
    const station_module_t *module = &st->modules[module_idx];
    for (int a = 0; a < MAX_ARMS; a++) {
        st->arm_speed[a] = 0.0f;
        st->arm_omega[a] = 0.0f;
    }
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++)
        st->modules[m].active_pulse = 0.0f;
    st->arm_omega[module->ring - 1] = 0.16f;

    vec2 module_pos = module_world_pos_ring(st, module->ring, module->slot);
    vec2 radial = v2_norm(v2_sub(module_pos, st->pos));
    vec2 tangent = v2(-radial.y, radial.x);
    float separation = STATION_MODULE_COL_RADIUS + 18.0f - 2.0f;
    int pod_idx = spawn_cargo_pod(
        &w, v2_add(module_pos, v2_scale(tangent, separation)),
        v2(0.0f, 0.0f), COMMODITY_CUPRITE_ORE, 1, CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT(v2_dot(w.cargo_pods[pod_idx].vel, tangent) > 1.0f);
}

TEST(test_cargo_pod_bounces_off_asteroid) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    asteroid_t *a = &w.asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->radius = 26.0f;
    a->hp = 100.0f;
    a->max_hp = 100.0f;
    a->pos = v2_add(w.stations[0].pos, v2(1800.0f, 0.0f));
    a->vel = v2(0.0f, 0.0f);

    vec2 normal = v2(-1.0f, 0.0f);
    int pod_idx = test_spawn_exact_pod(&w, a->pos,
                                       COMMODITY_TRACTOR_MODULE, 1);
    ASSERT(pod_idx >= 0);
    float hull_r = cargo_pod_support_radius(&w.cargo_pods[pod_idx], normal);
    w.cargo_pods[pod_idx].pos = v2_add(
        a->pos, v2_scale(normal, a->radius + hull_r - 4.0f));
    w.cargo_pods[pod_idx].vel = v2(120.0f, 0.0f);

    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT(v2_dot(w.cargo_pods[pod_idx].vel, normal) > 0.0f);
    ASSERT(v2_dist_sq(w.cargo_pods[pod_idx].pos, a->pos) >=
           (a->radius + hull_r) * (a->radius + hull_r));
}

TEST(test_towed_cargo_pod_bulk_sell_no_longer_uses_dock_custody) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x58, sizeof(sp->session_token));
    sp->docked = true;
    sp->current_station = 0;
    w.stations[0].base_price[COMMODITY_FERRITE_ORE] = 10.0f;
    float before = w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE];
    int pod_a = spawn_cargo_pod(&w, sp->ship->pos, v2(0.0f, 0.0f),
                                COMMODITY_FERRITE_ORE, 7, CARGO_POD_CARGO);
    int pod_b = spawn_cargo_pod(&w, sp->ship->pos, v2(0.0f, 0.0f),
                                COMMODITY_FERRITE_ORE, 5, CARGO_POD_CARGO);
    ASSERT(pod_a >= 0);
    ASSERT(pod_b >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_a, 0));
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_b, 0));

    sp->input.service_sell = true;
    sp->input.service_sell_only = COMMODITY_COUNT;
    sp->input.service_sell_grade = MINING_GRADE_COUNT;
    sp->input.service_sell_one = false;

    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_a].active);
    ASSERT(w.cargo_pods[pod_b].active);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_a]), 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_b]), 0);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 2);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], pod_a);
    ASSERT_EQ_INT(sp->ship->towed_pods[1], pod_b);
    ASSERT_EQ_FLOAT(w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE],
                    before, 0.01f);
    ASSERT_EQ_FLOAT(sp->ship->stat_credits_earned, 0.0f, 0.01f);
}

TEST(test_towed_cargo_pod_row_sell_no_longer_uses_dock_custody) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x56, sizeof(sp->session_token));
    sp->docked = true;
    sp->current_station = 0;
    w.stations[0].base_price[COMMODITY_FERRITE_ORE] = 10.0f;
    float before = w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE];
    int pod_idx = spawn_cargo_pod(&w, sp->ship->pos, v2(0.0f, 0.0f),
                                  COMMODITY_FERRITE_ORE, 7, CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));
    sp->input.service_sell = true;
    sp->input.service_sell_only = COMMODITY_FERRITE_ORE;
    sp->input.service_sell_grade = MINING_GRADE_COMMON;
    sp->input.service_sell_one = true;

    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), 0);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_FLOAT(w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE],
                    before, 0.01f);
    ASSERT_EQ_FLOAT(sp->ship->stat_credits_earned, 0.0f, 0.01f);
}

TEST(test_manifest_cargo_pod_sale_preserves_exact_units) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x57, sizeof(sp->session_token));
    station_t *st = &w.stations[1];
    ASSERT(station_manifest_bootstrap(st));
    manifest_clear(&st->manifest);
    ASSERT(test_set_station_finished_units(st, COMMODITY_FRAME, 0));
    st->base_price[COMMODITY_FRAME] = 20.0f;
    int hopper_idx = station_find_hopper_for(st, COMMODITY_FRAME);
    ASSERT(hopper_idx >= 0);
    vec2 hopper_pos = module_world_pos_ring(
        st, st->modules[hopper_idx].ring, st->modules[hopper_idx].slot);

    cargo_unit_t units[2] = {{0}};
    const uint8_t origin[8] = { 'P','O','D','T','E','S','T','1' };
    ASSERT(hash_legacy_migrate_unit(origin, COMMODITY_FRAME, 0, &units[0]));
    ASSERT(hash_legacy_migrate_unit(origin, COMMODITY_FRAME, 1, &units[1]));
    units[0].origin_station = 1;
    units[1].origin_station = 1;

    int pod_idx = spawn_cargo_pod_with_manifest(&w, hopper_pos,
                                                v2(0.0f, 0.0f),
                                                COMMODITY_FRAME, units, 2,
                                                CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));

    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                            1, hopper_idx));
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(station_finished_count(st, COMMODITY_FRAME), 0);
    ASSERT_EQ_INT(w.cargo_pods[pod_idx].manifest_count, 2);
    ASSERT(memcmp(w.cargo_pods[pod_idx].manifest_units[0].pub,
                  units[0].pub, 32) == 0);
    ASSERT(memcmp(w.cargo_pods[pod_idx].manifest_units[1].pub,
                  units[1].pub, 32) == 0);
    ASSERT(sp->ship->stat_credits_earned >= 40.0f);
}

TEST(test_towed_cargo_pod_row_sell_requires_physical_intake_when_hopper_full) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x57, sizeof(sp->session_token));
    sp->docked = true;
    sp->current_station = 0;
    w.stations[0].base_price[COMMODITY_FERRITE_ORE] = 10.0f;
    w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE] =
        REFINERY_HOPPER_CAPACITY;
    int pod_idx = spawn_cargo_pod(&w, sp->ship->pos, v2(0.0f, 0.0f),
                                  COMMODITY_FERRITE_ORE, 7, CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));
    sp->input.service_sell = true;
    sp->input.service_sell_only = COMMODITY_FERRITE_ORE;
    sp->input.service_sell_grade = MINING_GRADE_COMMON;
    sp->input.service_sell_one = true;

    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT_EQ_INT(w.cargo_pods[pod_idx].quantity, 7);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), 0);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_FLOAT(w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE],
                    REFINERY_HOPPER_CAPACITY, 0.01f);
    ASSERT_EQ_FLOAT(sp->ship->stat_credits_earned, 0.0f, 0.01f);
}

TEST(test_towed_cargo_pod_intake_handoff_moves_whole_pod_to_hopper) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x58, sizeof(sp->session_token));
    station_t *kepler = &w.stations[1];
    int hopper_idx = station_find_hopper_for(kepler, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper_idx >= 0);
    vec2 hopper_pos = module_world_pos_ring(
        kepler, kepler->modules[hopper_idx].ring,
        kepler->modules[hopper_idx].slot);
    float before = ledger_balance(kepler, sp->session_token);

    int pod_idx = test_spawn_exact_pod(&w, hopper_pos,
                                       COMMODITY_FERRITE_INGOT, 7);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));
    world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT_EQ_INT(w.cargo_pods[pod_idx].quantity, 7);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                            1, hopper_idx));
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT(ledger_balance(kepler, sp->session_token) > before);
    ASSERT(sp->ship->stat_credits_earned > 0.0f);

    /* A retained station pod stays active while its hopper consumes it. The
     * same object remains visible to the world simulation for many ticks, so
     * custody—not destruction—is the at-most-once payout boundary. */
    float balance_after = ledger_balance(kepler, sp->session_token);
    float earned_after = sp->ship->stat_credits_earned;
    for (int retry = 0; retry < 1000; retry++) {
        sp->input.service_sell = true;
        sp->input.service_sell_only = COMMODITY_FERRITE_INGOT;
        world_sim_step(&w, SIM_DT);
    }
    ASSERT_EQ_FLOAT(ledger_balance(kepler, sp->session_token),
                    balance_after, 0.001f);
    ASSERT_EQ_FLOAT(sp->ship->stat_credits_earned,
                    earned_after, 0.001f);
}

/* A busy intake still has room for another physical pod. Range gates and
 * load balancing remain separate from the score used to choose a receiver. */
TEST(test_occupied_hopper_accepts_towed_and_loose_cargo_within_range) {
    WORLD_DECL;
    world_reset(&w);
    test_world_clear_npcs(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    memset(w.contracts, 0, sizeof(w.contracts));
    station_t *st = &w.stations[1];
    int hopper = station_find_hopper_for(st, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper >= 0);
    station_module_t receiver = st->modules[hopper];
    st->modules[0] = receiver;
    st->module_count = 1;
    vec2 center = module_world_pos_ring(st, receiver.ring, receiver.slot);
    vec2 outward = v2_norm(v2_sub(center, st->pos));
    vec2 mouth = v2_add(center, v2_scale(outward,
        STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x59, sizeof(sp->session_token));

    int held = test_spawn_exact_pod(&w, mouth, COMMODITY_FERRITE_INGOT, 2);
    int incoming = test_spawn_exact_pod(&w,
        v2_add(mouth, v2_scale(outward, 100.0f)), COMMODITY_FERRITE_INGOT, 3);
    ASSERT(held >= 0 && incoming >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(&w, held, 1, 0));
    ASSERT(world_cargo_pod_set_player_tractor(&w, incoming, 0));
    step_station_cargo_pod_tractors(&w, 0.0f);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[incoming], 1, 0));
    ASSERT_EQ_INT(cargo_pod_custody_station(&w.cargo_pods[incoming]), 1);
    ASSERT_EQ_INT(w.cargo_pods[incoming].quantity, 3);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT(sp->ship->stat_credits_earned > 0.0f);
    float earned = sp->ship->stat_credits_earned;

    int loose = test_spawn_exact_pod(&w,
        v2_add(mouth, v2_scale(outward, 80.0f)), COMMODITY_FERRITE_INGOT, 5);
    int distant = test_spawn_exact_pod(&w,
        v2_add(mouth, v2_scale(outward, HOPPER_PULL_RANGE + 1.0f)),
        COMMODITY_FERRITE_INGOT, 4);
    ASSERT(loose >= 0 && distant >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, distant, 0));
    step_station_cargo_pod_tractors(&w, 0.0f);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[loose], 1, 0));
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[held], 1, 0));
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[distant]), 0);
    ASSERT_EQ_FLOAT(sp->ship->stat_credits_earned, earned, 0.001f);
}

TEST(test_occupied_hopper_selection_prefers_less_loaded_then_nearer) {
    WORLD_DECL;
    world_reset(&w);
    test_world_clear_npcs(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = &w.stations[1];
    int hopper = station_find_hopper_for(st, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper >= 0);
    station_module_t receiver = st->modules[hopper];
    st->modules[0] = receiver;
    st->modules[1] = receiver;
    st->modules[1].slot = 1;
    st->module_count = 2;
    vec2 mouths[2];
    for (int m = 0; m < 2; m++) {
        vec2 center = module_world_pos_ring(st, st->modules[m].ring, st->modules[m].slot);
        mouths[m] = v2_add(center, v2_scale(v2_norm(v2_sub(center, st->pos)),
            STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    }
    vec2 incoming_pos = v2_add(v2_scale(v2_add(mouths[0], mouths[1]), 0.5f),
        v2_scale(v2_norm(v2_sub(mouths[0], mouths[1])), 30.0f));
    int held = test_spawn_exact_pod(&w, mouths[0], COMMODITY_FERRITE_INGOT, 2);
    int first = test_spawn_exact_pod(&w, incoming_pos, COMMODITY_FERRITE_INGOT, 3);
    ASSERT(held >= 0 && first >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(&w, held, 1, 0));
    step_station_cargo_pod_tractors(&w, 0.0f);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[first], 1, 1));

    int next = test_spawn_exact_pod(&w, incoming_pos, COMMODITY_FERRITE_INGOT, 4);
    ASSERT(next >= 0);
    step_station_cargo_pod_tractors(&w, 0.0f);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[next], 1, 0));
}

TEST(test_towed_cargo_pod_intake_full_ledger_is_inert) {
    WORLD_DECL;
    world_reset(&w);
    test_world_clear_npcs(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    memset(w.cargo_pods, 0,
           sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->id = 0;
    actor_principal_t player_principal =
        actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        sp, 0xB2, &player_principal));
    sp->docked = false;
    sp->current_station = -1;
    sp->nearby_station = -1;
    sp->in_dock_range = false;

    station_t *kepler = &w.stations[1];
    kepler->base_price[COMMODITY_FERRITE_INGOT] =
        10.0f;
    int hopper_idx = station_find_hopper_for(
        kepler, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper_idx >= 0);
    vec2 hopper_pos = module_world_pos_ring(
        kepler, kepler->modules[hopper_idx].ring,
        kepler->modules[hopper_idx].slot);
    vec2 hopper_out = v2_norm(
        v2_sub(hopper_pos, kepler->pos));
    sp->ship->pos = v2_add(
        hopper_pos, v2_scale(hopper_out, 100.0f));
    sp->ship->vel = v2(0.0f, 0.0f);

    int pod_idx = test_spawn_exact_pod(
        &w, hopper_pos,
        COMMODITY_FERRITE_INGOT, 7);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(
        &w, pod_idx, 0));

    memset(kepler->ledger, 0,
           sizeof(kepler->ledger));
    kepler->ledger_count = STATION_LEDGER_MAX;
    for (int i = 0; i < STATION_LEDGER_MAX; i++) {
        kepler->ledger[i].player_pubkey[0] = 0xE2;
        kepler->ledger[i].player_pubkey[31] =
            (uint8_t)(i + 1);
        kepler->ledger[i].balance =
            5.0f + (float)i;
        kepler->ledger[i].lifetime_supply =
            10.0f + (float)i;
    }

    station_ledger_entry_t
        ledger_before[STATION_LEDGER_MAX];
    memcpy(ledger_before, kepler->ledger,
           sizeof(ledger_before));
    int ledger_count_before = kepler->ledger_count;
    cargo_unit_t units_before[CARGO_POD_MANIFEST_CAP];
    memcpy(units_before,
           w.cargo_pods[pod_idx].manifest_units,
           sizeof(units_before));
    uint16_t quantity_before =
        w.cargo_pods[pod_idx].quantity;
    uint16_t manifest_count_before =
        w.cargo_pods[pod_idx].manifest_count;
    float inventory_before =
        kepler->_inventory_cache[
            COMMODITY_FERRITE_INGOT];
    float credits_before =
        sp->ship->stat_credits_earned;
    int sell_events_before = 0;
    for (int i = 0; i < w.events.count; i++) {
        if (w.events.events[i].type ==
                SIM_EVENT_SELL &&
            w.events.events[i].player_id == sp->id) {
            sell_events_before++;
        }
    }

    step_station_cargo_pod_tractors(
        &w, 0.0f);

    ASSERT_EQ_INT(kepler->ledger_count,
                  ledger_count_before);
    ASSERT(memcmp(kepler->ledger, ledger_before,
                  sizeof(ledger_before)) == 0);
    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT_EQ_INT(w.cargo_pods[pod_idx].quantity,
                  quantity_before);
    ASSERT_EQ_INT(
        w.cargo_pods[pod_idx].manifest_count,
        manifest_count_before);
    ASSERT(memcmp(
               w.cargo_pods[pod_idx].manifest_units,
               units_before,
               sizeof(units_before)) == 0);
    ASSERT_EQ_INT(cargo_pod_custody_station(
                      &w.cargo_pods[pod_idx]),
                  -1);
    ASSERT_EQ_INT(cargo_pod_player_tractor(
                      &w.cargo_pods[pod_idx]),
                  0);
    ASSERT(!cargo_pod_has_module_tractor(
        &w.cargo_pods[pod_idx]));
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_FLOAT(
        kepler->_inventory_cache[
            COMMODITY_FERRITE_INGOT],
        inventory_before, 0.001f);
    ASSERT_EQ_FLOAT(
        sp->ship->stat_credits_earned,
        credits_before, 0.001f);
    int sell_events_after = 0;
    for (int i = 0; i < w.events.count; i++) {
        if (w.events.events[i].type ==
                SIM_EVENT_SELL &&
            w.events.events[i].player_id == sp->id) {
            sell_events_after++;
        }
    }
    ASSERT_EQ_INT(sell_events_after,
                  sell_events_before);
}

TEST(test_docking_works_while_towing_cargo_pod) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    sp->session_ready = true;
    sp->docked = false;
    sp->current_station = -1;

    vec2 berth = {0};
    ASSERT(test_first_dock_berth_pos(&w.stations[0], &berth));
    sp->ship->pos = berth;
    sp->ship->vel = v2(0.0f, 0.0f);

    int pod_idx = spawn_cargo_pod(&w, v2_add(berth, v2(-72.0f, 0.0f)),
                                  v2(0.0f, 0.0f), COMMODITY_CRYSTAL_ORE,
                                  3, CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));

    sp->input.interact = true;
    world_sim_step(&w, SIM_DT);

    ASSERT(sp->docked);
    ASSERT_EQ_INT(sp->current_station, 0);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], pod_idx);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), 0);
}

TEST(test_tow_tap_survives_late_down_and_up_in_one_tick) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.asteroids, 0, sizeof(w.asteroids));
    vec2 pos = v2(4100, -3500);
    server_player_t *sp = test_prepare_undocked_tractor_player(&w, pos);
    sp->input.tractor_hold = false;
    w.asteroids[0] = (asteroid_t){
        .active = true, .fracture_child = true, .tier = ASTEROID_TIER_S,
        .pos = v2_add(pos, v2(0, 80)), .radius = 10, .ore = 1, .hp = 1,
    };
    input_intent_t down = {.tractor_hold = true}, up = {0};
    server_player_queue_ticked_movement_input(sp, &down, 1, w.tick + 1);
    server_player_queue_ticked_movement_input(sp, &up, 2, w.tick + 1);
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(asteroid_tractor_player(&w.asteroids[0]), 0);
    ASSERT_EQ_INT(sp->last_input_seq, 1);
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(sp->last_input_seq, 2);
    ASSERT(!sp->input.tractor_hold);
    ASSERT_EQ_INT(asteroid_tractor_player(&w.asteroids[0]), 0);
}

TEST(test_tow_overlap_limits_rock_speed_in_prediction_and_authority) {
    for (int predicted = 0; predicted <= 1; ++predicted) {
        WORLD_DECL;
        world_reset(&w);
        memset(w.asteroids, 0, sizeof(w.asteroids));
        vec2 pos = v2(4100, -3500);
        server_player_t *sp = test_prepare_undocked_tractor_player(&w, pos);
        sp->ship->vel = v2(1200, 0);
        w.asteroids[0] = (asteroid_t){
            .active = true, .fracture_child = true, .tier = ASTEROID_TIER_S,
            .pos = v2_add(pos, v2(15, 0)), .radius = 10, .ore = 1, .hp = 1,
        };
        ASSERT(world_asteroid_set_player_tractor(&w, 0, 0));
        if (predicted) world_sim_step_player_only(&w, 0, SIM_DT);
        else world_sim_step(&w, SIM_DT);
        ASSERT_EQ_FLOAT(w.asteroids[0].vel.x, ASTEROID_MAX_SPEED, 0.1f);
    }
}

TEST(test_tow_overstretch_snaps_before_force_or_release) {
    for (int release = 0; release <= 1; ++release) {
        WORLD_DECL;
        world_reset(&w);
        memset(w.asteroids, 0, sizeof(w.asteroids));
        memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
        vec2 pos = v2(4100, -3500);
        server_player_t *sp = test_prepare_undocked_tractor_player(&w, pos);
        sp->input.release_tow = release;
        w.asteroids[0] = (asteroid_t){
            .active = true, .fracture_child = true, .tier = ASTEROID_TIER_S,
            .pos = v2_add(pos, v2(-410, 0)), .radius = 10, .ore = 1, .hp = 1,
        };
        int pod = spawn_cargo_pod(&w, v2_add(pos, v2(410, 0)), v2(0, 0),
                                  COMMODITY_CRYSTAL_ORE, 3, CARGO_POD_CARGO);
        ASSERT(pod >= 0);
        ASSERT(world_cargo_pod_set_player_tractor(&w, pod, 0));
        ASSERT(world_asteroid_set_player_tractor(&w, 0, 0));
        world_sim_step(&w, SIM_DT);
        ASSERT(!asteroid_has_tractor(&w.asteroids[0]));
        ASSERT(!asteroid_is_ballistic(&w.asteroids[0]));
        ASSERT(!cargo_pod_has_player_tractor(&w.cargo_pods[pod]));
        ASSERT(v2_len(w.cargo_pods[pod].vel) < 1);
        ASSERT(v2_len(w.asteroids[0].vel) < 1);
    }
}

TEST(test_space_release_slingshots_cargo_pod_like_fragment) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    vec2 pos = v2_add(w.stations[0].pos, v2(1100.0f, 0.0f));
    server_player_t *sp = test_prepare_undocked_tractor_player(&w, pos);
    ASSERT(sp != NULL);
    sp->ship->angle = 0.0f;
    sp->ship->vel = v2(300.0f, 0.0f);
    /* The one-shot release lane may beat the continuous key-up packet. A
     * stale hold must not reacquire the pod in the release tick or from a
     * future-scheduled movement packet. */
    sp->input.tractor_hold = true;
    sp->input.release_tow = true;
    sp->movement_queue_count = 1;
    sp->movement_queue[0] = (movement_input_cmd_t){
        .apply_tick = w.tick + 2u,
        .input_seq = 1,
        .intent = { .tractor_hold = true },
    };

    int pod_idx = spawn_cargo_pod(&w, v2_add(pos, v2(-100.0f, 0.0f)),
                                  v2(0.0f, 0.0f), COMMODITY_CRYSTAL_ORE,
                                  3, CARGO_POD_CARGO);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));

    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), -1);
    ASSERT(!sp->ship->tractor_active);
    ASSERT(!sp->input.tractor_hold);
    ASSERT_EQ_INT(sp->movement_queue_count, 1);
    ASSERT(!sp->movement_queue[0].intent.tractor_hold);
    ASSERT(w.cargo_pods[pod_idx].vel.x > sp->ship->vel.x + 30.0f);
    ASSERT_EQ_FLOAT(w.cargo_pods[pod_idx].vel.y, sp->ship->vel.y, 0.1f);

    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(sp->movement_queue_count, 0);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), -1);
    ASSERT(!sp->ship->tractor_active);
    ASSERT(!sp->input.tractor_hold);
}

TEST(test_towed_fragment_loads_raw_contract_at_dock) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(w.contracts, 0, sizeof(w.contracts));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    actor_principal_t claimant = actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        sp, 0x59, &claimant));
    sp->docked = true;
    sp->current_station = 0;

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 0,
        .commodity = COMMODITY_FERRITE_ORE,
        .quantity_needed = 10.0f,
        .base_price = 8.0f,
        .claimed_by = -1,
    };

    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { frag = i; break; }
    }
    ASSERT(frag >= 0);
    asteroid_t *a = &w.asteroids[frag];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->ore = 7.0f;
    a->max_ore = 7.0f;
    a->radius = 8.0f;
    a->fracture_child = true;
    a->grade = (uint8_t)MINING_GRADE_COMMON;

    ASSERT(world_asteroid_set_player_tractor(&w, frag, 0));
    float before = w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE];
    sp->input.service_sell = true;
    sp->input.service_sell_only = COMMODITY_FERRITE_ORE;

    world_sim_step(&w, SIM_DT);

    ASSERT(!w.asteroids[frag].active);
    ASSERT_EQ_INT(sp->ship->towed_count, 0);
    ASSERT_EQ_FLOAT(w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE],
                    before + 7.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.contracts[0].quantity_needed, 3.0f, 0.001f);
    ASSERT(sp->ship->stat_credits_earned > 0.0f);
}

TEST(test_claimed_raw_contract_rejects_other_player_fragment_delivery) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++)
        w.npc_ships[i].active = false;
    memset(w.contracts, 0, sizeof(w.contracts));

    server_player_t *owner = &w.players[0];
    player_init_ship(owner, &w);
    owner->id = 0;
    actor_principal_t owner_principal =
        actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        owner, 0x61, &owner_principal));

    server_player_t *other = &w.players[1];
    player_init_ship(other, &w);
    other->id = 1;
    actor_principal_t other_principal =
        actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        other, 0x81, &other_principal));
    other->docked = true;
    other->current_station = 0;

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 0,
        .commodity = COMMODITY_FERRITE_ORE,
        .quantity_needed = 10.0f,
        .base_price = 8.0f,
        .claimed_by = -1,
    };
    ASSERT(contract_ownership_try_claim_player(
        &w.contracts[0], &w, owner->id));
    actor_principal_t durable_owner =
        w.contracts[0].claimed_by_principal;

    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) {
            frag = i;
            break;
        }
    }
    ASSERT(frag >= 0);
    asteroid_t *asteroid = &w.asteroids[frag];
    memset(asteroid, 0, sizeof(*asteroid));
    asteroid->active = true;
    asteroid->tier = ASTEROID_TIER_S;
    asteroid->commodity = COMMODITY_FERRITE_ORE;
    asteroid->ore = 7.0f;
    asteroid->max_ore = 7.0f;
    asteroid->radius = 8.0f;
    asteroid->fracture_child = true;
    ASSERT(world_asteroid_set_player_tractor(
        &w, frag, other->id));

    float inventory_before =
        w.stations[0]._inventory_cache[
            COMMODITY_FERRITE_ORE];
    float credits_before =
        other->ship->stat_credits_earned;
    other->input.service_sell = true;
    other->input.service_sell_only =
        COMMODITY_FERRITE_ORE;

    world_sim_step(&w, SIM_DT);

    ASSERT(w.asteroids[frag].active);
    ASSERT_EQ_INT(other->ship->towed_count, 1);
    ASSERT_EQ_FLOAT(
        w.stations[0]._inventory_cache[
            COMMODITY_FERRITE_ORE],
        inventory_before, 0.001f);
    ASSERT_EQ_FLOAT(
        other->ship->stat_credits_earned,
        credits_before, 0.001f);
    ASSERT_EQ_FLOAT(
        w.contracts[0].quantity_needed,
        10.0f, 0.001f);
    ASSERT(actor_principal_equal(
        &w.contracts[0].claimed_by_principal,
        &durable_owner));
    ASSERT_EQ_INT(w.contracts[0].claimed_by, 0);
    ASSERT_EQ_INT(
        w.contracts[0].
            claimed_by_quarantine_record_id,
        0);
}

TEST(test_claimed_manifest_contract_rejects_other_player_before_receipt_append) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++)
        w.npc_ships[i].active = false;
    memset(w.contracts, 0, sizeof(w.contracts));

    server_player_t *owner = &w.players[0];
    player_init_ship(owner, &w);
    owner->id = 0;
    actor_principal_t owner_principal =
        actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        owner, 0x33, &owner_principal));

    server_player_t *other = &w.players[1];
    player_init_ship(other, &w);
    other->id = 1;
    actor_principal_t other_principal =
        actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        other, 0x73, &other_principal));
    other->docked = true;
    other->current_station = 0;
    ASSERT(ship_manifest_bootstrap(other->ship));
    manifest_clear(&other->ship->manifest);
    ship_receipts_t *receipts =
        ship_get_receipts(other->ship);
    ASSERT(receipts != NULL);
    ship_receipts_clear(receipts);

    uint8_t fragment_pub[32] = {0};
    fragment_pub[31] = 0x93;
    cargo_unit_t unit = {0};
    ASSERT(hash_ingot(
        COMMODITY_FERRITE_INGOT,
        MINING_GRADE_COMMON,
        fragment_pub, 0, &unit));
    cargo_receipt_chain_t chain = {0};
    ASSERT(test_issue_world_station_receipt(
        &w, 0, &unit, 0, 930,
        other->pubkey, &chain));
    ASSERT(ship_manifest_push_with_chain(
        other->ship, &unit, &chain));

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 0,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 1.0f,
        .base_price = 80.0f,
        .target_index = -1,
        .claimed_by = -1,
    };
    ASSERT(contract_ownership_try_claim_player(
        &w.contracts[0], &w, owner->id));
    actor_principal_t durable_owner =
        w.contracts[0].claimed_by_principal;
    uint64_t chain_count_before =
        w.stations[0].chain_event_count;
    float credits_before =
        other->ship->stat_credits_earned;

    other->input.service_sell = true;
    other->input.service_sell_only =
        COMMODITY_FERRITE_INGOT;
    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(other->ship->manifest.count, 1);
    ASSERT_EQ_INT(
        w.stations[0].chain_event_count,
        chain_count_before);
    ASSERT_EQ_FLOAT(
        other->ship->stat_credits_earned,
        credits_before, 0.001f);
    ASSERT_EQ_FLOAT(
        w.contracts[0].quantity_needed,
        1.0f, 0.001f);
    ASSERT(actor_principal_equal(
        &w.contracts[0].claimed_by_principal,
        &durable_owner));
    ASSERT_EQ_INT(w.contracts[0].claimed_by, 0);
    ASSERT_EQ_INT(
        w.contracts[0].
            claimed_by_quarantine_record_id,
        0);
}

TEST(test_hauler_tractor_collects_loose_cargo_and_fragment) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.asteroids, 0, sizeof(w.asteroids));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    vec2 pos = v2_add(w.stations[0].pos, v2(1100.0f, 0.0f));
    server_player_t *sp = test_prepare_undocked_tractor_player(&w, pos);
    ASSERT(sp != NULL);
    actor_principal_t owner = actor_principal_none();
    ASSERT(test_make_verified_player_principal(sp, 0x74, &owner));
    sp->ship->hull_class = HULL_CLASS_HAULER;
    sp->ship->hull = ship_max_hull(sp->ship);
    ASSERT(ship_has_module(sp->ship, SHIP_MODULE_TRACTOR));
    ASSERT_EQ_INT(sp->ship->tractor_level, 0);

    int pod_idx = test_spawn_exact_pod(&w, v2_add(pos, v2(-90.0f, 0.0f)),
                                       COMMODITY_FRAME, 1);
    ASSERT(pod_idx >= 0);
    w.asteroids[0] = (asteroid_t){
        .active = true,
        .tier = ASTEROID_TIER_S,
        .commodity = COMMODITY_FERRITE_ORE,
        .pos = {pos.x + 90.0f, pos.y},
        .radius = 8.0f,
        .ore = 4.0f,
        .max_ore = 4.0f,
        .hp = 4.0f,
        .max_hp = 4.0f,
        .fracture_child = true,
    };

    world_sim_step(&w, SIM_DT);
    ASSERT(sp->ship->tractor_active);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], pod_idx);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), 0);
    ASSERT(actor_principal_equal(&w.cargo_pods[pod_idx].tow_owner_principal,
                                 &owner));
    ASSERT_EQ_INT(sp->ship->towed_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_fragments[0], 0);

    /* Ending a hold keeps both bodies latched through the authority loop. */
    sp->input.tractor_hold = false;
    for (int tick = 0; tick < 30; tick++) world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_count, 1);
}

static server_player_t *test_tractor_feedback_world(world_t *w) {
    world_reset(w);
    memset(w->asteroids, 0, sizeof(w->asteroids));
    memset(w->cargo_pods, 0, sizeof(w->cargo_pods));
    memset(w->scaffolds, 0, sizeof(w->scaffolds));
    return test_prepare_undocked_tractor_player(
        w, v2_add(w->stations[0].pos, v2(900.0f, 0.0f)));
}

TEST(test_tractor_feedback_mine_range_and_real_pickup) {
    WORLD_DECL;
    server_player_t *sp = test_tractor_feedback_world(&w);
    asteroid_t *a = &w.asteroids[0];
    *a = (asteroid_t){.active = true, .tier = ASTEROID_TIER_M,
        .commodity = COMMODITY_FERRITE_ORE, .radius = 8.0f,
        .ore = 4.0f, .max_ore = 4.0f, .hp = 4.0f, .max_hp = 4.0f};
    a->pos = v2_add(sp->ship->pos, v2(100.0f, 0.0f));
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_MINE);
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(ship_towed_fragment_count(sp->ship), 0);
    a->tier = ASTEROID_TIER_S;
    a->pos = v2_add(sp->ship->pos, v2(ship_tractor_range(sp->ship) + 1.0f, 0.0f));
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_CLOSER);
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(ship_towed_fragment_count(sp->ship), 0);
    a->pos = v2_add(sp->ship->pos, v2(ship_tractor_range(sp->ship) - 1.0f, 0.0f));
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_READY);
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(ship_towed_fragment_count(sp->ship), 1);
}

TEST(test_tractor_feedback_held_and_usable_priority) {
    WORLD_DECL;
    server_player_t *sp = test_tractor_feedback_world(&w);
    asteroid_t *a = &w.asteroids[0];
    *a = (asteroid_t){.active = true, .tier = ASTEROID_TIER_S,
        .commodity = COMMODITY_FERRITE_ORE};
    a->pos = v2_add(sp->ship->pos, v2(60.0f, 0.0f));
    asteroid_set_npc_tractor(a, 0);
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_HELD);
    w.asteroids[1] = *a;
    asteroid_clear_tractor(&w.asteroids[1]);
    w.asteroids[1].pos = v2_add(sp->ship->pos, v2(100.0f, 0.0f));
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_READY);
}

TEST(test_tractor_feedback_loose_and_held_cargo) {
    WORLD_DECL;
    server_player_t *sp = test_tractor_feedback_world(&w);
    int idx = test_spawn_exact_pod(&w,
        v2_add(sp->ship->pos, v2(100.0f, 0.0f)), COMMODITY_FRAME, 1);
    ASSERT(idx >= 0);
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_READY);
    w.cargo_pods[idx].pos = v2_add(sp->ship->pos,
        v2(ship_tractor_range(sp->ship) + 1.0f, 0.0f));
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_CLOSER);
    cargo_pod_set_player_tractor(&w.cargo_pods[idx], 1);
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_HELD);
}

TEST(test_tractor_feedback_module_output_uses_received_origin_summary) {
    WORLD_DECL;
    server_player_t *sp = test_tractor_feedback_world(&w);
    station_t *st = &w.stations[1];
    int press = -1, shipyard = -1;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) press = i;
        if (st->modules[i].type == MODULE_SHIPYARD) shipyard = i;
    }
    ASSERT(press >= 0 && shipyard >= 0);
    int idx = test_spawn_exact_pod(&w,
        v2_add(sp->ship->pos, v2(100.0f, 0.0f)), COMMODITY_FRAME, 1);
    ASSERT(idx >= 0);
    cargo_pod_t *pod = &w.cargo_pods[idx];
    pod->manifest_units[0].origin_station = 1;
    cargo_pod_set_module_tractor(pod, 1, press);
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_READY);

    /* Decoded cargo snapshots keep the count and public summary, while
     * apply_remote_cargo_pods clears the authoritative manifest rows. */
    memset(pod->manifest_units, 0, sizeof(pod->manifest_units));
    pod->summary_flags = CARGO_POD_SUMMARY_EXACT_MATERIAL;
    pod->summary_origin_station = 2; /* Kepler index + 1 */
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_READY);
    ASSERT_EQ_INT(pod->manifest_units[0].origin_station, 0);
    pod->summary_origin_station = 1; /* Different source */
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_HELD);
    pod->summary_origin_station = 0; /* Mixed or unknown source */
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_HELD);
    pod->summary_origin_station = 2;
    cargo_pod_set_module_tractor(pod, 1, shipyard);
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_HELD);
}

TEST(test_tractor_feedback_cargo_custody_is_separate_from_live_binding) {
    WORLD_DECL;
    server_player_t *sp = test_tractor_feedback_world(&w);
    int idx = test_spawn_exact_pod(&w,
        v2_add(sp->ship->pos, v2(100.0f, 0.0f)), COMMODITY_FRAME, 1);
    ASSERT(idx >= 0);
    cargo_pod_t *pod = &w.cargo_pods[idx];
    pod->tow_owner_principal = actor_principal_unattributed();
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_RESERVED);
    ASSERT(!world_cargo_pod_set_player_tractor(&w, idx, 0));
    pod->tow_owner_principal = actor_principal_none();
    pod->tow_owner_quarantine_record_id = 1;
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_RESERVED);
    ASSERT(!world_cargo_pod_set_player_tractor(&w, idx, 0));
    pod->tow_owner_quarantine_record_id = 0;
    actor_principal_t own;
    ASSERT(test_make_verified_player_principal(sp, 0x74, &own));
    pod->tow_owner_principal = own;
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_READY);
    pod->tow_owner_principal.id[0] ^= 1;
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_RESERVED);
    ASSERT(!world_cargo_pod_set_player_tractor(&w, idx, 0));
}

TEST(test_tractor_feedback_survives_prediction_counter_reset) {
    WORLD_DECL;
    server_player_t *sp = test_tractor_feedback_world(&w);
    asteroid_t *a = &w.asteroids[0];
    *a = (asteroid_t){.active = true, .tier = ASTEROID_TIER_S,
        .commodity = COMMODITY_FERRITE_ORE, .radius = 8.0f,
        .ore = 4.0f, .hp = 4.0f};
    a->pos = v2_add(sp->ship->pos, v2(100.0f, 0.0f));
    sp->nearby_fragments = 1;
    sp->tractor_fragments = 1;
    world_sim_step_player_only(&w, 0, SIM_DT);
    ASSERT_EQ_INT(sp->nearby_fragments, 0);
    ASSERT_EQ_INT(sp->tractor_fragments, 0);
    ASSERT_EQ_INT(ship_towed_fragment_count(sp->ship), 0);
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_READY);
}

TEST(test_tractor_feedback_scaffold_uses_smaller_pickup_range) {
    WORLD_DECL;
    server_player_t *sp = test_tractor_feedback_world(&w);
    scaffold_t *sc = &w.scaffolds[0];
    *sc = (scaffold_t){.active = true, .state = SCAFFOLD_LOOSE,
        .module_type = MODULE_SIGNAL_RELAY, .radius = 12.0f};
    sc->pos = v2_add(sp->ship->pos, v2(120.0f, 0.0f));
    tractor_feedback_t feedback = player_tractor_feedback(&w, sp);
    ASSERT_EQ_INT(feedback.kind, TRACTOR_FEEDBACK_CLOSER);
    ASSERT_EQ_FLOAT(feedback.range, 80.0f, 0.001f);
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(sp->ship->towed_scaffold, -1);
    sc->pos = v2_add(sp->ship->pos, v2(70.0f, 0.0f));
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_READY);
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(sp->ship->towed_scaffold, 0);
}

TEST(test_tender_picks_up_four_pods_and_leaves_the_fifth) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.asteroids, 0, sizeof(w.asteroids));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    vec2 pos = v2_add(w.stations[0].pos, v2(1100.0f, 0.0f));
    server_player_t *sp = test_prepare_undocked_tractor_player(&w, pos);
    ASSERT(sp != NULL);
    sp->ship->hull_class = HULL_CLASS_TENDER;
    int pods[5];
    const commodity_t cargo[] = {COMMODITY_FRAME, COMMODITY_FERRITE_INGOT,
        COMMODITY_CUPRITE_INGOT, COMMODITY_CRYSTAL_INGOT, COMMODITY_REPAIR_KIT};
    for (int i = 0; i < 5; ++i) {
        vec2 offset = v2_scale(v2_from_angle(i * TWO_PI_F / 5), 100.0f);
        pods[i] = test_spawn_exact_pod(&w, v2_add(pos, offset), cargo[i], 1);
        ASSERT(pods[i] >= 0);
    }
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 4);
    ASSERT_EQ_INT(ship_tow_body_space(sp->ship), 0);
    for (int i = 0; i < 5; ++i)
        ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pods[i]]), i < 4 ? 0 : -1);
}

TEST(test_tow_capacity_counts_pods_against_fragment_pickup) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.asteroids, 0, sizeof(w.asteroids));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    vec2 pos = v2_add(w.stations[0].pos, v2(900.0f, 0.0f));
    server_player_t *sp = test_prepare_undocked_tractor_player(&w, pos);
    ASSERT(sp != NULL);

    int pod_a = test_spawn_exact_pod(&w, v2_add(pos, v2(-45.0f, 0.0f)),
                                     COMMODITY_FRAME, 1);
    int pod_b = test_spawn_exact_pod(&w, v2_add(pos, v2(-70.0f, 0.0f)),
                                     COMMODITY_LASER_MODULE, 1);
    ASSERT(pod_a >= 0);
    ASSERT(pod_b >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_a, 0));
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_b, 0));

    asteroid_t *frag = &w.asteroids[0];
    frag->active = true;
    frag->tier = ASTEROID_TIER_S;
    frag->commodity = COMMODITY_FERRITE_ORE;
    frag->pos = v2_add(pos, v2(45.0f, 0.0f));
    frag->radius = 8.0f;
    frag->ore = 4.0f;
    frag->max_ore = 4.0f;
    frag->hp = 4.0f;
    frag->max_hp = 4.0f;
    frag->fracture_child = true;

    ASSERT_EQ_INT(ship_tow_body_capacity(sp->ship), 2);
    ASSERT_EQ_INT(player_tractor_feedback(&w, sp).kind, TRACTOR_FEEDBACK_FULL);
    ASSERT_EQ_INT(ship_tow_body_space(sp->ship), 0);
    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 2);
    ASSERT_EQ_INT(sp->ship->towed_count, 0);
    ASSERT_EQ_INT(ship_tow_body_space(sp->ship), 0);
}

TEST(test_tow_capacity_counts_fragments_against_pod_pickup) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.asteroids, 0, sizeof(w.asteroids));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    vec2 pos = v2_add(w.stations[0].pos, v2(1100.0f, 0.0f));
    server_player_t *sp = test_prepare_undocked_tractor_player(&w, pos);
    ASSERT(sp != NULL);

    int held_pod = test_spawn_exact_pod(&w, v2_add(pos, v2(-45.0f, 0.0f)),
                                        COMMODITY_FRAME, 1);
    int loose_pod = test_spawn_exact_pod(&w, v2_add(pos, v2(65.0f, 0.0f)),
                                         COMMODITY_LASER_MODULE, 1);
    ASSERT(held_pod >= 0);
    ASSERT(loose_pod >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, held_pod, 0));

    asteroid_t *frag = &w.asteroids[0];
    frag->active = true;
    frag->tier = ASTEROID_TIER_S;
    frag->commodity = COMMODITY_FERRITE_ORE;
    frag->pos = v2_add(pos, v2(45.0f, 0.0f));
    frag->radius = 8.0f;
    frag->ore = 4.0f;
    frag->max_ore = 4.0f;
    frag->hp = 4.0f;
    frag->max_hp = 4.0f;
    frag->fracture_child = true;
    ASSERT(world_asteroid_set_player_tractor(&w, 0, 0));

    ASSERT_EQ_INT(ship_tow_body_space(sp->ship), 0);
    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], held_pod);
    ASSERT_EQ_INT(sp->ship->towed_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_fragments[0], 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[loose_pod]), -1);
    ASSERT_EQ_INT(ship_tow_body_space(sp->ship), 0);
}

TEST(test_gas_rich_asteroid_emits_gas_pod) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.asteroids, 0, sizeof(w.asteroids));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    asteroid_t *a = &w.asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_L;
    a->commodity = COMMODITY_CUPRITE_ORE;
    a->pos = v2_add(w.stations[0].pos, v2(240.0f, 0.0f));
    a->vel = v2(0.0f, 0.0f);
    a->radius = 42.0f;
    a->phase = ASTEROID_PHASE_GAS_RICH;
    a->gas_emit_timer = 0.0f;

    sim_step_asteroid_dynamics(&w, SIM_DT);

    bool found = false;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w.cargo_pods[i];
        if (!pod->active) continue;
        if (pod->kind == CARGO_POD_GAS &&
            pod->commodity == COMMODITY_CUPRITE_ORE &&
            pod->quantity >= 2) {
            found = true;
        }
    }
    ASSERT(found);
}

TEST(test_npc_embedded_towed_fragment_skips_ambient_asteroid_drag) {
    WORLD_DECL;

    w.stations[0].pos = v2(0.0f, 0.0f);
    w.stations[0].signal_range = 1000.0f;
    w.stations[0].signal_connected = true;

    asteroid_t *frag = &w.asteroids[3];
    frag->active = true;
    frag->tier = ASTEROID_TIER_S;
    frag->radius = 12.0f;
    frag->pos = v2(100.0f, 0.0f);
    frag->vel = v2(120.0f, 0.0f);

    npc_ship_t *npc = &w.npc_ships[0];
    ASSERT(world_npc_ship_slot_activate(&w, 0));
    npc->active = true;
    npc_clear_towed_fragment(npc);
    ASSERT(world_asteroid_set_npc_tractor(&w, 3, 0));
    world_tow_links_reconcile(&w);

    sim_step_asteroid_dynamics(&w, 1.0f);

    ASSERT(frag->active);
    ASSERT_EQ_INT(npc_towed_fragment_index(npc), 3);
    ASSERT_EQ_FLOAT(frag->vel.x, 120.0f, 0.001f);
}

static const sim_event_t *find_hail_response_event(const world_t *w) {
    for (int i = 0; i < w->events.count; i++) {
        if (w->events.events[i].type == SIM_EVENT_HAIL_RESPONSE)
            return &w->events.events[i];
    }
    return NULL;
}

static bool test_first_dock_berth_pos(const station_t *st, vec2 *out) {
    if (!st || !out) return false;
    for (int i = 0; i < st->module_count; i++) {
        const station_module_t *m = &st->modules[i];
        if (m->type != MODULE_DOCK || m->scaffold) continue;
        vec2 mod_pos = module_world_pos_ring(st, m->ring, m->slot);
        vec2 radial = v2_from_angle(module_angle_ring(st, m->ring, m->slot));
        *out = v2_add(mod_pos, v2_scale(radial, 55.0f));
        return true;
    }
    return false;
}

TEST(test_hail_responds_while_docked) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x42, sizeof(sp->session_token));
    sp->docked = true;
    sp->current_station = 0;
    sp->input.hail = true;

    world_sim_step(&w, SIM_DT);

    const sim_event_t *ev = find_hail_response_event(&w);
    ASSERT(ev != NULL);
    ASSERT_EQ_INT(ev->hail_response.station, 0);
    ASSERT(ev->hail_response.credits >= 0.0f);
    ASSERT_EQ_INT(ev->hail_response.decision_mode,
                  HAIL_DECISION_MODE_DOCKED);
    ASSERT_EQ_INT(ev->hail_response.decision_candidate_count, 1);
    ASSERT(ev->hail_response.decision_flags &
           SIGNAL_DECISION_REASON_USED_TEACHER);
    ASSERT(ev->hail_response.decision_flags &
           SIGNAL_DECISION_REASON_HARD_APPROVED);
    ASSERT(ev->hail_response.decision_signal_quality > 0.0f);
    ASSERT(ev->hail_response.decision_source_id != 0ull);
    ASSERT_EQ_INT(sp->hail_decision_valid, 1);
    ASSERT_EQ_INT(sp->hail_decision_station, 0);
    ASSERT(sp->hail_decision_candidate_count >= 1);
    ASSERT(sp->hail_decision_flags & SIGNAL_DECISION_REASON_USED_TEACHER);
    ASSERT(sp->hail_decision_flags & SIGNAL_DECISION_REASON_ADVISORY_ONLY);
    ASSERT(sp->hail_decision_flags & SIGNAL_DECISION_REASON_HARD_APPROVED);
    ASSERT(sp->hail_decision_flags & SIGNAL_DECISION_REASON_HAS_SIGNAL_CONTEXT);
    ASSERT(!(sp->hail_decision_flags &
             SIGNAL_DECISION_REASON_HAS_SOURCE_MEMORY));
    ASSERT(sp->hail_decision_signal_quality > 0.0f);
    ASSERT(sp->hail_decision_source_id != 0ull);
}

TEST(test_docking_auto_reports_station_balance) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x46, sizeof(sp->session_token));
    ledger_earn(&w.stations[0], sp->session_token, 321.0f);

    sp->input.interact = true;
    world_sim_step(&w, SIM_DT);
    ASSERT(!sp->docked);
    sp->input.interact = false;

    vec2 berth = {0};
    ASSERT(test_first_dock_berth_pos(&w.stations[0], &berth));
    sp->ship->pos = berth;
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->nearby_station = 0;
    sp->in_dock_range = true;
    sp->input.interact = true;

    world_sim_step(&w, SIM_DT);

    ASSERT(sp->docked);
    const sim_event_t *ev = find_hail_response_event(&w);
    ASSERT(ev != NULL);
    ASSERT_EQ_INT(ev->hail_response.station, 0);
    ASSERT_EQ_FLOAT(ev->hail_response.credits, 321.0f, 0.01f);
    ASSERT_EQ_INT(ev->hail_response.contract_index, -1);
}

TEST(test_hail_does_not_spawn_nearest_rock_contract) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x46, sizeof(sp->session_token));
    sp->docked = true;
    sp->current_station = 2; /* Helios */
    sp->input.hail = true;

    world_sim_step(&w, SIM_DT);

    const sim_event_t *ev = find_hail_response_event(&w);
    ASSERT(ev != NULL);
    ASSERT_EQ_INT(ev->hail_response.station, 2);
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        ASSERT(!(w.contracts[k].active &&
                 w.contracts[k].action == CONTRACT_FRACTURE &&
                 w.contracts[k].claimed_by == 0));
    }
}

TEST(test_hail_claims_existing_station_work) {
    WORLD_DECL;
    world_reset(&w);
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 2,
        .commodity = COMMODITY_FRAME,
        .quantity_needed = 2.0f,
        .base_price = 10.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    actor_principal_t claimant = actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        sp, 0x47, &claimant));
    sp->docked = true;
    sp->current_station = 2;
    sp->input.hail = true;

    world_sim_step(&w, SIM_DT);

    const sim_event_t *ev = find_hail_response_event(&w);
    ASSERT(ev != NULL);
    ASSERT_EQ_INT(ev->hail_response.station, 2);
    ASSERT_EQ_INT(ev->hail_response.contract_index, 0);
    ASSERT_EQ_INT(w.contracts[0].claimed_by, 0);
    contract_summary_t known[SHIP_KNOWN_ITEM_CAP];
    ASSERT_EQ_INT(test_known_contracts(&sp->ship->knowledge, known,
                                       SHIP_KNOWN_ITEM_CAP), 1);
    ASSERT_EQ_INT(known[0].station_index, 2);
    ASSERT_EQ_INT(known[0].commodity, COMMODITY_FRAME);
}

TEST(test_hail_responds_to_station_signal_outside_ship_comm_range) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x43, sizeof(sp->session_token));
    sp->docked = false;
    sp->ship->pos = v2_add(w.stations[0].pos, v2(sp->ship->comm_range * 1.5f, 0.0f));
    sp->input.hail = true;

    world_sim_step(&w, SIM_DT);

    const sim_event_t *ev = find_hail_response_event(&w);
    ASSERT(ev != NULL);
    ASSERT_EQ_INT(ev->hail_response.station, 0);
    ASSERT(ev->hail_response.credits >= 0.0f);
}

TEST(test_hail_responds_at_helios_dock_even_with_short_ship_comm) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x45, sizeof(sp->session_token));
    sp->docked = false;
    sp->ship->comm_range = 150.0f;
    sp->ship->pos = station_dock_lane_pos(&w.stations[2], 1, 0,
        STATION_RING_RADIUS[1] + 55.0f);
    sp->input.hail = true;

    world_sim_step(&w, SIM_DT);

    const sim_event_t *ev = find_hail_response_event(&w);
    ASSERT(ev != NULL);
    ASSERT_EQ_INT(ev->hail_response.station, 2);
    ASSERT(ev->hail_response.credits >= 0.0f);
}

TEST(test_hail_reports_no_station_in_range) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    memset(sp->session_token, 0x44, sizeof(sp->session_token));
    sp->docked = false;
    sp->ship->pos = v2(WORLD_RADIUS - 100.0f, WORLD_RADIUS - 100.0f);
    sp->input.hail = true;

    world_sim_step(&w, SIM_DT);

    const sim_event_t *ev = find_hail_response_event(&w);
    ASSERT(ev != NULL);
    ASSERT_EQ_INT(ev->hail_response.station, -1);
    ASSERT(ev->hail_response.credits < 0.0f);
    ASSERT_EQ_INT(ev->hail_response.decision_mode,
                  HAIL_DECISION_MODE_NONE);
    ASSERT_EQ_INT(ev->hail_response.decision_candidate_count, 0);
    ASSERT(ev->hail_response.decision_flags &
           SIGNAL_DECISION_REASON_USED_TEACHER);
    ASSERT(!(ev->hail_response.decision_flags &
             SIGNAL_DECISION_REASON_HARD_APPROVED));
    ASSERT_EQ_FLOAT(ev->hail_response.decision_signal_quality, 0.0f, 0.001f);
    ASSERT(ev->hail_response.decision_source_id == 0ull);
    ASSERT_EQ_INT(sp->hail_decision_valid, 1);
    ASSERT_EQ_INT(sp->hail_decision_station, -1);
    ASSERT_EQ_INT(sp->hail_decision_candidate_count, 0);
    ASSERT(sp->hail_decision_flags & SIGNAL_DECISION_REASON_USED_TEACHER);
    ASSERT(!(sp->hail_decision_flags &
             SIGNAL_DECISION_REASON_HARD_APPROVED));
    ASSERT(!(sp->hail_decision_flags &
             SIGNAL_DECISION_REASON_HAS_SIGNAL_CONTEXT));
    ASSERT_EQ_FLOAT(sp->hail_decision_score, 0.0f, 0.001f);
    ASSERT(sp->hail_decision_source_id == 0ull);
}

TEST(test_fly_purchase_grant_is_durable_and_once_only) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    WORLD_HEAP loaded = calloc(1, sizeof(world_t));
    world_reset(w);
    uint8_t wallet[32] = {41}, id[32] = {42}, signature[64] = {43};
    const fly_purchase_t *purchase = world_fly_purchase_reserve(w, id, wallet, 2);
    ASSERT(purchase != NULL);
    uint32_t reserved_id = purchase->asset_id;
    ship_asset_t *reserved_asset = world_ship_asset_by_id(w, reserved_id);
    ASSERT_EQ_INT(reserved_asset->status, SHIP_ASSET_STATUS_STORED);
    ASSERT_EQ_INT(ship_asset_launch_fly_worker(w, reserved_asset, 2), -1);
    ASSERT(world_fly_purchases_valid(w));
    ASSERT(world_save(w, TMP("fly-reservation.sav")));
    ASSERT(world_load(loaded, TMP("fly-reservation.sav")));
    ASSERT(world_fly_purchases_valid(loaded));
    ASSERT(world_fly_purchase_reserve(loaded, id, wallet, 2) != NULL);
    purchase = world_fly_purchase_grant(w, id, wallet, signature, 2);
    ASSERT(purchase != NULL);
    ASSERT_EQ_INT(purchase->asset_id, reserved_id);
    uint32_t asset_id = purchase->asset_id;
    ship_asset_t *asset = world_ship_asset_by_id(w, asset_id);
    ASSERT(asset != NULL);
    ASSERT_EQ_INT(asset->owner_principal.kind, ACTOR_PRINCIPAL_PLAYER);
    ASSERT(memcmp(asset->owner_principal.id, wallet, 32) == 0);
    ASSERT_EQ_INT(asset->operator_kind, SHIP_ASSET_OPERATOR_NPC);
    ASSERT_EQ_INT(world_ship_asset_state(w, asset)->mining_level, 2);
    ASSERT(world_fly_purchase_grant(w, id, wallet, signature, 2) != NULL);
    ASSERT_EQ_INT(w->fly_purchase_count, 1);
    id[0]++;
    ASSERT(world_fly_purchase_grant(w, id, wallet, signature, 2) == NULL);
    id[0]--;
    wallet[0]++;
    ASSERT(world_fly_purchase_grant(w, id, wallet, signature, 2) == NULL);
    wallet[0]--;
    ASSERT(world_fly_purchases_valid(w));
    ASSERT(world_save(w, TMP("fly-purchase.sav")));
    ASSERT(world_load(loaded, TMP("fly-purchase.sav")));
    ASSERT(world_fly_purchases_valid(loaded));
    purchase = world_fly_purchase_grant(loaded, id, wallet, signature, 2);
    ASSERT(purchase != NULL);
    ASSERT_EQ_INT(purchase->asset_id, asset_id);
    ASSERT_EQ_INT(loaded->fly_purchase_count, 1);
    asset = world_ship_asset_by_id(loaded, asset_id);
    world_ship_asset_state(loaded, asset)->hull = 0.0f;
    step_npc_ships(loaded, SIM_DT);
    /* A sponsored worker is recovered with debt, not lost: the same asset is
     * relaunched with its ledger identity preserved, and the rebuild fee sits
     * on the account its work earns into. */
    ASSERT(!asset->destroyed);
    ASSERT_EQ_INT(asset->operator_kind, SHIP_ASSET_OPERATOR_NPC);
    ASSERT(asset->operator_slot >= 0 && asset->operator_slot < MAX_NPC_SHIPS);
    {
        const npc_ship_t *worker = &loaded->npc_ships[asset->operator_slot];
        ASSERT(worker->active);
        ASSERT_EQ_INT(worker->ship_asset_id, asset_id);
        ASSERT(ledger_balance(&loaded->stations[2], worker->session_token)
               < 0.0f);
    }
    purchase = world_fly_purchase_grant(loaded, id, wallet, signature, 2);
    ASSERT(purchase != NULL);
    ASSERT_EQ_INT(purchase->asset_id, asset_id);
    ASSERT(!asset->destroyed);
    ASSERT(world_save(loaded, TMP("fly-purchase-rebuilt.sav")));
    loaded->fly_purchases[0].wallet[0]++;
    ASSERT(!world_fly_purchases_valid(loaded));
    ASSERT(!world_save(loaded, TMP("fly-purchase-invalid.sav")));
}

TEST(test_fly_worker_ledger_token_survives_restart_for_rebuild) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    WORLD_HEAP loaded = calloc(1, sizeof(world_t));
    world_reset(w);
    uint8_t wallet[32] = {71}, id[32] = {72}, signature[64] = {73};
    const fly_purchase_t *p =
        world_fly_purchase_grant(w, id, wallet, signature, 0);
    ASSERT(p != NULL);
    uint32_t asset_id = p->asset_id;
    ship_asset_t *asset = world_ship_asset_by_id(w, asset_id);
    ASSERT(asset != NULL);
    uint8_t token[8];
    memcpy(token, asset->worker_token, 8);
    ASSERT(token[0] != 0);

    /* The ledger identity must survive a restart so a deferred rebuild can
     * still put the debt on the account the worker earns into. */
    ASSERT(world_save(w, TMP("fly-worker-token.sav")));
    ASSERT(world_load(loaded, TMP("fly-worker-token.sav")));
    ship_asset_t *lasset = world_ship_asset_by_id(loaded, asset_id);
    ASSERT(lasset != NULL);
    ASSERT(memcmp(lasset->worker_token, token, 8) == 0);

    /* Deferred rebuild: stored and unoperated, then relaunched. The new NPC
     * must reuse the persisted token rather than mint a fresh one. */
    lasset->destroyed = false;
    lasset->status = SHIP_ASSET_STATUS_STORED;
    lasset->operator_kind = SHIP_ASSET_OPERATOR_NONE;
    lasset->operator_slot = -1;
    lasset->stored_ship.hull = hull_max_for_class(lasset->hull_class);
    ASSERT(ship_asset_launch_fly_worker(loaded, lasset, 0) >= 0);
    ASSERT(lasset->operator_slot >= 0 &&
           lasset->operator_slot < MAX_NPC_SHIPS);
    const npc_ship_t *worker = &loaded->npc_ships[lasset->operator_slot];
    ASSERT(worker->active);
    ASSERT(memcmp(worker->session_token, token, 8) == 0);
}

TEST(test_fly_worker_credits_follow_worker_ledgers) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    WORLD_HEAP loaded = calloc(1, sizeof(world_t));
    world_reset(w);
    uint8_t wallet[32] = {61}, id[32] = {62}, signature[64] = {63};
    const fly_purchase_t *p = world_fly_purchase_grant(w, id, wallet, signature, 0);
    ASSERT(p != NULL);
    uint32_t asset_id = p->asset_id;
    ship_asset_t *asset = world_ship_asset_by_id(w, asset_id);
    ASSERT(asset != NULL);
    npc_ship_t *npc = &w->npc_ships[asset->operator_slot];
    double before = 0.0, after = 0.0;
    ASSERT(world_fly_worker_credits(w, asset_id, &before));
    ledger_earn(&w->stations[0], npc->session_token, 123.5f);
    ledger_earn(&w->stations[1], npc->session_token, 45.25f);
    ledger_earn_by_pubkey(&w->stations[0], wallet, 9000.0f);
    ASSERT(world_fly_worker_credits(w, asset_id, &after));
    ASSERT_EQ_FLOAT(after - before, 168.75, 0.001);
    ASSERT(world_save(w, TMP("fly-credits.sav")));
    ASSERT(world_load(loaded, TMP("fly-credits.sav")));
    ASSERT(world_fly_worker_credits(loaded, asset_id, &before));
    ASSERT_EQ_FLOAT(before, after, 0.001);
    npc->active = false;
    ASSERT(!world_fly_worker_credits(w, asset_id, &after));
    ASSERT(!world_fly_worker_credits(w, 0, &after));
}

TEST(test_fly_purchase_reserved_hull_survives_full_inventory) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    uint8_t wallet[32] = {51}, id[32] = {52}, signature[64] = {53};
    const fly_purchase_t *p = world_fly_purchase_reserve(w, id, wallet, 0);
    ASSERT(p != NULL);
    uint32_t reserved_id = p->asset_id;
    actor_principal_t owner = world_ship_asset_by_id(w, reserved_id)->owner_principal;
    int filled = 0;
    while (world_ship_asset_mint(w, HULL_CLASS_MINER, &owner, 0,
                                 SHIP_ASSET_PROVENANCE_LEGACY, false, 0)) filled++;
    ASSERT(filled > 0);
    p = world_fly_purchase_grant(w, id, wallet, signature, 0);
    ASSERT(p != NULL);
    ASSERT_EQ_INT(p->asset_id, reserved_id);
    ASSERT_EQ_INT(world_ship_asset_by_id(w, reserved_id)->operator_kind, SHIP_ASSET_OPERATOR_NPC);
    ASSERT(world_fly_purchases_valid(w));
}

TEST(test_dead_neural_worker_auto_respawns) {
    /* Contract-origin hulls mean a dead worker is not replaced by a
     * free spawn. With yard materials available, replenishment first
     * queues a shipyard-local hull build, then claims the completed
     * stored hull on a later roster tick. */
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    memset(w->cargo_pods, 0, sizeof(w->cargo_pods));
    station_t *kepler = &w->stations[1];
    shipyard_bill_t bill = {0};
    ASSERT(shipyard_hull_bill(HULL_CLASS_DRONE_TRACTOR, &bill));
    ASSERT(station_finished_mint(
        kepler, COMMODITY_FRAME, bill.units[COMMODITY_FRAME], NULL) ==
        bill.units[COMMODITY_FRAME]);
    ASSERT(station_finished_mint(
        kepler, COMMODITY_TRACTOR_MODULE,
        bill.units[COMMODITY_TRACTOR_MODULE], NULL) ==
        bill.units[COMMODITY_TRACTOR_MODULE]);
    ASSERT(station_finished_mint(
        kepler, COMMODITY_ENGINE_MODULE,
        bill.units[COMMODITY_ENGINE_MODULE], NULL) ==
        bill.units[COMMODITY_ENGINE_MODULE]);
    ASSERT(test_anchor_station_legacy_cargo(w, 1));
    /* Find the Kepler-homed tug. */
    int target_slot = -1;
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active) continue;
        if (w->npc_ships[n].role != NPC_ROLE_TOW) continue;
        if (w->npc_ships[n].home_station != 1) continue;
        target_slot = n;
        break;
    }
    ASSERT(target_slot >= 0);
    /* Force-kill via the public damage helper. ship.hull is the
     * authoritative side post-#294 slice 9-11 so we hit ship.hull
     * directly to skip the npc-side mirror lag. */
    ship_t *s = world_npc_ship_for(w, target_slot);
    ASSERT(s != NULL);
    /* Hold the other workers at dock so this fixture has one roster gap. */
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active || n == target_slot) continue;
        w->npc_ships[n].state = NPC_STATE_DOCKED;
        w->npc_ships[n].state_timer = 1000.0f;
    }
    s->hull = 0.0f;
    /* One sim step lets the despawn check at top of step_npc_ships
     * notice and free the slot. */
    world_sim_step(w, SIM_DT);
    int kepler_workers = 0;
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active) continue;
        if (w->npc_ships[n].role != NPC_ROLE_TOW) continue;
        if (w->npc_ships[n].home_station == 1) kepler_workers++;
    }
    ASSERT_EQ_INT(kepler_workers, 0);

    /* First cooldown: demand is converted to a pending shipyard build,
     * not an instant worker. */
    for (int i = 0; i < 1900; i++) world_sim_step(w, SIM_DT);

    ASSERT_EQ_INT(kepler->pending_ship_build_count, 1);
    ASSERT_EQ_INT(kepler->pending_ship_builds[0].hull_class,
                  HULL_CLASS_DRONE_TRACTOR);
    actor_principal_t kepler_owner = actor_principal_none();
    ASSERT(actor_principal_from_station(w, 1, &kepler_owner));
    ASSERT(actor_principal_equal(
        &kepler->pending_ship_builds[0].owner_principal,
        &kepler_owner));
    ASSERT_EQ_INT(station_finished_count(kepler, COMMODITY_FRAME), 0);
    ASSERT_EQ_INT(station_finished_count(kepler, COMMODITY_TRACTOR_MODULE), 0);

    /* Observe the birth before the working ship leaves and faces hazards. */
    for (int i = 0; i < 4000; i++) {
        world_sim_step(w, SIM_DT);
        bool spawned = false;
        for (int n = 0; n < MAX_NPC_SHIPS; n++)
            if (w->npc_ships[n].active &&
                w->npc_ships[n].home_station == 1)
                spawned = true;
        if (spawned) break;
    }

    int kepler_workers_after = 0;
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active) continue;
        if (w->npc_ships[n].home_station == 1) kepler_workers_after++;
    }
    ASSERT_EQ_INT(kepler_workers_after, 1);
}

TEST(test_hauler_preserves_cargo_identity_in_transit) {
    WORLD_DECL;
    world_reset(&w);

    int seeded_hauler = test_spawn_hauler_at(&w, 0);
    ASSERT(seeded_hauler >= 0);

    int hauler_slot = -1;
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w.npc_ships[n].active) continue;
        if (w.npc_ships[n].role != NPC_ROLE_HAULER) continue;
        if (w.npc_ships[n].home_station != 0) continue;
        hauler_slot = n;
        break;
    }
    ASSERT(hauler_slot >= 0);

    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (n != hauler_slot) w.npc_ships[n].active = false;
    }

    npc_ship_t *hauler = &w.npc_ships[hauler_slot];
    ship_t *hauler_ship = world_npc_ship_for(&w, hauler_slot);
    ASSERT(hauler_ship != NULL);
    ASSERT(ship_manifest_bootstrap(hauler_ship));
    manifest_clear(&hauler_ship->manifest);
    ship_receipts_t *hauler_receipts = ship_get_receipts(hauler_ship);
    ASSERT(hauler_receipts != NULL);
    ship_receipts_clear(hauler_receipts);
    memset(hauler->ship->cargo, 0, sizeof(hauler->ship->cargo));
    memset(hauler_ship->cargo, 0, sizeof(hauler_ship->cargo));

    station_t *home = &w.stations[0];
    station_t *dest = &w.stations[1];
    ASSERT(station_manifest_bootstrap(home));
    ASSERT(station_manifest_bootstrap(dest));
    manifest_clear(&home->manifest);
    manifest_clear(&dest->manifest);
    memset(home->_inventory_cache, 0, sizeof(home->_inventory_cache));
    memset(dest->_inventory_cache, 0, sizeof(dest->_inventory_cache));
    dest->scaffold = false;

    enum { EXPECTED_MOVED = 2 };
    int stock_units = (int)HAULER_RESERVE + EXPECTED_MOVED;
    cargo_unit_t units[16] = {{0}};
    cargo_receipt_chain_t chains[16] = {0};
    ASSERT(stock_units <= (int)(sizeof(units) / sizeof(units[0])));
    for (int i = 0; i < stock_units; i++) {
        uint8_t fragment_pub[32] = {0};
        fragment_pub[31] = (uint8_t)(0x40 + i);
        ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_RARE,
                          fragment_pub, (uint16_t)i, &units[i]));
        ASSERT(test_issue_world_station_receipt(
            &w, 0, &units[i], (uint16_t)i,
            (uint64_t)(700 + i),
            home->station_pubkey,
            &chains[i]));
        ASSERT(station_manifest_push_with_chain(home, &units[i], &chains[i]));
    }
    memset(w.contracts, 0, sizeof(w.contracts));
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 25.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    hauler->state = NPC_STATE_DOCKED;
    hauler->state_timer = 0.0f;
    hauler->home_station = 0;
    hauler->dest_station = 0;
    /* Seed gossip — under the gossip-contract model the hauler only
     * acts on contracts it has heard about. The dock handshake at home
     * pulls in home's locally-issued contracts, but this contract is
     * issued AT station 1 (its destination), not at home; without a
     * prior visit to station 1, the hauler doesn't know about it.
     * Seeding directly skips the propagation step. */
    test_clear_knowledge(&hauler->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        if (!w.contracts[k].active) continue;
        contract_summary_t summary = contract_summary_make(&w.contracts[k]);
        ASSERT(test_add_known_contract(&hauler->ship->knowledge, &summary));
    }

    uint64_t contract_decisions_before =
        signal_intelligence_contract_decision_count();
    uint64_t contract_teacher_before =
        signal_intelligence_contract_teacher_decision_count();

    step_npc_ships(&w, SIM_DT);

    ASSERT(signal_intelligence_contract_decision_count() > contract_decisions_before);
    ASSERT(signal_intelligence_contract_teacher_decision_count() > contract_teacher_before);
    ASSERT_EQ_INT(hauler->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(hauler->dest_station, 1);
    ASSERT_EQ_INT(hauler_ship->manifest.count, EXPECTED_MOVED);
    /* Transfer commits replace the transactional cargo-store component;
     * reacquire its receipt view instead of retaining a freed sidecar. */
    hauler_receipts = ship_get_receipts(hauler_ship);
    ASSERT(hauler_receipts != NULL);
    ASSERT_EQ_INT((int)hauler_receipts->count, EXPECTED_MOVED);
    ASSERT_EQ_INT((int)hauler_receipts->chains[0].len, 2);
    ASSERT_EQ_INT((int)hauler_receipts->chains[0].links[0].event_id, 700);
    ASSERT(hauler_receipts->chains[0].links[1].event_id != 0);
    ASSERT(memcmp(hauler_receipts->chains[0].links[1].cargo_pub,
                  units[0].pub, 32) == 0);
    ASSERT(memcmp(hauler_receipts->chains[0].links[1].authoring_station,
                  home->station_pubkey, 32) == 0);
    ASSERT_EQ_INT(manifest_find(&home->manifest, units[0].pub), -1);
    ASSERT_EQ_INT(manifest_find(&home->manifest, units[1].pub), -1);
    ASSERT(manifest_find(&hauler_ship->manifest, units[0].pub) >= 0);
    ASSERT(manifest_find(&hauler_ship->manifest, units[1].pub) >= 0);
    ASSERT_EQ_INT(ship_finished_count(hauler->ship,
                                      COMMODITY_FERRITE_INGOT),
                  EXPECTED_MOVED);

    hauler->state = NPC_STATE_UNLOADING;
    hauler->state_timer = 0.0f;
    hauler->dest_station = 1;

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(hauler_ship->manifest.count, 0);
    hauler_receipts = ship_get_receipts(hauler_ship);
    ASSERT(hauler_receipts != NULL);
    ASSERT_EQ_INT((int)hauler_receipts->count, 0);
    ASSERT_EQ_INT(ship_finished_count(hauler->ship,
                                      COMMODITY_FERRITE_INGOT), 0);
    ASSERT(manifest_find(&dest->manifest, units[0].pub) >= 0);
    ASSERT(manifest_find(&dest->manifest, units[1].pub) >= 0);
    ship_receipts_t *dest_receipts = station_get_receipts(dest);
    ASSERT(dest_receipts != NULL);
    int d0 = manifest_find(&dest->manifest, units[0].pub);
    int d1 = manifest_find(&dest->manifest, units[1].pub);
    ASSERT(d0 >= 0);
    ASSERT(d1 >= 0);
    ASSERT_EQ_INT((int)dest_receipts->chains[d0].len, 3);
    ASSERT_EQ_INT((int)dest_receipts->chains[d0].links[0].event_id, 700);
    ASSERT(memcmp(dest_receipts->chains[d0].links[1].authoring_station,
                  home->station_pubkey, 32) == 0);
    ASSERT(memcmp(dest_receipts->chains[d0].links[2].authoring_station,
                  dest->station_pubkey, 32) == 0);
    ASSERT(memcmp(dest_receipts->chains[d0].links[2].recipient_pubkey,
                  dest->station_pubkey, 32) == 0);
    ASSERT_EQ_INT((int)dest_receipts->chains[d1].len, 3);
    ASSERT_EQ_INT((int)dest_receipts->chains[d1].links[0].event_id, 701);
    ASSERT(memcmp(dest_receipts->chains[d1].links[1].authoring_station,
                  home->station_pubkey, 32) == 0);
    ASSERT(memcmp(dest_receipts->chains[d1].links[2].authoring_station,
                  dest->station_pubkey, 32) == 0);
    ASSERT_EQ_INT(manifest_find(&home->manifest, units[0].pub), -1);
    ASSERT_EQ_INT(manifest_find(&home->manifest, units[1].pub), -1);
    ASSERT_EQ_INT(station_finished_count(dest, COMMODITY_FERRITE_INGOT),
                  EXPECTED_MOVED);
    ASSERT_EQ_FLOAT(dest->_inventory_cache[COMMODITY_FERRITE_INGOT],
                    0.0f, 0.0f);
    market_memory_t route_success = {0};
    ASSERT(test_view_has_market_memory(&hauler->ship->knowledge,
                                       (uint8_t)MARKET_MEMORY_ROUTE_SUCCESS,
                                       1, 0,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       &route_success));
    ASSERT_EQ_INT(route_success.quantity_hint, EXPECTED_MOVED);
    ASSERT(route_success.confidence >= 200);
    ASSERT(test_view_has_market_memory(&dest->knowledge,
                                       (uint8_t)MARKET_MEMORY_ROUTE_SUCCESS,
                                       1, 0,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       NULL));
    market_memory_t reputation = {0};
    ASSERT(test_view_has_market_memory(&hauler->ship->knowledge,
                                       (uint8_t)MARKET_MEMORY_ROUTE_REPUTATION,
                                       1, 0,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       &reputation));
    ASSERT_EQ_INT(reputation.quantity_hint, EXPECTED_MOVED);
    ASSERT(reputation.confidence >= 200);
    ASSERT(test_view_has_market_memory(&dest->knowledge,
                                       (uint8_t)MARKET_MEMORY_ROUTE_REPUTATION,
                                       1, 0,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       NULL));
    market_memory_t station_trust = {0};
    ASSERT(test_view_has_market_memory(&hauler->ship->knowledge,
                                       (uint8_t)MARKET_MEMORY_STATION_TRUST,
                                       1, 0xff,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       &station_trust));
    ASSERT_EQ_INT(station_trust.action, CONTRACT_TRACTOR);
    ASSERT_EQ_INT(station_trust.quantity_hint, EXPECTED_MOVED);
    ASSERT(test_view_has_market_memory(&dest->knowledge,
                                       (uint8_t)MARKET_MEMORY_STATION_TRUST,
                                       1, 0xff,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       NULL));
    for (uint16_t i = 0; i < dest->manifest.count; i++) {
        ASSERT(dest->manifest.units[i].recipe_id != RECIPE_LEGACY_MIGRATE);
    }
}

TEST(test_black_market_contract_accepts_npc_module_delivery) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));

    int hauler_slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                                HULL_CLASS_HAULER);
    ASSERT(hauler_slot >= 0);
    npc_ship_t *hauler = &w.npc_ships[hauler_slot];
    ship_t *hauler_ship = world_npc_ship_for(&w, hauler_slot);
    ASSERT(hauler_ship != NULL);
    ASSERT(ship_manifest_bootstrap(hauler_ship));
    manifest_clear(&hauler_ship->manifest);
    ship_receipts_t *hauler_receipts = ship_get_receipts(hauler_ship);
    ASSERT(hauler_receipts != NULL);
    ship_receipts_clear(hauler_receipts);
    memset(hauler->ship->cargo, 0, sizeof(hauler->ship->cargo));
    memset(hauler_ship->cargo, 0, sizeof(hauler_ship->cargo));

    station_t *freeport = &w.stations[SIGNAL_FREEPORT_STATION_INDEX];
    ASSERT(station_exists(freeport));
    ASSERT(station_faction_is_pirate_economy(freeport));
    ASSERT(station_manifest_bootstrap(freeport));
    manifest_clear(&freeport->manifest);
    ship_receipts_t *freeport_receipts = station_get_receipts(freeport);
    ASSERT(freeport_receipts != NULL);
    ship_receipts_clear(freeport_receipts);
    ASSERT(test_set_station_finished_units(
        freeport, COMMODITY_TRACTOR_MODULE, 0));

    uint8_t origin[8] = {0};
    origin[0] = 0x42;
    origin[1] = (uint8_t)COMMODITY_TRACTOR_MODULE;
    cargo_unit_t unit = {0};
    ASSERT(hash_legacy_migrate_unit(origin, COMMODITY_TRACTOR_MODULE, 0,
                                    &unit));
    cargo_receipt_chain_t chain = {0};
    uint8_t npc_pubkey[32];
    npc_custody_pubkey_from_fields(
        hauler->session_token, hauler_slot,
        (uint8_t)hauler->role,
        (uint8_t)hauler->home_station,
        npc_pubkey);
    ASSERT(test_issue_world_station_receipt(
        &w, 0, &unit, 0, 910, npc_pubkey, &chain));
    ASSERT(ship_manifest_push_with_chain(hauler_ship, &unit, &chain));

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = SIGNAL_FREEPORT_STATION_INDEX,
        .commodity = COMMODITY_TRACTOR_MODULE,
        .quantity_needed = 1.0f,
        .base_price = 800.0f,
        .target_index = -1,
        .claimed_by = -1,
    };
    ASSERT_EQ_INT(hauler_ship->manifest.count, 1);
    ASSERT_EQ_INT(contract_fit_manifest_count(&w.contracts[0],
                                              &hauler_ship->manifest), 1);
    ASSERT_EQ_INT(station_finished_count(freeport,
                                         COMMODITY_TRACTOR_MODULE), 0);

    float ledger_before = ledger_balance(freeport, hauler->session_token);
    hauler->state = NPC_STATE_UNLOADING;
    hauler->state_timer = 0.0f;
    hauler->home_station = 0;
    hauler->dest_station = SIGNAL_FREEPORT_STATION_INDEX;
    hauler->pickup_station = -1;
    hauler->pickup_commodity = COMMODITY_COUNT;
    hauler->pickup_action = (uint8_t)CONTRACT_TRACTOR;
    hauler_ship->pos = station_approach_target(freeport, hauler_ship->pos);
    hauler_ship->vel = v2(0.0f, 0.0f);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(hauler_ship->manifest.count, 0);
    /* Unload commits replace the transactional cargo-store sidecar. */
    hauler_receipts = ship_get_receipts(hauler_ship);
    ASSERT(hauler_receipts != NULL);
    ASSERT_EQ_INT((int)hauler_receipts->count, 0);
    ASSERT_EQ_FLOAT(ship_cargo_amount(hauler->ship,
                                      COMMODITY_TRACTOR_MODULE),
                    0.0f, 0.001f);
    ASSERT_EQ_INT(station_finished_count(freeport,
                                         COMMODITY_TRACTOR_MODULE), 1);
    ASSERT(manifest_find(&freeport->manifest, unit.pub) >= 0);
    ASSERT(!w.contracts[0].active);
    ASSERT_EQ_FLOAT(w.contracts[0].quantity_needed, 0.0f, 0.001f);
    ASSERT(ledger_balance(freeport, hauler->session_token) > ledger_before);
}

TEST(test_legacy_hauler_cargo_unloads_when_manifest_empty) {
    WORLD_DECL;
    world_reset(&w);

    int seeded_hauler = test_spawn_hauler_at(&w, 0);
    ASSERT(seeded_hauler >= 0);

    int hauler_slot = -1;
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w.npc_ships[n].active) continue;
        if (w.npc_ships[n].role != NPC_ROLE_HAULER) continue;
        hauler_slot = n;
        break;
    }
    ASSERT(hauler_slot >= 0);

    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (n != hauler_slot) w.npc_ships[n].active = false;
    }

    npc_ship_t *hauler = &w.npc_ships[hauler_slot];
    ship_t *hauler_ship = world_npc_ship_for(&w, hauler_slot);
    ASSERT(hauler_ship != NULL);
    ASSERT(ship_manifest_bootstrap(hauler_ship));
    manifest_clear(&hauler_ship->manifest);
    ship_receipts_t *hauler_receipts = ship_get_receipts(hauler_ship);
    ASSERT(hauler_receipts != NULL);
    ship_receipts_clear(hauler_receipts);

    station_t *dest = &w.stations[1];
    ASSERT(station_manifest_bootstrap(dest));
    manifest_clear(&dest->manifest);
    memset(dest->_inventory_cache, 0, sizeof(dest->_inventory_cache));
    dest->module_count = 0;
    dest->scaffold = false;
    add_module_at(dest, MODULE_DOCK, 1, 0);
    memset(w.contracts, 0, sizeof(w.contracts));
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_REPAIR_KIT,
        .quantity_needed = 2.0f,
        .base_price = 5.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    memset(hauler->ship->cargo, 0, sizeof(hauler->ship->cargo));
    hauler->ship->cargo[COMMODITY_REPAIR_KIT] = 2.0f;
    hauler->state = NPC_STATE_UNLOADING;
    hauler->state_timer = 0.0f;
    hauler->home_station = 0;
    hauler->dest_station = 1;

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(hauler_ship->manifest.count, 0);
    ASSERT_EQ_INT((int)hauler_receipts->count, 0);
    /* Retired finished-goods floats are not cargo and cannot be unloaded. */
    ASSERT_EQ_FLOAT(hauler->ship->cargo[COMMODITY_REPAIR_KIT], 2.0f, 0.001f);
    ASSERT_EQ_INT(station_finished_count(dest, COMMODITY_REPAIR_KIT), 0);
    ASSERT_EQ_INT(dest->manifest.count, 0);
}

TEST(test_station_roster_uses_shipyard_contract_for_resident_worker_hulls) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    station_t *helios = &w->stations[2];
    int frames = 0, lasers = 0, tractors = 0;
    ASSERT(shipyard_hull_cost(HULL_CLASS_NPC_MINER, &frames, &lasers, &tractors));
    ASSERT(station_finished_mint(helios, COMMODITY_FRAME, frames, NULL) == frames);
    ASSERT(station_finished_mint(helios, COMMODITY_LASER_MODULE, lasers, NULL) == lasers);
    ASSERT(station_finished_mint(helios, COMMODITY_TRACTOR_MODULE, tractors, NULL) == tractors);
    ASSERT(test_anchor_station_legacy_cargo(w, 2));
    int target_slot = -1;
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active) continue;
        if (w->npc_ships[n].role != NPC_ROLE_MINER) continue;
        if (w->npc_ships[n].home_station != 2) continue;
        target_slot = n;
        break;
    }
    ASSERT(target_slot >= 0);
    ship_t *s = world_npc_ship_for(w, target_slot);
    ASSERT(s != NULL);
    /* Hold the other workers at dock so this fixture has one roster gap. */
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active || n == target_slot) continue;
        w->npc_ships[n].state = NPC_STATE_DOCKED;
        w->npc_ships[n].state_timer = 1000.0f;
    }
    s->hull = 0.0f;
    world_sim_step(w, SIM_DT);

    int helios_tows = 0;
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active) continue;
        if (w->npc_ships[n].role != NPC_ROLE_TOW) continue;
        if (w->npc_ships[n].home_station == 2) helios_tows++;
    }
    ASSERT_EQ_INT(helios_tows, 1);

    for (int i = 0; i < 1900; i++) world_sim_step(w, SIM_DT);

    ASSERT_EQ_INT(helios->pending_ship_build_count, 1);
    ASSERT_EQ_INT(helios->pending_ship_builds[0].hull_class,
                  HULL_CLASS_NPC_MINER);
    actor_principal_t helios_owner = actor_principal_none();
    ASSERT(actor_principal_from_station(w, 2, &helios_owner));
    ASSERT(actor_principal_equal(
        &helios->pending_ship_builds[0].owner_principal,
        &helios_owner));

    /* Observe the birth before the working ship leaves and faces hazards. */
    for (int i = 0; i < 4000; i++) {
        world_sim_step(w, SIM_DT);
        bool spawned = false;
        for (int n = 0; n < MAX_NPC_SHIPS; n++)
            if (w->npc_ships[n].active &&
                w->npc_ships[n].home_station == 2 &&
                w->npc_ships[n].role == NPC_ROLE_MINER)
                spawned = true;
        if (spawned) break;
    }

    int helios_miners_after = 0;
    int helios_tows_after = 0;
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active) continue;
        if (w->npc_ships[n].home_station != 2) continue;
        if (w->npc_ships[n].role == NPC_ROLE_MINER) helios_miners_after++;
        if (w->npc_ships[n].role == NPC_ROLE_TOW) helios_tows_after++;
        ASSERT(w->npc_ships[n].ship_asset_id != SHIP_ASSET_ID_NONE);
    }
    ASSERT_EQ_INT(helios_miners_after, 1);
    ASSERT_EQ_INT(helios_tows_after, 1);
    ASSERT_EQ_INT(helios->pending_ship_build_count, 0);
}

TEST(test_frontier_outpost_roster_respects_virtual_logistics_budget) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);

    frontier_virtual_pilots_set(w, 0);
    int zero_budget_station = SIGNAL_FIRST_OUTPOST_INDEX;
    station_t *zero_budget = &w->stations[zero_budget_station];
    station_reset(zero_budget);
    snprintf(zero_budget->name, sizeof(zero_budget->name),
             "Zero Budget Outpost");
    zero_budget->pos = v2(5200.0f, 2500.0f);
    zero_budget->radius = 80.0f;
    zero_budget->dock_radius = 140.0f;
    zero_budget->signal_range = OUTPOST_SIGNAL_RANGE;
    add_module_at(zero_budget, MODULE_DOCK, 1, 0);
    add_module_at(zero_budget, MODULE_FURNACE, 2, 0);
    add_module_at(zero_budget, MODULE_SIGNAL_RELAY, 1, 1);
    rebuild_station_services(zero_budget);
    for (int c = 0; c < COMMODITY_COUNT; c++)
        zero_budget->_inventory_cache[c] = 0.0f;
    rebuild_signal_chain(w);

    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (w->npc_ships[n].active &&
            w->npc_ships[n].home_station >= SIGNAL_FIRST_OUTPOST_INDEX) {
            w->npc_ships[n].active = false;
        }
    }
    for (int i = 0; i < 6; i++) {
        w->npc_respawn_timer = 0.001f;
        world_sim_step(w, SIM_DT);
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        ASSERT(!w->npc_ships[n].active ||
               w->npc_ships[n].home_station < SIGNAL_FIRST_OUTPOST_INDEX);
    }

    frontier_virtual_pilots_set(w, 1000);
    int budget = 1 + w->frontier_virtual_pilots / 250;
    if (budget > 8) budget = 8;
    ASSERT_EQ_INT(budget, 5);

    for (int s = SIGNAL_FIRST_OUTPOST_INDEX;
         s < SIGNAL_FIRST_OUTPOST_INDEX + 7 && s < MAX_STATIONS;
         s++) {
        station_t *st = &w->stations[s];
        station_reset(st);
        snprintf(st->name, sizeof(st->name), "Budget Outpost %d", s);
        st->pos = v2(6000.0f + (float)(s - SIGNAL_FIRST_OUTPOST_INDEX) * 900.0f,
                     3000.0f);
        st->radius = 80.0f;
        st->dock_radius = 140.0f;
        st->signal_range = OUTPOST_SIGNAL_RANGE;
        add_module_at(st, MODULE_DOCK, 1, 0);
        add_module_at(st, MODULE_SIGNAL_RELAY, 1, 1);
        rebuild_station_services(st);
        actor_principal_t station_owner = actor_principal_none();
        ASSERT(test_assign_station_principal(
            w, s,
            (uint8_t)(0xC0 + s - SIGNAL_FIRST_OUTPOST_INDEX),
            &station_owner));
        ASSERT(world_ship_asset_mint(w, HULL_CLASS_NPC_MINER,
                                     &station_owner, s,
                                     SHIP_ASSET_PROVENANCE_GENESIS,
                                     false, s) != NULL);
        ASSERT(world_ship_asset_mint(w, HULL_CLASS_DRONE_TRACTOR,
                                     &station_owner, s,
                                     SHIP_ASSET_PROVENANCE_GENESIS,
                                     false, s) != NULL);
    }
    rebuild_signal_chain(w);

    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (w->npc_ships[n].active &&
            w->npc_ships[n].home_station >= SIGNAL_FIRST_OUTPOST_INDEX) {
            w->npc_ships[n].active = false;
        }
    }

    for (int i = 0; i < budget * 2 + 6; i++) {
        w->npc_respawn_timer = 0.001f;
        world_sim_step(w, SIM_DT);
    }

    int frontier_workers = 0;
    int frontier_station_workers[8] = {0};
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active) continue;
        int home = w->npc_ships[n].home_station;
        if (home < SIGNAL_FIRST_OUTPOST_INDEX) continue;
        frontier_workers++;
        int local = home - SIGNAL_FIRST_OUTPOST_INDEX;
        if (local >= 0 && local < 8) frontier_station_workers[local]++;
    }

    ASSERT_EQ_INT(frontier_workers, budget * 2);
    for (int i = 0; i < 7; i++) {
        if (i < budget) {
            ASSERT_EQ_INT(frontier_station_workers[i], 2);
        } else {
            ASSERT_EQ_INT(frontier_station_workers[i], 0);
        }
    }
}

TEST(test_player_init_ship_docked) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    ASSERT(w.players[0].docked);
    ASSERT_EQ_INT(w.players[0].current_station, 0);
    ASSERT_EQ_FLOAT(w.players[0].ship->hull, 100.0f, 0.01f);
}

TEST(test_world_sim_step_advances_time) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    float t0 = w.time;
    world_sim_step(&w, 1.0f / 120.0f);
    ASSERT(w.time > t0);
}

TEST(test_world_sim_step_moves_ship_with_thrust) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].ship->angle = 0.0f;
    w.players[0].ship->pos = v2(0.0f, 0.0f);
    w.players[0].ship->vel = v2(0.0f, 0.0f);
    w.players[0].input.thrust = 1.0f;
    for (int i = 0; i < 120; i++)
        world_sim_step(&w, 1.0f / 120.0f);
    ASSERT(w.players[0].ship->pos.x > 5.0f);
}

TEST(test_ship_brake_opposes_velocity_not_facing) {
    ship_t ship = {0};
    ship.hull_class = HULL_CLASS_MINER;
    ship.vel = v2(100.0f, 0.0f);

    step_ship_thrust(&ship, 0.1f, -1.0f, v2(0.0f, 1.0f),
                     false, 0.0f, false);

    ASSERT(ship.vel.x > 0.0f);
    ASSERT(ship.vel.x < 100.0f);
    ASSERT_EQ_FLOAT(ship.vel.y, 0.0f, 0.001f);
}

TEST(test_ship_brake_stops_without_overshoot) {
    ship_t ship = {0};
    ship.hull_class = HULL_CLASS_MINER;
    ship.vel = v2(5.0f, 0.0f);

    step_ship_thrust(&ship, 1.0f, -1.0f, v2(1.0f, 0.0f),
                     false, 0.0f, false);

    ASSERT_EQ_FLOAT(ship.vel.x, 0.0f, 0.001f);
    ASSERT_EQ_FLOAT(ship.vel.y, 0.0f, 0.001f);
}

TEST(test_ship_reverse_requires_reverse_flag) {
    ship_t ship = {0};
    ship.hull_class = HULL_CLASS_MINER;
    ship.vel = v2(0.0f, 0.0f);

    step_ship_thrust(&ship, 1.0f / 60.0f, -1.0f, v2(1.0f, 0.0f),
                     false, 0.0f, false);
    ASSERT_EQ_FLOAT(ship.vel.x, 0.0f, 0.001f);

    step_ship_thrust(&ship, 1.0f / 60.0f, -1.0f, v2(1.0f, 0.0f),
                     false, 0.0f, true);
    ASSERT(ship.vel.x < 0.0f);
}

TEST(test_world_sim_step_mining_damages_asteroid) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].ship->mining_level = SHIP_UPGRADE_MAX_LEVEL;
    /* Place player right next to first active non-S asteroid */
    int target = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (w.asteroids[i].active && w.asteroids[i].tier != ASTEROID_TIER_S) {
            target = i;
            break;
        }
    }
    ASSERT(target >= 0);
    vec2 apos = w.asteroids[target].pos;
    w.players[0].ship->pos = v2(apos.x - 50.0f, apos.y);
    w.players[0].ship->angle = 0.0f;
    w.players[0].input.mine = true;
    float hp_before = w.asteroids[target].hp;
    for (int i = 0; i < 60; i++)
        world_sim_step(&w, 1.0f / 120.0f);
    ASSERT(w.asteroids[target].hp < hp_before);
}

static mining_beam_t test_fire_once_at_asteroid(world_t *w, asteroid_t *a,
                                                int mining_level) {
    int target = (int)(a - w->asteroids);
    return sim_mining_beam_step(w, v2(0.0f, 0.0f), v2(1.0f, 0.0f),
                                target, mining_level, 60.0f, 1.0f, -1,
                                1.0f / 60.0f);
}

static void test_seed_gate_asteroid(world_t *w, asteroid_tier_t tier,
                                    commodity_t commodity) {
    memset(w->asteroids, 0, sizeof(w->asteroids));
    asteroid_t *a = &w->asteroids[0];
    a->active = true;
    a->tier = tier;
    a->commodity = commodity;
    a->radius = 30.0f;
    a->hp = 40.0f;
    a->max_hp = 40.0f;
    a->pos = v2(80.0f, 0.0f);
}

TEST(test_mining_laser_size_gate_starts_at_m) {
    WORLD_DECL;
    world_reset(&w);

    ASSERT_EQ_INT(max_mineable_tier(0), ASTEROID_TIER_M);
    ASSERT_EQ_INT(max_mineable_tier(1), ASTEROID_TIER_L);
    ASSERT_EQ_INT(max_mineable_tier(2), ASTEROID_TIER_XL);
    ASSERT_EQ_INT(max_mineable_tier(3), ASTEROID_TIER_XXL);

    test_seed_gate_asteroid(&w, ASTEROID_TIER_L, COMMODITY_FERRITE_ORE);
    mining_beam_t l1_on_l = test_fire_once_at_asteroid(&w, &w.asteroids[0], 0);
    ASSERT(l1_on_l.hit);
    ASSERT(l1_on_l.ineffective);
    ASSERT(!l1_on_l.fired);
    ASSERT_EQ_FLOAT(w.asteroids[0].hp, 40.0f, 0.001f);

    test_seed_gate_asteroid(&w, ASTEROID_TIER_M, COMMODITY_FERRITE_ORE);
    mining_beam_t l1_on_m = test_fire_once_at_asteroid(&w, &w.asteroids[0], 0);
    ASSERT(l1_on_m.hit);
    ASSERT(!l1_on_m.ineffective);
    ASSERT(l1_on_m.fired);
    ASSERT(w.asteroids[0].hp < 40.0f);
}

TEST(test_mining_laser_material_gate_requires_upgrades) {
    WORLD_DECL;
    world_reset(&w);

    ASSERT_EQ_INT(mining_required_level_for_commodity(COMMODITY_FERRITE_ORE), 0);
    ASSERT_EQ_INT(mining_required_level_for_commodity(COMMODITY_CUPRITE_ORE), 1);
    ASSERT_EQ_INT(mining_required_level_for_commodity(COMMODITY_CRYSTAL_ORE), 2);

    test_seed_gate_asteroid(&w, ASTEROID_TIER_M, COMMODITY_CUPRITE_ORE);
    mining_beam_t l1_on_cuprite = test_fire_once_at_asteroid(&w, &w.asteroids[0], 0);
    ASSERT(l1_on_cuprite.hit);
    ASSERT(l1_on_cuprite.ineffective);
    ASSERT_EQ_FLOAT(w.asteroids[0].hp, 40.0f, 0.001f);

    test_seed_gate_asteroid(&w, ASTEROID_TIER_M, COMMODITY_CUPRITE_ORE);
    mining_beam_t l2_on_cuprite = test_fire_once_at_asteroid(&w, &w.asteroids[0], 1);
    ASSERT(l2_on_cuprite.hit);
    ASSERT(!l2_on_cuprite.ineffective);
    ASSERT(l2_on_cuprite.fired);
    ASSERT(w.asteroids[0].hp < 40.0f);

    test_seed_gate_asteroid(&w, ASTEROID_TIER_M, COMMODITY_CRYSTAL_ORE);
    mining_beam_t l2_on_crystal = test_fire_once_at_asteroid(&w, &w.asteroids[0], 1);
    ASSERT(l2_on_crystal.hit);
    ASSERT(l2_on_crystal.ineffective);
    ASSERT_EQ_FLOAT(w.asteroids[0].hp, 40.0f, 0.001f);

    test_seed_gate_asteroid(&w, ASTEROID_TIER_M, COMMODITY_CRYSTAL_ORE);
    mining_beam_t l3_on_crystal = test_fire_once_at_asteroid(&w, &w.asteroids[0], 2);
    ASSERT(l3_on_crystal.hit);
    ASSERT(!l3_on_crystal.ineffective);
    ASSERT(l3_on_crystal.fired);
    ASSERT(w.asteroids[0].hp < 40.0f);
}

TEST(test_world_sim_step_laser_scans_cargo_pod) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.asteroids, 0, sizeof(w.asteroids));
    test_world_clear_npcs(&w);

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = true;
    sp->docked = false;
    sp->in_dock_range = false;
    sp->nearby_station = -1;
    sp->current_station = -1;
    sp->ship->pos = v2(10000.0f, 10000.0f);
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->ship->angle = 0.0f;
    sp->input.mine = true;

    vec2 muzzle = ship_muzzle(sp->ship->pos, sp->ship->angle, sp->ship);
    int pod_idx = test_spawn_frame_pod(&w, v2_add(muzzle, v2(90.0f, 0.0f)), 1);
    ASSERT(pod_idx >= 0);

    world_sim_step(&w, SIM_DT);

    ASSERT(sp->scan_active);
    ASSERT(sp->beam_hit);
    ASSERT_EQ_INT(sp->scan_target_type, INSPECT_TARGET_CARGO_POD);
    ASSERT_EQ_INT(sp->scan_target_index, pod_idx);
}

TEST(test_world_sim_step_docking) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    ASSERT(w.players[0].docked);
    /* Launch */
    w.players[0].input.interact = true;
    world_sim_step(&w, 1.0f / 120.0f);
    ASSERT(!w.players[0].docked);
    /* Fly back into dock range (inside ring gap corridor) and dock */
    w.players[0].input.interact = false;
    for (int i = 0; i < 10; i++)
        world_sim_step(&w, 1.0f / 120.0f);
    /* Place ship at dock port and dock */
    w.players[0].ship->pos = w.stations[0].pos;
    w.players[0].ship->vel = v2(0.0f, 0.0f);
    w.players[0].docked = true;
    w.players[0].in_dock_range = true;
    w.players[0].current_station = 0;
    w.players[0].nearby_station = 0;
    ASSERT(w.players[0].docked);
}

TEST(test_world_sim_step_refinery_hopper_path_retired) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE] = 50.0f;
    for (int i = 0; i < 600; i++)
        world_sim_step(&w, 1.0f / 120.0f);
    ASSERT_EQ_FLOAT(w.stations[0]._inventory_cache[COMMODITY_FERRITE_INGOT],
                    0.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE],
                    50.0f, 0.001f);
    ASSERT_EQ_INT((int)w.hopper_smelt_events, 0);
    ASSERT(w.hopper_smelt_units == 0.0);
}

TEST(test_mining_class_prefix_round_trip) {
    /* Pubkeys whose first base58 char is M, H, T, S, F, K, RATi prefix,
     * and one that is "anonymous" (digit/lowercase). We don't have direct
     * control over base58 output but we can iterate seeds until each
     * prefix appears. */
    int seen[MINING_CLASS_COMMISSIONED + 1] = {0};
    int found = 0;
    for (uint32_t seed = 1; seed < 1000000 && found < 7; seed++) {
        uint8_t s[32];
        for (int i = 0; i < 32; i++)
            s[i] = (uint8_t)((seed >> ((i & 3) * 8)) ^ (seed * 2654435761u >> (i & 7)));
        uint8_t pub[32];
        sha256_bytes(s, 32, pub);
        int cls = mining_pubkey_class(pub);
        if (cls < 0 || cls > MINING_CLASS_COMMISSIONED) continue;
        if (cls == MINING_CLASS_ANONYMOUS || cls == MINING_CLASS_COMMISSIONED) continue;
        if (!seen[cls]) {
            seen[cls] = 1;
            found++;
            char render[12];
            mining_render_callsign(pub, render);
            /* Render must contain a dash, and the prefix segment must
             * match what mining_pubkey_class said. */
            ASSERT(strchr(render, '-') != NULL);
        }
    }
    /* Should hit M/H/T/S/F/K within 1M iterations. RATi is ~1 in 11M so
     * not asserted here. */
    ASSERT(seen[MINING_CLASS_M]);
    ASSERT(seen[MINING_CLASS_H]);
    ASSERT(seen[MINING_CLASS_T]);
    ASSERT(seen[MINING_CLASS_S]);
    ASSERT(seen[MINING_CLASS_F]);
    ASSERT(seen[MINING_CLASS_K]);
}

static void test_furnace_stops_at_full_rack_and_asks_for_frames(void);
TEST(test_refinery_deposits_named_ingot) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    ASSERT(w != NULL);
    world_reset(w);
    ASSERT(test_anchor_station_legacy_cargo(w, 0));
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w->npc_ships[i].active = false;
    player_init_ship(&w->players[0], w);
    actor_principal_t verified_actor = actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        &w->players[0], 0x42, &verified_actor));
    w->players[0].docked = false;
    /* Force a furnace at station 0 — already exists by default in
     * world_reset, but assert. */
    bool has_furnace = false;
    int furnace_idx = -1;
    for (int m = 0; m < w->stations[0].module_count; m++) {
        if (w->stations[0].modules[m].type == MODULE_FURNACE) {
            has_furnace = true;
            furnace_idx = m;
        }
    }
    ASSERT(has_furnace);

    /* Stop ring motion. Then mirror the smelt code's silo pick — the
     * closest module on an adjacent ring to the furnace, with current
     * ring offsets baked in. With Prospect's full hopper ring on
     * ring 2, several hoppers are within range; whichever is closest
     * becomes the silo end of the smelt beam. */
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        w->stations[0].arm_speed[arm] = 0.0f;
        w->stations[0].arm_rotation[arm] = 0.0f;
    }
    vec2 furnace_pos = module_world_pos_ring(&w->stations[0],
        w->stations[0].modules[furnace_idx].ring, w->stations[0].modules[furnace_idx].slot);
    int silo_idx = -1;
    {
        int fr = w->stations[0].modules[furnace_idx].ring;
        float best_d = 1e18f;
        int adj_rings[] = { fr + 1, fr - 1 };
        for (int ri = 0; ri < 2; ri++) {
            int adj = adj_rings[ri];
            if (adj < 1 || adj > STATION_NUM_RINGS) continue;
            for (int m2 = 0; m2 < w->stations[0].module_count; m2++) {
                if (w->stations[0].modules[m2].ring != adj) continue;
                vec2 mp2 = module_world_pos_ring(&w->stations[0], adj,
                                                  w->stations[0].modules[m2].slot);
                float dd = v2_dist_sq(furnace_pos, mp2);
                if (dd < best_d) { best_d = dd; silo_idx = m2; }
            }
        }
    }
    ASSERT(silo_idx >= 0);
    vec2 midpoint = station_smelt_cradle(&w->stations[0], furnace_idx, silo_idx);

    /* Spawn an S-tier ferrite fragment on the smelt midpoint, with an
     * arbitrary fracture_seed. */
    int slot = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) { slot = i; break; }
    }
    ASSERT(slot >= 0);
    asteroid_t *a = &w->asteroids[slot];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->ore = 10.0f;
    a->max_ore = 10.0f;
    a->radius = 6.0f;
    a->fracture_child = true;
    /* Seed values intentionally varied so the roll lands somewhere. */
    for (int i = 0; i < 32; i++) a->fracture_seed[i] = (uint8_t)(i * 17 + 3);
    a->grade = (uint8_t)MINING_GRADE_RATI;
    a->pos = midpoint;
    a->vel = v2(0, 0);
    a->last_fractured_by = 0;
    a->last_towed_by = 0;
    memcpy(a->last_towed_token, w->players[0].session_token,
           sizeof(a->last_towed_token));
    memcpy(a->last_fractured_token, w->players[0].session_token,
           sizeof(a->last_fractured_token));
    a->net_dirty = true;
    w->players[0].ship->pos = v2_add(midpoint, v2(100.0f, 0.0f));
    w->players[0].ship->vel = v2(0.0f, 0.0f);

    /* Run sim until smelt completes (smelt_progress accumulates ~0.5/s). */
    int initial_manifest = w->stations[0].manifest.count;
    int initial_frames = station_finished_count(&w->stations[0], COMMODITY_FRAME);
    int initial_frame_pod_units =
        test_count_exact_pod_units(w, COMMODITY_FRAME);
    ASSERT(initial_frame_pod_units > 0);
    float initial_bulk = station_inventory_amount(
        &w->stations[0], COMMODITY_FERRITE_INGOT);
    for (int i = 0; i < 600 && w->asteroids[slot].active; i++)
        world_sim_step(w, 1.0f / 120.0f);
    /* Asteroid should be consumed. */
    ASSERT(!w->asteroids[slot].active);
    ASSERT_EQ_FLOAT(station_inventory_amount(
                        &w->stations[0], COMMODITY_FERRITE_INGOT),
                    initial_bulk + 10.0f, 0.001f);
    ASSERT_EQ_INT(station_finished_count(&w->stations[0], COMMODITY_FRAME),
                  initial_frames);
    ASSERT_EQ_INT(test_count_exact_pod_units(w, COMMODITY_FRAME),
                  initial_frame_pod_units - 1);
    ASSERT_EQ_INT(w->stations[0].manifest.count, initial_manifest);
    ASSERT(test_count_exact_pod_units(w, COMMODITY_FERRITE_INGOT) >= 10);
    const cargo_pod_t *pod = test_first_exact_pod_with_units(
        w, COMMODITY_FERRITE_INGOT, 10);
    ASSERT(pod != NULL);
    bool any_named = false;
    for (uint16_t i = 0; i < pod->manifest_count; i++) {
        const cargo_unit_t *unit = &pod->manifest_units[i];
        ASSERT_EQ_INT(unit->kind, CARGO_KIND_INGOT);
        ASSERT_EQ_INT(unit->commodity, COMMODITY_FERRITE_INGOT);
        ASSERT_EQ_INT(unit->grade, MINING_GRADE_RATI);
        ASSERT_EQ_INT(unit->recipe_id, RECIPE_SMELT);
        /* origin_station is stamped at smelt time. */
        ASSERT_EQ_INT(unit->origin_station, 0);
        /* prefix_class always matches mining_pubkey_class(pub). */
        ASSERT_EQ_INT(unit->prefix_class, mining_pubkey_class(unit->pub));
        if ((ingot_prefix_t)unit->prefix_class != INGOT_PREFIX_ANONYMOUS) any_named = true;
    }
    ASSERT(memcmp(pod->manifest_units[0].parent_merkle,
                  pod->manifest_units[pod->manifest_count - 1].parent_merkle,
                  32) == 0);
    ASSERT(memcmp(pod->manifest_units[0].pub,
                  pod->manifest_units[pod->manifest_count - 1].pub,
                  32) != 0);
    /* The first non-anonymous unit gets a non-zero mined_block stamped
     * after the signal_channel post; anonymous units stay at 0. */
    if (any_named) {
        for (uint16_t i = 0; i < pod->manifest_count; i++) {
            const cargo_unit_t *unit = &pod->manifest_units[i];
            if ((ingot_prefix_t)unit->prefix_class != INGOT_PREFIX_ANONYMOUS) {
                ASSERT(unit->mined_block != 0);
                break;
            }
        }
    }

    /* Public strike labels come only from the finalized player pubkey.
     * The former session-token hash label is a bearer-token oracle even
     * though it does not print the token bytes directly. */
    char verified_label[8];
    char token_derived_label[8];
    uint8_t token_digest[32];
    mining_callsign_from_pubkey(verified_actor.id, verified_label);
    sha256_bytes(w->players[0].session_token,
                 sizeof(w->players[0].session_token), token_digest);
    mining_callsign_from_pubkey(token_digest, token_derived_label);
    ASSERT(strcmp(verified_label, token_derived_label) != 0);
    bool found_strike = false;
    for (int i = 0; i < w->signal_channel.count; i++) {
        const signal_channel_msg_t *message = signal_channel_at(w, i);
        if (!message ||
            strstr(message->text, "published RATi ore") == NULL) {
            continue;
        }
        found_strike = true;
        ASSERT(strstr(message->text, verified_label) != NULL);
        ASSERT(strstr(message->text, token_derived_label) == NULL);
    }
    ASSERT(found_strike);
}

TEST(test_furnace_smelting_accepts_beam_corridor_delivery) {
    WORLD_DECL;
    world_reset(&w);
    /* The furnace only takes ore it can finish, which needs a trusted
     * frame shell in station stock. */
    ASSERT(test_set_station_finished_units(
        &w.stations[0], COMMODITY_FRAME, 1));
    ASSERT(test_anchor_station_legacy_cargo(&w, 0));

    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        w.stations[0].arm_speed[arm] = 0.0f;
        w.stations[0].arm_rotation[arm] = 0.0f;
    }

    int furnace_idx = -1;
    int hopper_idx = -1;
    for (int m = 0; m < w.stations[0].module_count; m++) {
        station_module_t *f = &w.stations[0].modules[m];
        if (f->scaffold || f->type != MODULE_FURNACE) continue;
        if (module_instance_input_ore(f) != COMMODITY_FERRITE_ORE) continue;
        int ring = f->ring;
        vec2 furnace_pos = module_world_pos_ring(&w.stations[0], ring, f->slot);
        float best_d = 1e18f;
        int adj_rings[2] = { ring + 1, ring - 1 };
        for (int ri = 0; ri < 2; ri++) {
            int adj = adj_rings[ri];
            if (adj < 1 || adj > STATION_NUM_RINGS) continue;
            for (int h = 0; h < w.stations[0].module_count; h++) {
                station_module_t *hm = &w.stations[0].modules[h];
                if (hm->scaffold || hm->ring != adj) continue;
                if (hm->type != MODULE_HOPPER) continue;
                if ((commodity_t)hm->commodity != COMMODITY_FERRITE_ORE) continue;
                vec2 hp = module_world_pos_ring(&w.stations[0], adj, hm->slot);
                float d = v2_dist_sq(furnace_pos, hp);
                if (d < best_d) { best_d = d; furnace_idx = m; hopper_idx = h; }
            }
        }
    }
    ASSERT(furnace_idx >= 0);
    ASSERT(hopper_idx >= 0);

    vec2 furnace_pos = module_world_pos_ring(&w.stations[0],
        w.stations[0].modules[furnace_idx].ring, w.stations[0].modules[furnace_idx].slot);
    vec2 hopper_pos = module_world_pos_ring(&w.stations[0],
        w.stations[0].modules[hopper_idx].ring, w.stations[0].modules[hopper_idx].slot);
    vec2 midpoint = v2_scale(v2_add(furnace_pos, hopper_pos), 0.5f);
    vec2 beam_axis = v2_sub(hopper_pos, furnace_pos);
    vec2 tangent = v2_norm(v2_perp(beam_axis));
    vec2 delivery_pos = v2_add(midpoint, v2_scale(tangent, 120.0f));

    ASSERT(sqrtf(v2_dist_sq(delivery_pos, midpoint)) > 80.0f);
    ASSERT(v2_dist_sq(delivery_pos, furnace_pos) < HOPPER_PULL_RANGE * HOPPER_PULL_RANGE);
    ASSERT(v2_dist_sq(delivery_pos, hopper_pos) < HOPPER_PULL_RANGE * HOPPER_PULL_RANGE);

    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { frag = i; break; }
    }
    ASSERT(frag >= 0);

    asteroid_t *a = &w.asteroids[frag];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->ore = 4.0f;
    a->max_ore = 4.0f;
    a->radius = 6.0f;
    a->fracture_child = true;
    a->pos = delivery_pos;
    a->vel = v2(0.0f, 0.0f);

    step_furnace_smelting(&w, SIM_DT);
    ASSERT(a->smelt_progress > 0.0f);
    int tractor_count = 0;
    for (int i = 0; i < w.interactions.count; i++) {
        const sim_interaction_t *it = &w.interactions.items[i];
        if (it->type != SIM_INTERACTION_TRACTOR_BEAM ||
            it->visual != SIM_INTERACTION_VISUAL_STATION_FRAGMENT_TRACTOR ||
            it->source.type != SIM_INTERACTION_ENTITY_STATION_MODULE ||
            it->target.type != SIM_INTERACTION_ENTITY_ASTEROID ||
            it->target.index != frag) {
            continue;
        }
        vec2 emitter = v2(0.0f, 0.0f);
        ASSERT(station_module_tractor_emitter(
            &w, it->source.index, it->source.aux, a->pos, &emitter));
        ASSERT_EQ_FLOAT(it->source_pos.x, emitter.x, 0.001f);
        ASSERT_EQ_FLOAT(it->source_pos.y, emitter.y, 0.001f);
        tractor_count++;
    }
    ASSERT_EQ_INT(tractor_count, 2);
}

TEST(test_crystal_requires_two_distinct_furnace_passes) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        w.stations[2].arm_speed[arm] = 0.0f;
        w.stations[2].arm_rotation[arm] = 0.0f;
    }

    station_t *helios = &w.stations[2];
    int furnace_idx[2] = { -1, -1 };
    vec2 midpoint[2] = { {0.0f, 0.0f}, {0.0f, 0.0f} };
    int pair_count = 0;
    for (int m = 0; m < helios->module_count && pair_count < 2; m++) {
        station_module_t *f = &helios->modules[m];
        if (f->scaffold || f->type != MODULE_FURNACE) continue;
        if (module_instance_input_ore(f) != COMMODITY_CRYSTAL_ORE) continue;
        int ring = f->ring;
        vec2 furnace_pos = module_world_pos_ring(helios, ring, f->slot);
        int best_h = -1;
        float best_d = 1e18f;
        int adj_rings[2] = { ring + 1, ring - 1 };
        for (int ri = 0; ri < 2; ri++) {
            int adj = adj_rings[ri];
            if (adj < 1 || adj > STATION_NUM_RINGS) continue;
            for (int h = 0; h < helios->module_count; h++) {
                station_module_t *hm = &helios->modules[h];
                if (hm->scaffold || hm->ring != adj) continue;
                if (hm->type != MODULE_HOPPER) continue;
                if ((commodity_t)hm->commodity != COMMODITY_CRYSTAL_ORE) continue;
                vec2 hp = module_world_pos_ring(helios, adj, hm->slot);
                float d = v2_dist_sq(furnace_pos, hp);
                if (d < best_d) { best_d = d; best_h = h; }
            }
        }
        ASSERT(best_h >= 0);
        vec2 hopper_pos = module_world_pos_ring(helios,
            helios->modules[best_h].ring, helios->modules[best_h].slot);
        furnace_idx[pair_count] = m;
        midpoint[pair_count] = v2_scale(v2_add(furnace_pos, hopper_pos), 0.5f);
        pair_count++;
    }
    ASSERT_EQ_INT(pair_count, 2);
    ASSERT(station_can_smelt(helios, COMMODITY_CRYSTAL_ORE));
    ASSERT(station_finished_mint(helios, COMMODITY_FRAME, 1, NULL) == 1);
    ASSERT(test_anchor_station_legacy_cargo(&w, 2));

    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { frag = i; break; }
    }
    ASSERT(frag >= 0);

    asteroid_t *a = &w.asteroids[frag];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = COMMODITY_CRYSTAL_ORE;
    a->ore = 3.0f;
    a->max_ore = 3.0f;
    a->radius = 7.0f;
    a->fracture_child = true;
    a->grade = (uint8_t)MINING_GRADE_COMMON;
    a->pos = midpoint[0];

    int initial_manifest = helios->manifest.count;
    int initial_frames = station_finished_count(helios, COMMODITY_FRAME);
    int initial_pod_units =
        test_count_exact_pod_units(&w, COMMODITY_CRYSTAL_INGOT);
    for (int i = 0; i < 400 &&
                    a->active &&
                    a->crystal_stage != CRYSTAL_STAGE_INTERMEDIATE; i++) {
        step_furnace_smelting(&w, SIM_DT);
    }

    ASSERT(a->active);
    ASSERT_EQ_INT(a->crystal_stage, CRYSTAL_STAGE_INTERMEDIATE);
    ASSERT_EQ_INT(a->crystal_stage_station, 2);
    ASSERT_EQ_INT(a->crystal_stage_module, furnace_idx[0]);
    ASSERT_EQ_INT(helios->manifest.count, initial_manifest);

    a->pos = midpoint[1];
    a->vel = v2(0.0f, 0.0f);
    a->smelt_progress = 0.0f;
    for (int i = 0; i < 500 && w.asteroids[frag].active; i++) {
        step_furnace_smelting(&w, SIM_DT);
    }

    ASSERT(!w.asteroids[frag].active);
    ASSERT_EQ_INT(helios->manifest.count, initial_manifest - 1);
    ASSERT_EQ_INT(station_finished_count(helios, COMMODITY_FRAME),
                  initial_frames - 1);
    ASSERT(test_count_exact_pod_units(&w, COMMODITY_CRYSTAL_INGOT) >=
           initial_pod_units + 3);
    const cargo_pod_t *pod = test_first_exact_pod_with_units(
        &w, COMMODITY_CRYSTAL_INGOT, 3);
    ASSERT(pod != NULL);
    for (uint16_t i = 0; i < pod->manifest_count; i++) {
        ASSERT_EQ_INT(pod->manifest_units[i].commodity,
                      COMMODITY_CRYSTAL_INGOT);
    }
}

TEST(test_station_production_ejects_frame_pod) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    cargo_unit_t input = {0};
    cargo_unit_t expected_first = {0};
    int press_idx = -1;
    uint8_t fragment_a[32] = {0};

    fragment_a[31] = 0x11;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_RATI, fragment_a, 0, &input));
    ASSERT(hash_product(RECIPE_FRAME_BASIC, &input, 1, 0, &expected_first));
    ASSERT(test_anchor_smelt_unit(&w, 1, &input));
    ASSERT(station_manifest_push_with_chain(st, &input, NULL));
    ASSERT(station_finished_mint(st, COMMODITY_FRAME, 1, NULL) == 1);
    ASSERT(test_anchor_station_legacy_cargo(&w, 1));

    st->modules[press_idx].input_buffer = 1.0f;
    sim_step_station_production(&w, 1.0f);

    ASSERT_EQ_FLOAT(st->_inventory_cache[COMMODITY_FRAME], 0.0f, 0.001f);
    ASSERT_EQ_INT(st->manifest.count, 0);
    ASSERT_EQ_INT(manifest_find(&st->manifest, input.pub), -1);
    const cargo_pod_t *pod = test_first_exact_pod_with_units(
        &w, COMMODITY_FRAME, CELL_STRUTS_PER_INGOT);
    ASSERT(pod != NULL);
    ASSERT(memcmp(pod->manifest_units[0].pub, expected_first.pub, 32) == 0);
    ASSERT(memcmp(pod->manifest_units[0].parent_merkle,
                  expected_first.parent_merkle, 32) == 0);
    ASSERT_EQ_INT(pod->manifest_units[0].kind, CARGO_KIND_FRAME);
    ASSERT_EQ_INT(pod->manifest_units[0].commodity, COMMODITY_FRAME);
    ASSERT_EQ_INT(pod->manifest_units[0].grade, MINING_GRADE_RATI);
    ASSERT_EQ_INT(pod->manifest_units[0].recipe_id, RECIPE_FRAME_BASIC);
    ASSERT(pod->has_shell_frame);
    ASSERT_EQ_INT(pod->shell_frame.commodity, COMMODITY_FRAME);
    int output_hopper = station_find_output_hopper_for_module(
        st, &st->modules[press_idx]);
    ASSERT(output_hopper >= 0);
    ASSERT(cargo_pod_is_tractored_by_module(pod, 1, output_hopper));
    vec2 expected_vel = station_ring_point_velocity(
        st, st->modules[press_idx].ring, pod->pos);
    ASSERT_EQ_FLOAT(pod->vel.x, expected_vel.x, 0.001f);
    ASSERT_EQ_FLOAT(pod->vel.y, expected_vel.y, 0.001f);
}

TEST(test_station_production_fills_existing_frame_output_pod) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    cargo_unit_t inputs[2] = {{0}};
    int press_idx = -1;
    uint8_t fragment_a[32] = {0};
    uint8_t fragment_b[32] = {0};

    fragment_a[31] = 0x24;
    fragment_b[31] = 0x25;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_RATI,
                      fragment_a, 0, &inputs[0]));
    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_b, 0, &inputs[1]));
    ASSERT(test_anchor_smelt_unit(&w, 1, &inputs[0]));
    ASSERT(test_anchor_smelt_unit(&w, 1, &inputs[1]));
    ASSERT(station_manifest_push_with_chain(st, &inputs[0], NULL));
    ASSERT(station_manifest_push_with_chain(st, &inputs[1], NULL));

    int output_hopper = station_find_output_hopper_for_module(
        st, &st->modules[press_idx]);
    ASSERT(output_hopper >= 0);
    vec2 output_pos = module_world_pos_ring(
        st, st->modules[output_hopper].ring,
        st->modules[output_hopper].slot);
    int output_pod = test_spawn_frame_pod(&w, output_pos, 1);
    ASSERT(output_pod >= 0);
    ASSERT(test_anchor_pod_legacy_cargo(&w, 1, output_pod));
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, output_pod, 1, output_hopper));
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[output_pod], 1, output_hopper,
        &output_pos));
    w.cargo_pods[output_pod].pos = output_pos;
    w.cargo_pods[output_pod].vel = station_ring_point_velocity(
        st, st->modules[output_hopper].ring, output_pos);
    ASSERT(cargo_pod_module_tractor_arrived(
        &w, &w.cargo_pods[output_pod], 1, output_hopper));

    st->modules[press_idx].input_buffer = 2.0f;
    sim_step_station_production(&w, 2.0f);

    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FRAME),
                  1 + 2 * CELL_STRUTS_PER_INGOT);
    ASSERT_EQ_INT(w.cargo_pods[output_pod].manifest_count,
                  1 + 2 * CELL_STRUTS_PER_INGOT);
    ASSERT_EQ_INT(w.cargo_pods[output_pod].quantity,
                  1 + 2 * CELL_STRUTS_PER_INGOT);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[output_pod],
                                            1, output_hopper));
    ASSERT(test_first_exact_pod_with_units(&w, COMMODITY_FRAME, 1) == NULL);
}

TEST(test_station_production_consumes_loose_ingot_pod) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    cargo_unit_t input = {0};
    cargo_unit_t expected_first = {0};
    int press_idx = -1;
    uint8_t fragment_a[32] = {0};

    fragment_a[31] = 0x22;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_RARE,
                      fragment_a, 0, &input));
    ASSERT(test_anchor_smelt_unit(&w, 1, &input));
    ASSERT(hash_product(RECIPE_FRAME_BASIC, &input, 1, 0, &expected_first));
    ASSERT(station_finished_mint(st, COMMODITY_FRAME, 1, NULL) == 1);
    ASSERT(test_anchor_station_legacy_cargo(&w, 1));

    vec2 press_pos = module_world_pos_ring(
        st, st->modules[press_idx].ring, st->modules[press_idx].slot);
    int input_pod = spawn_cargo_pod_with_manifest(
        &w, v2_add(press_pos, v2(28.0f, 0.0f)), v2(0.0f, 0.0f),
        COMMODITY_FERRITE_INGOT, &input, 1, CARGO_POD_CARGO);
    ASSERT(input_pod >= 0);

    int ferrite_hopper = station_find_hopper_for(
        st, COMMODITY_FERRITE_INGOT);
    ASSERT(ferrite_hopper >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, input_pod, 1, ferrite_hopper));

    /* Ownership is not arrival: a pod assigned across the ring cannot be
     * consumed until the hopper's tractor has physically staged it. */
    sim_step_station_production(&w, 1.0f);
    ASSERT_EQ_INT(test_count_exact_pod_units(
                      &w, COMMODITY_FERRITE_INGOT), 1);

    const station_module_t *hopper = &st->modules[ferrite_hopper];
    vec2 hopper_pos = module_world_pos_ring(st, hopper->ring, hopper->slot);
    vec2 hopper_out = v2_norm(v2_sub(hopper_pos, st->pos));
    w.cargo_pods[input_pod].pos = v2_add(
        hopper_pos, v2_scale(hopper_out,
            STATION_MODULE_COL_RADIUS + w.cargo_pods[input_pod].radius + 8.0f));
    w.cargo_pods[input_pod].vel = station_ring_point_velocity(
        st, hopper->ring, w.cargo_pods[input_pod].pos);

    sim_step_station_production(&w, 1.0f);

    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT), 0);
    ASSERT_EQ_INT(st->manifest.count, 0);
    ASSERT_EQ_FLOAT(st->_inventory_cache[COMMODITY_FERRITE_INGOT], 0.0f, 0.001f);
    ASSERT_EQ_FLOAT(st->modules[press_idx].input_buffer, 0.0f, 0.001f);
    const cargo_pod_t *pod = test_first_exact_pod_with_units(
        &w, COMMODITY_FRAME, CELL_STRUTS_PER_INGOT);
    ASSERT(pod != NULL);
    ASSERT(memcmp(pod->manifest_units[0].pub, expected_first.pub, 32) == 0);
    ASSERT_EQ_INT(pod->manifest_units[0].kind, CARGO_KIND_FRAME);
    ASSERT_EQ_INT(pod->manifest_units[0].commodity, COMMODITY_FRAME);
    ASSERT_EQ_INT(pod->manifest_units[0].grade, MINING_GRADE_RARE);
    ASSERT_EQ_INT(pod->manifest_units[0].recipe_id, RECIPE_FRAME_BASIC);
    ASSERT(pod->has_shell_frame);
}

TEST(test_press_takes_hot_billet_over_shared_edge_only) {
    WORLD_DECL;
    for (int hot = 0; hot <= 1; hot++) {
        world_reset(&w);
        w.time = 20.0;
        memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
        station_t *st = &w.stations[1];
        manifest_clear(&st->manifest);
        memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
        int press = -1;
        int feed = station_find_hopper_for(st, COMMODITY_FERRITE_INGOT);
        for (int m = 0; m < st->module_count; m++)
            if (st->modules[m].type == MODULE_FRAME_PRESS) press = m;
        ASSERT(station_modules_adjacent(st, press, feed));
        station_module_t *hopper = &st->modules[feed];
        uint8_t slot = hopper->slot;
        hopper->slot = 3;
        ASSERT(!station_modules_adjacent(st, press, feed));

        cargo_unit_t input;
        ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_COMMON,
                          (const uint8_t[32]){98}, 0, &input));
        input.mined_block = hot ? 2200 : 200;
        ASSERT(test_anchor_smelt_unit(&w, 0, &input));
        vec2 start = module_world_pos_ring(st, hopper->ring, hopper->slot);
        int idx = spawn_cargo_pod_with_manifest(&w, start, v2(0,0),
            COMMODITY_FERRITE_INGOT, &input, 1, CARGO_POD_CARGO);
        ASSERT(idx >= 0);
        cargo_pod_t *pod = &w.cargo_pods[idx];
        cargo_pod_set_station_custody(pod, 1);
        ASSERT_EQ_INT(cargo_pod_hot_billet(pod, w.time), hot);
        ASSERT(world_cargo_pod_set_module_tractor(&w, idx, 1, feed));
        ASSERT(cargo_pod_module_tractor_anchor(&w, pod, 1, feed, &pod->pos));
        sim_step_station_production(&w, 1.0f);
        ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT), 1);
        ASSERT_EQ_FLOAT(st->modules[press].craft_progress, 0.0f, 0.0001f);

        hopper->slot = slot;
        pod->pos = module_world_pos_ring(st, hopper->ring, hopper->slot);
        ASSERT(cargo_pod_module_tractor_anchor(&w, pod, 1, feed, &pod->pos));
        sim_step_station_production(&w, 0.5f);
        ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT), 1 - hot);
        if (!hot) sim_step_station_production(&w, 0.5f);
        ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT), 0);
        const cargo_pod_t *frames = test_first_exact_pod_with_units(
            &w, COMMODITY_FRAME, CELL_STRUTS_PER_INGOT - 1);
        ASSERT(frames && frames->has_shell_frame);
        ASSERT(cargo_receipt_evaluate_physical_origin_at_station(
            &w, 1, &frames->manifest_units[0]).accepted);
    }
}

TEST(test_frame_press_self_packages_when_frame_shells_are_exhausted) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    cargo_unit_t input = {0};
    cargo_unit_t expected_shell = {0};
    int press_idx = -1;
    uint8_t fragment_pub[32] = {0};

    fragment_pub[31] = 0x26;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
        st->modules[m].craft_progress = 0.0f;
    }

    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_pub, 0, &input));
    ASSERT(test_anchor_smelt_unit(&w, 1, &input));
    ASSERT(hash_product(RECIPE_FRAME_BASIC, &input, 1,
                        CELL_STRUTS_PER_INGOT - 1, &expected_shell));

    int hopper_idx = station_find_hopper_for(
        st, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper_idx >= 0);
    const station_module_t *hopper = &st->modules[hopper_idx];
    vec2 hopper_pos = module_world_pos_ring(
        st, hopper->ring, hopper->slot);
    vec2 hopper_out = v2_norm(v2_sub(hopper_pos, st->pos));
    vec2 pod_pos = v2_add(
        hopper_pos, v2_scale(
            hopper_out, STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    int input_pod = spawn_cargo_pod_with_manifest(
        &w, pod_pos,
        station_ring_point_velocity(st, hopper->ring, pod_pos),
        COMMODITY_FERRITE_INGOT, &input, 1, CARGO_POD_CARGO);
    ASSERT(input_pod >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, input_pod, 1, hopper_idx));

    uint64_t events_before = st->chain_event_count;
    sim_step_station_production(&w, 1.0f);

    ASSERT_EQ_INT(test_count_exact_pod_units(
                      &w, COMMODITY_FERRITE_INGOT), 0);
    const cargo_pod_t *output = test_first_exact_pod_with_units(
        &w, COMMODITY_FRAME, CELL_STRUTS_PER_INGOT - 1);
    ASSERT(output != NULL);
    ASSERT(output->has_shell_frame);
    ASSERT(memcmp(output->shell_frame.pub,
                  expected_shell.pub, 32) == 0);
    ASSERT_EQ_INT(output->shell_frame.recipe_id, RECIPE_FRAME_BASIC);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FRAME),
                  CELL_STRUTS_PER_INGOT - 1);
    ASSERT_EQ_INT((int)st->chain_event_count,
                  (int)events_before + CELL_STRUTS_PER_INGOT);
}

TEST(test_frame_press_reuses_its_self_packaged_frame_pod) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    cargo_unit_t inputs[2] = {{0}};
    uint8_t fragments[2][32] = {{0}};
    int press_idx = -1;

    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);
    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    memset(st->_finished_residue, 0, sizeof(st->_finished_residue));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
        st->modules[m].craft_progress = 0.0f;
    }

    fragments[0][31] = 0x61;
    fragments[1][31] = 0x62;
    for (int i = 0; i < 2; i++) {
        ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT,
                          MINING_GRADE_FINE,
                          fragments[i], 0,
                          &inputs[i]));
        ASSERT(test_anchor_smelt_unit(&w, 1, &inputs[i]));
    }

    int input_hopper = station_find_hopper_for(
        st, COMMODITY_FERRITE_INGOT);
    ASSERT(input_hopper >= 0);
    const station_module_t *hopper = &st->modules[input_hopper];
    vec2 hopper_pos = module_world_pos_ring(
        st, hopper->ring, hopper->slot);
    vec2 hopper_out = v2_norm(v2_sub(hopper_pos, st->pos));
    vec2 input_pos = v2_add(
        hopper_pos, v2_scale(
            hopper_out, STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    int input_pod = spawn_cargo_pod_with_manifest(
        &w, input_pos,
        station_ring_point_velocity(st, hopper->ring, input_pos),
        COMMODITY_FERRITE_INGOT, inputs, 2, CARGO_POD_CARGO);
    ASSERT(input_pod >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, input_pod, 1, input_hopper));

    uint64_t events_before = st->chain_event_count;
    sim_step_station_production(&w, 1.0f);

    int output_idx = -1;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        if (cargo_pod_has_exact_manifest(
                &w.cargo_pods[i], COMMODITY_FRAME) &&
            w.cargo_pods[i].has_shell_frame) {
            output_idx = i;
            break;
        }
    }
    ASSERT(output_idx >= 0);
    ASSERT_EQ_INT(w.cargo_pods[output_idx].manifest_count,
                  CELL_STRUTS_PER_INGOT - 1);

    int output_hopper = station_find_output_hopper_for_module(
        st, &st->modules[press_idx]);
    ASSERT(output_hopper >= 0);
    w.cargo_pods[output_idx].pos = module_world_pos_ring(
        st, st->modules[output_hopper].ring,
        st->modules[output_hopper].slot);
    vec2 output_anchor = v2(0.0f, 0.0f);
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[output_idx], 1,
        output_hopper, &output_anchor));
    w.cargo_pods[output_idx].pos = output_anchor;
    w.cargo_pods[output_idx].vel = station_ring_point_velocity(
        st, st->modules[output_hopper].ring, output_anchor);

    sim_step_station_production(&w, 1.0f);

    ASSERT(!w.cargo_pods[input_pod].active);
    ASSERT(w.cargo_pods[output_idx].active);
    ASSERT(w.cargo_pods[output_idx].has_shell_frame);
    ASSERT_EQ_INT(w.cargo_pods[output_idx].manifest_count,
                  2 * CELL_STRUTS_PER_INGOT - 1);
    ASSERT_EQ_INT((int)st->chain_event_count,
                  (int)events_before + 2 * CELL_STRUTS_PER_INGOT);

    world_refresh_station_physical_inventories(&w);
    ASSERT_EQ_FLOAT(station_inventory_amount(st, COMMODITY_FRAME),
                    (float)(2 * CELL_STRUTS_PER_INGOT), 0.001f);
}

TEST(test_station_physical_stock_counts_payload_and_frame_shell) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    manifest_clear(&st->manifest);
    memset(st->_finished_residue, 0, sizeof(st->_finished_residue));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    int pod_idx = test_spawn_frame_pod(&w, st->pos, 3);
    ASSERT(pod_idx >= 0);
    cargo_unit_t shell = {0};
    const uint8_t shell_origin[8] = {
        'S','T','O','C','K','S','H','L'
    };
    ASSERT(hash_legacy_migrate_unit(
        shell_origin, COMMODITY_FRAME, 0, &shell));
    cargo_pod_set_shell_frame(&w.cargo_pods[pod_idx], &shell);
    cargo_pod_set_station_custody(&w.cargo_pods[pod_idx], 1);

    world_refresh_station_physical_inventories(&w);
    ASSERT_EQ_FLOAT(station_inventory_amount(st, COMMODITY_FRAME),
                    4.0f, 0.001f);
    /* Supply need counts only free frames: the shell is sealed into the
     * pod and cannot meet a frame need, though it still prices as stock. */
    station_supply_need_t need = station_supply_need_for(
        st, COMMODITY_FRAME);
    ASSERT_EQ_FLOAT(need.stock, 3.0f, 0.001f);
    ASSERT(station_sell_price(st, COMMODITY_FRAME) <
           st->base_price[COMMODITY_FRAME] * 2.0f);
}

TEST(test_station_physical_craft_append_failure_is_inert) {
    WORLD_DECL;
    const chain_log_test_fault_point_t faults[] = {
        CHAIN_LOG_TEST_FAULT_WRITE,
        CHAIN_LOG_TEST_FAULT_FLUSH,
    };
    for (int failure_case = 0; failure_case < 3; failure_case++) {
    if (failure_case > 0)
        chain_log_reset(&w.stations[1]);
    world_reset(&w);
    station_t *st = &w.stations[1];
    cargo_unit_t input = {0};
    uint8_t fragment_pub[32] = {0};
    int press_idx = -1;

    fragment_pub[31] = 0x91;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
        st->modules[m].craft_progress = 0.0f;
    }

    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_pub, 0, &input));
    ASSERT(test_anchor_smelt_unit(&w, 1, &input));
    ASSERT(station_finished_mint(st, COMMODITY_FRAME, 1, NULL) == 1);
    ASSERT(test_anchor_station_legacy_cargo(&w, 1));
    ASSERT_EQ_INT(st->manifest.count, 1);

    int hopper_idx = station_find_hopper_for(
        st, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper_idx >= 0);
    const station_module_t *hopper = &st->modules[hopper_idx];
    vec2 hopper_pos = module_world_pos_ring(
        st, hopper->ring, hopper->slot);
    vec2 hopper_out = v2_norm(v2_sub(hopper_pos, st->pos));
    vec2 pod_pos = v2_add(
        hopper_pos, v2_scale(
            hopper_out, STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    int input_pod = spawn_cargo_pod_with_manifest(
        &w, pod_pos, station_ring_point_velocity(
                         st, hopper->ring, pod_pos),
        COMMODITY_FERRITE_INGOT, &input, 1, CARGO_POD_CARGO);
    ASSERT(input_pod >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, input_pod, 1, hopper_idx));
    step_station_cargo_pod_tractors(&w, 0.0f);

    cargo_pod_t input_before = w.cargo_pods[input_pod];
    cargo_unit_t shell_before = st->manifest.units[0];
    uint16_t manifest_before = st->manifest.count;
    uint64_t events_before = st->chain_event_count;
    int frame_outputs_before =
        test_count_exact_pod_units(&w, COMMODITY_FRAME);
    st->modules[press_idx].craft_progress = 1.0f;

    if (failure_case < 2) {
        chain_log_test_fault_inject(
            faults[failure_case], CHAIN_EVT_CRAFT, 1);
    } else {
        st->chain_append_blocked = true;
    }
    sim_step_station_production(&w, 0.0f);
    chain_log_test_fault_clear();

    ASSERT(memcmp(&w.cargo_pods[input_pod], &input_before,
                  sizeof(input_before)) == 0);
    ASSERT_EQ_INT(st->manifest.count, manifest_before);
    ASSERT(memcmp(&st->manifest.units[0], &shell_before,
                  sizeof(shell_before)) == 0);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FRAME),
                  frame_outputs_before);
    ASSERT_EQ_INT((int)st->chain_event_count, (int)events_before);
    ASSERT_EQ_FLOAT(st->modules[press_idx].craft_progress,
                    1.0f, 0.001f);
    ASSERT(st->chain_append_blocked);
    }
}

TEST(test_kepler_snap_arms_and_ingot_approach) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    st->arm_rotation[0] = 0.7f;
    station_geom_t geom;
    station_build_geom(st, &geom);
    ASSERT_EQ_INT(geom.corridor_count, 3);
    ASSERT(geom.has_core);
    int open = 0, cells = 0;
    for (int m = 0; m < st->module_count; m++) {
        const station_module_t *mod = &st->modules[m];
        vec2 center = module_world_pos_ring(st, mod->ring, mod->slot);
        if (v2_len(v2_sub(center, st->pos)) < 100.0f) {
            ASSERT_EQ_FLOAT(v2_len(v2_sub(center, st->pos)), 80.0f, 0.1f);
            cells++;
        }
    }
    ASSERT_EQ_INT(cells, 6);
    int hopper = station_find_hopper_for(st, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper >= 0);
    vec2 pos = module_world_pos_ring(st, st->modules[hopper].ring, st->modules[hopper].slot);
    vec2 approach = v2_add(st->pos, v2_scale(v2_norm(v2_sub(pos, st->pos)), 150.0f));
    for (int arm = 0; arm < 3; arm++) {
        const geom_corridor_t *c = &geom.corridors[arm];
        vec2 axis = v2_sub(c->b, c->a);
        ASSERT_EQ_FLOAT(v2_len(axis), v2_len(v2_sub(geom.corridors[0].b, geom.corridors[0].a)), 0.1f);
        ASSERT(v2_len(v2_sub(approach, station_corridor_closest_point(c, approach))) > 60.0f);
        for (int b = 0; b < 3; b++) {
            vec2 p = station_yard_berth_position(st, arm, b);
            vec2 q = station_yard_berth_position(st, arm, (b + 1) % 3);
            ASSERT_EQ_FLOAT(v2_len(v2_sub(p, q)), 80.0f, 0.1f);
            if (station_yard_berth_open(st, arm, b)) open++;
        }
    }
    ASSERT_EQ_INT(open, 5);
}

TEST(test_frame_press_accepts_player_towed_ingot_pod_at_press) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    server_player_t *sp = &w.players[0];
    cargo_unit_t input = {0};
    int press_idx = -1;
    uint8_t fragment_a[32] = {0};

    fragment_a[31] = 0x26;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);

    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_a, 0, &input));
    ASSERT(test_anchor_smelt_unit(&w, 1, &input));

    vec2 press_pos = module_world_pos_ring(
        st, st->modules[press_idx].ring, st->modules[press_idx].slot);
    vec2 ferrite_hopper_pos = st->pos;
    ASSERT(test_hopper_pos_for(st, COMMODITY_FERRITE_INGOT,
                               &ferrite_hopper_pos));
    int ferrite_hopper = station_find_hopper_for(
        st, COMMODITY_FERRITE_INGOT);
    ASSERT(ferrite_hopper >= 0);
    ASSERT(station_modules_adjacent(st, press_idx, ferrite_hopper));

    int input_pod = spawn_cargo_pod_with_manifest(
        &w, v2_add(press_pos, v2(24.0f, 0.0f)), v2(0.0f, 0.0f),
        COMMODITY_FERRITE_INGOT, &input, 1, CARGO_POD_CARGO);
    ASSERT(input_pod >= 0);

    player_init_ship(sp, &w);
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = true;
    memset(sp->session_token, 0x26,
           sizeof(sp->session_token));
    ASSERT(world_cargo_pod_set_player_tractor(&w, input_pod, 0));

    step_station_cargo_pod_tractors(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[input_pod]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[input_pod],
                                            1, ferrite_hopper));
    ASSERT_EQ_FLOAT(st->modules[press_idx].active_pulse, 1.0f, 0.001f);
    vec2 hopper_out = v2_norm(v2_sub(ferrite_hopper_pos, st->pos));
    vec2 hopper_mouth = v2_add(ferrite_hopper_pos, v2_scale(
        hopper_out, STATION_MODULE_COL_RADIUS +
                    w.cargo_pods[input_pod].radius + 8.0f));
    vec2 to_hopper = v2_sub(hopper_mouth, w.cargo_pods[input_pod].pos);
    ASSERT(v2_dot(w.cargo_pods[input_pod].vel, to_hopper) > 0.0f);
}

TEST(test_kepler_frame_press_consumes_prospect_ingot_pod_after_intake) {
    WORLD_DECL;
    world_reset(&w);
    station_t *kepler = &w.stations[1];
    server_player_t *sp = &w.players[0];
    cargo_unit_t input = {0};
    cargo_unit_t second_input = {0};
    cargo_unit_t shell = {0};
    uint8_t fragment_a[32] = {0};
    uint8_t fragment_b[32] = {0};
    const uint8_t shell_origin[8] = {
        'P','R','O','S','P','O','D','1'
    };
    int press_idx = -1;
    int hopper_idx = station_find_hopper_for(
        kepler, COMMODITY_FERRITE_INGOT);

    fragment_a[31] = 0x29;
    for (int i = 0; i < kepler->module_count; i++) {
        if (kepler->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);
    ASSERT(hopper_idx >= 0);

    manifest_clear(&kepler->manifest);
    memset(kepler->_inventory_cache, 0,
           sizeof(kepler->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        kepler->modules[m].input_buffer = 0.0f;
        kepler->modules[m].output_buffer = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_a, 0, &input));
    ASSERT(test_anchor_smelt_unit(&w, 0, &input));
    ASSERT(hash_legacy_migrate_unit(
        shell_origin, COMMODITY_FRAME, 0, &shell));
    ASSERT(test_anchor_legacy_cargo_unit(&w, 0, &shell));

    /* Exercise the remote-hopper layout independently of the new adjacent
     * default. The test ingot is beside the press on the opposite berth. */
    kepler->modules[hopper_idx].slot = 7;
    kepler->arm_rotation[1] = 0.0f;
    kepler->arm_rotation[2] = PI_F;
    vec2 press_pos = module_world_pos_ring(
        kepler, kepler->modules[press_idx].ring,
        kepler->modules[press_idx].slot);
    vec2 hopper_pos = module_world_pos_ring(
        kepler, kepler->modules[hopper_idx].ring,
        kepler->modules[hopper_idx].slot);
    ASSERT(v2_dist_sq(press_pos, hopper_pos) >
           HOPPER_PULL_RANGE * HOPPER_PULL_RANGE);
    int input_pod = spawn_cargo_pod_with_manifest(
        &w, v2_add(press_pos, v2(24.0f, 0.0f)),
        v2(0.0f, 0.0f),
        COMMODITY_FERRITE_INGOT, &input, 1,
        CARGO_POD_CARGO);
    ASSERT(input_pod >= 0);
    cargo_pod_set_shell_frame(&w.cargo_pods[input_pod], &shell);

    player_init_ship(sp, &w);
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = true;
    memset(sp->session_token, 0x29,
           sizeof(sp->session_token));
    kepler->base_price[COMMODITY_FERRITE_INGOT] = 10.0f;
    float balance_before = ledger_balance(
        kepler, sp->session_token);
    float earned_before = sp->ship->stat_credits_earned;
    ASSERT(world_cargo_pod_set_player_tractor(
        &w, input_pod, 0));

    /* Player ownership and proximity are not enough. The foreign unit has no
     * station custody until the ordinary intake handoff below completes. */
    ASSERT_EQ_INT(test_count_exact_pod_units(
                      &w, COMMODITY_FERRITE_INGOT), 1);
    ASSERT_EQ_INT(cargo_pod_custody_station(
                      &w.cargo_pods[input_pod]), -1);

    step_station_cargo_pod_tractors(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(
                      &w.cargo_pods[input_pod]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(
        &w.cargo_pods[input_pod], 1, press_idx));
    ASSERT_EQ_INT(cargo_pod_custody_station(
                      &w.cargo_pods[input_pod]), 1);
    ASSERT(ledger_balance(kepler, sp->session_token) > balance_before);
    ASSERT(sp->ship->stat_credits_earned > earned_before);
    ASSERT(w.cargo_pods[input_pod].has_shell_frame);
    ASSERT(memcmp(w.cargo_pods[input_pod].shell_frame.pub,
                  shell.pub, 32) == 0);

    vec2 hold = v2(0.0f, 0.0f);
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[input_pod], 1,
        press_idx, &hold));
    w.cargo_pods[input_pod].pos = hold;
    w.cargo_pods[input_pod].vel = station_ring_point_velocity(
        kepler, kepler->modules[press_idx].ring, hold);
    kepler->modules[press_idx].craft_progress = 1.0f;

    sim_step_station_production(&w, 0.0f);

    ASSERT_EQ_INT(test_count_exact_pod_units(
                      &w, COMMODITY_FERRITE_INGOT), 0);
    const cargo_pod_t *frames = test_first_exact_pod_with_units(
        &w, COMMODITY_FRAME, CELL_STRUTS_PER_INGOT - 1);
    ASSERT(frames != NULL);
    ASSERT(frames->has_shell_frame);
    ASSERT_EQ_INT(frames->manifest_units[0].origin_station, 1);
    ASSERT_EQ_INT(frames->manifest_units[0].recipe_id,
                  RECIPE_FRAME_BASIC);

    /* Emptying the paid Prospect pod unfolds its carrier without laundering
     * Kepler's custody. That foreign-authored frame remains valid physical
     * stock and can package the next press batch. */
    ASSERT(w.cargo_pods[input_pod].active);
    ASSERT_EQ_INT(w.cargo_pods[input_pod].commodity, COMMODITY_FRAME);
    ASSERT_EQ_INT(w.cargo_pods[input_pod].manifest_count, 1);
    ASSERT(!w.cargo_pods[input_pod].has_shell_frame);
    ASSERT_EQ_INT(cargo_pod_custody_station(
                      &w.cargo_pods[input_pod]), 1);
    ASSERT(memcmp(w.cargo_pods[input_pod].manifest_units[0].pub,
                  shell.pub, 32) == 0);

    int first_output = (int)(frames - w.cargo_pods);
    ASSERT(first_output >= 0 && first_output < MAX_CARGO_PODS);
    ASSERT(world_cargo_pod_set_player_tractor(
        &w, first_output, 0));

    /* The unfolded carrier must finish its edge transfer before reuse. */
    int rack = station_find_hopper_for(kepler, COMMODITY_FRAME);
    ASSERT(rack >= 0 && station_modules_adjacent(kepler, press_idx, rack));
    step_station_cargo_pod_tractors(&w, SIM_DT);
    cargo_pod_t *carrier = &w.cargo_pods[input_pod];
    ASSERT(cargo_pod_is_tractored_by_module(carrier, 1, rack));
    ASSERT(cargo_pod_module_tractor_anchor(&w, carrier, 1, rack, &carrier->pos));
    carrier->vel = station_ring_point_velocity(kepler, kepler->modules[rack].ring, carrier->pos);
    ASSERT(cargo_pod_module_tractor_arrived(&w, carrier, 1, rack));

    fragment_b[31] = 0x2a;
    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_b, 0, &second_input));
    ASSERT(test_anchor_smelt_unit(&w, 1, &second_input));
    int second_pod = spawn_cargo_pod_with_manifest(
        &w, hold, station_ring_point_velocity(
                      kepler, kepler->modules[press_idx].ring, hold),
        COMMODITY_FERRITE_INGOT, &second_input, 1,
        CARGO_POD_CARGO);
    ASSERT(second_pod >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, second_pod, 1, press_idx));
    ASSERT(cargo_pod_module_tractor_arrived(&w, &w.cargo_pods[second_pod], 1, press_idx));
    kepler->modules[press_idx].craft_progress = 1.0f;

    sim_step_station_production(&w, 0.0f);

    ASSERT(!w.cargo_pods[input_pod].active);
    const cargo_pod_t *reused = test_first_exact_pod_with_units(
        &w, COMMODITY_FRAME, CELL_STRUTS_PER_INGOT);
    ASSERT(reused != NULL);
    ASSERT(reused->has_shell_frame);
    ASSERT(memcmp(reused->shell_frame.pub, shell.pub, 32) == 0);
    ASSERT_EQ_INT(cargo_pod_custody_station(reused), 1);
}

static void verify_tug_delivery(bool packed, bool sponsored) {
    WORLD_DECL;
    world_reset(&w);
    int tug = -1, dock = -1, press = -1;
    for (int n = 0; n < MAX_NPC_SHIPS; n++)
        if (w.npc_ships[n].active && w.npc_ships[n].home_station == 1 &&
            w.npc_ships[n].role == NPC_ROLE_TOW) tug = n;
    for (int m = 0; m < w.stations[0].module_count; m++)
        if (w.stations[0].modules[m].type == MODULE_DOCK) dock = m;
    for (int m = 0; m < w.stations[1].module_count; m++)
        if (w.stations[1].modules[m].type == MODULE_FRAME_PRESS) press = m;
    ASSERT(tug >= 0 && dock >= 0 && press >= 0);
    uint8_t wallet[32] = {41}, id[32] = {42}, signature[64] = {43};
    uint32_t lost_id = w.npc_ships[tug].ship_asset_id;
    if (sponsored) {
        w.npc_ships[tug].ship->hull = 0;
        step_npc_ships(&w, SIM_DT);
        const fly_purchase_t *purchase = world_fly_purchase_grant(&w, id, wallet, signature, 1);
        ASSERT(purchase != NULL);
        ship_asset_t *asset = world_ship_asset_by_id(&w, purchase->asset_id);
        ASSERT(asset && asset->operator_kind == SHIP_ASSET_OPERATOR_NPC);
        tug = asset->operator_slot;
        ASSERT(tug >= 0 && tug < MAX_NPC_SHIPS);
    }
    npc_ship_t *npc = &w.npc_ships[tug];
    cargo_unit_t ingots[2] = {0};
    cargo_unit_t shell = {0};
    int slots[2];
    for (int i = 0; i < 2; i++) {
        uint8_t fragment[32] = {0x64, (uint8_t)i};
        ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_COMMON,
                          fragment, 0, &ingots[i]));
        if (i == 1) ASSERT(test_anchor_smelt_unit(&w, 0, &ingots[i]));
        ASSERT(hash_legacy_migrate_unit((const uint8_t *)"OLDCRATE",
                                         COMMODITY_FRAME, (uint16_t)i, &shell));
        int slot = spawn_cargo_pod_with_manifest(
            &w, w.stations[0].pos, v2(0,0), COMMODITY_FERRITE_INGOT,
            &ingots[i], 1, CARGO_POD_CARGO);
        ASSERT(slot >= 0);
        slots[i] = slot;
        cargo_pod_t *pod = &w.cargo_pods[slot];
        if (packed) cargo_pod_set_shell_frame(pod, &shell);
        cargo_pod_set_station_custody(pod, 0);
        ASSERT(world_cargo_pod_set_module_tractor(&w, slot, 0, dock));
        ASSERT(cargo_pod_module_tractor_anchor(&w, pod, 0, dock, &pod->pos));
        pod->vel = station_ring_point_velocity(&w.stations[0], 1, pod->pos);
    }
    npc->ship->pos = w.cargo_pods[slots[1]].pos;
    if (sponsored) {
        w.fly_purchases[0].station = 0;
        w.tick = 0;
        step_npc_ships(&w, SIM_DT);
        ASSERT_EQ_INT(npc->dest_station, 1);
        ASSERT_EQ_INT(npc->ship->manifest.count, 0);
        w.fly_purchases[0].station = 1;
    }
    w.tick = 120;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->dest_station, 0);
    npc->state_timer = 0;
    step_npc_ships(&w, SIM_DT);
    ASSERT(w.cargo_pods[slots[0]].active);
    ASSERT(!w.cargo_pods[slots[1]].active);
    ASSERT_EQ_INT(npc->ship->manifest.count, packed ? 2 : 1);
    const char *save = sponsored ? "tug-sponsored.sav" : packed ? "tug-loaded.sav" : "tug-billet.sav";
    ASSERT(world_save(&w, TMP(save)));
    ASSERT(world_load(&w, TMP(save)));
    remove(TMP(save));
    ASSERT_EQ_INT(npc->ship->manifest.count, packed ? 2 : 1);
    ASSERT_EQ_INT(npc->dest_station, 1);
    if (sponsored) {
        ASSERT(world_fly_purchases_valid(&w));
        ASSERT(world_ship_asset_by_id(&w, lost_id)->destroyed);
        ship_asset_t *worker = world_ship_asset_by_id(&w, npc->ship_asset_id);
        ASSERT(worker && !memcmp(worker->owner_principal.id, wallet, sizeof(wallet)));
    }
    station_t *yard = &w.stations[1];
    station_module_t *m = &yard->modules[press];
    npc->ship->pos = module_world_pos_ring(yard, m->ring, m->slot);
    npc->state_timer = 0;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->ship->manifest.count, packed ? 2 : 1);
    int inlet = station_find_hopper_for(yard, COMMODITY_FERRITE_INGOT);
    ASSERT(station_modules_adjacent(yard, press, inlet));
    m = &yard->modules[inlet];
    vec2 center = module_world_pos_ring(yard, m->ring, m->slot);
    npc->ship->pos = v2_add(center, v2_scale(v2_norm(v2_sub(center, yard->pos)), 100.0f));
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->ship->manifest.count, 0);
    cargo_pod_t *delivered = &w.cargo_pods[slots[1]];
    ASSERT_EQ_INT(cargo_pod_custody_station(delivered), 1);
    ASSERT_EQ_INT(delivered->manifest_count, 1);
    ASSERT_EQ_INT(delivered->has_shell_frame, packed);
    ASSERT(memcmp(delivered->manifest_units, &ingots[1], sizeof(ingots[1])) == 0);
    if (packed) ASSERT(memcmp(&delivered->shell_frame, &shell, sizeof(shell)) == 0);
    ASSERT(cargo_pod_module_tractor_anchor(&w, delivered, 1, inlet, &delivered->pos));
    vec2 radial = v2_norm(v2_sub(center, yard->pos));
    ASSERT(fabsf(v2_cross(radial, v2_sub(delivered->pos, center))) < 0.01f);
    delivered->vel = station_ring_point_velocity(yard, m->ring, delivered->pos);
    uint64_t before = yard->chain_event_count;
    sim_step_station_production(&w, 1.0f);
    ASSERT_EQ_INT(yard->chain_event_count - before, CELL_STRUTS_PER_INGOT);
    ASSERT_EQ_INT(w.cargo_pods[slots[0]].quantity, 1);
}

TEST(test_sponsored_kepler_tug_replaces_lost_carrier_across_restart) {
    verify_tug_delivery(true, true);
}

TEST(test_kepler_tug_carries_verified_pod_across_restart) {
    verify_tug_delivery(true, false);
}

TEST(test_kepler_tug_carries_bare_billet_across_restart) {
    verify_tug_delivery(false, false);
}

static void make_corridor_stock(world_t *w, cargo_unit_t *frames) {
    station_t *yard = &w->stations[CORRIDOR_YARD];
    for (int i = 0; i < 3; i++) {
        cargo_unit_t ingot = {0};
        uint8_t fragment[32] = {0x9a, (uint8_t)i};
        ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_COMMON, fragment, 0, &ingot));
        ASSERT(test_anchor_smelt_unit(w, 0, &ingot));
        for (int j = 0; j < CELL_STRUTS_PER_INGOT; j++) {
            cargo_unit_t *frame = &frames[i * CELL_STRUTS_PER_INGOT + j];
            ASSERT(hash_product(RECIPE_FRAME_BASIC, &ingot, 1, (uint16_t)j, frame));
            frame->origin_station = CORRIDOR_YARD;
            chain_payload_craft_t craft = {0};
            ASSERT(chain_payload_craft_bind_output(&craft, &ingot, 1, frame));
            ASSERT(chain_log_emit(w, yard, CHAIN_EVT_CRAFT, &craft, sizeof(craft)) != 0);
        }
    }
}

static void check_corridor_hopper_sale(bool replace) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *pilot = test_prepare_undocked_tractor_player(&w, v2(0, 10600));
    actor_principal_t owner;
    ASSERT(test_make_verified_player_principal(pilot, 0x74, &owner));
    station_t *relay = &w.stations[SIGNAL_FIRST_OUTPOST_INDEX];
    w.station_count = SIGNAL_FIRST_OUTPOST_INDEX + 1;
    relay->signal_range = OUTPOST_SIGNAL_RANGE;
    relay->pos = v2(0, 9000);
    memcpy(relay->outpost_founder_pubkey, pilot->pubkey, 32);
    rebuild_signal_chain(&w);
    cargo_unit_t frames[12] = {0};
    make_corridor_stock(&w, frames);
    int slot = spawn_cargo_pod_with_manifest(&w, v2(0, 10540), v2(0, 0),
        COMMODITY_FRAME, frames, 2, CARGO_POD_CARGO);
    ASSERT(slot >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, slot, 0));
    w.tick = 119;
    world_sim_step(&w, SIM_DT);
    ASSERT(!memcmp(w.corridor_tows[slot].pilot, pilot->pubkey, 32));

    station_t *works = &w.stations[CORRIDOR_WORKS];
    int inlet = station_find_hopper_for(works, COMMODITY_FRAME);
    ASSERT(inlet >= 0);
    station_module_t *hopper = &works->modules[inlet];
    cargo_pod_t *pod = &w.cargo_pods[slot];
    if (replace) pod->manifest_units[1] = frames[3];
    pod->pos = module_world_pos_ring(works, hopper->ring, hopper->slot);
    pilot->ship->pos = v2_add(pod->pos, v2(0, 70));
    float earned = pilot->ship->stat_credits_earned;
    world_sim_step(&w, SIM_DT);
    ASSERT(pilot->ship->stat_credits_earned > earned);
    bool proved = false;
    for (int i = 0; i < w.events.count; i++) {
        const sim_event_t *ev = &w.events.events[i];
        if (ev->type == SIM_EVENT_OPERATOR_POST && ev->operator_post.phase == CORRIDOR_POD_PAID) {
            ASSERT(!sim_event_visible_to_recipient(ev, 1));
            proved = true;
        }
    }
    ASSERT(proved == !replace);
}

TEST(test_corridor_hopper_sale_requires_same_frames_at_crossing_and_payment) {
    check_corridor_hopper_sale(false);
}

TEST(test_corridor_hopper_sale_rejects_substituted_frame_for_story_credit) {
    check_corridor_hopper_sale(true);
}

static void check_helios_shuttle(bool fly, int stock) {
    int load = stock - 6;
    WORLD_DECL;
    world_reset(&w);
    station_t *yard = &w.stations[CORRIDOR_YARD];
    station_t *works = &w.stations[CORRIDOR_WORKS];
    int rack = station_find_hopper_for(yard, COMMODITY_FRAME);
    int inlet = station_find_hopper_for(works, COMMODITY_FRAME);
    int tug = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        const npc_ship_t *candidate = &w.npc_ships[i];
        if (candidate->active && candidate->home_station == CORRIDOR_WORKS &&
            candidate->role == NPC_ROLE_TOW) tug = i;
    }
    ASSERT(tug >= 0 && rack >= 0 && inlet >= 0);
    npc_ship_t *npc = &w.npc_ships[tug];
    /* Keep Prospect supplied while varying Kepler's physical stock. */
    ASSERT_EQ_INT(station_finished_mint(&w.stations[0], COMMODITY_FRAME, 6, NULL), 6);
    cargo_unit_t frames[12] = {0};
    make_corridor_stock(&w, frames);
    int slot = spawn_cargo_pod_with_manifest(&w, yard->pos, v2(0, 0),
        COMMODITY_FRAME, frames, stock, CARGO_POD_CARGO);
    ASSERT(slot >= 0);
    cargo_pod_t *pod = &w.cargo_pods[slot];
    cargo_pod_set_station_custody(pod, CORRIDOR_YARD);
    ASSERT(world_cargo_pod_set_module_tractor(&w, slot, CORRIDOR_YARD, rack));
    ASSERT(cargo_pod_module_tractor_anchor(&w, pod, CORRIDOR_YARD, rack, &pod->pos));
    pod->vel = station_ring_point_velocity(yard, yard->modules[rack].ring, pod->pos);
    world_refresh_station_physical_inventories(&w);
    w.events.count = 0;
    w.tick = 120;
    step_npc_ships(&w, SIM_DT);
    ASSERT(npc->state != NPC_STATE_TRAVEL_TO_DEST);
    station_t *relay = &w.stations[SIGNAL_FIRST_OUTPOST_INDEX];
    ASSERT(corridor_fix(w.stations, &relay->pos));
    relay->signal_range = OUTPOST_SIGNAL_RANGE;
    relay->signal_connected = true;
    ASSERT(corridor_open(w.stations));
    if (!load) {
        step_npc_ships(&w, SIM_DT);
        ASSERT(npc->state != NPC_STATE_TRAVEL_TO_DEST);
        ASSERT_EQ_INT(pod->manifest_count, 6);
        return;
    }
    pod->manifest_units[stock - 1].pub[0] ^= 1;
    step_npc_ships(&w, SIM_DT);
    ASSERT(npc->state != NPC_STATE_TRAVEL_TO_DEST);
    pod->manifest_units[stock - 1] = frames[stock - 1];
    ASSERT_EQ_FLOAT(station_inventory_amount(yard, COMMODITY_FRAME) -
                    yard->_physical_frame_shell_cache, (float)stock, 0.001f);
    for (int i = 6; i < stock; i++) {
        ASSERT(cargo_receipt_evaluate_physical_origin_at_station(
            &w, CORRIDOR_WORKS, &pod->manifest_units[i]).accepted);
    }
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->dest_station, CORRIDOR_YARD);
    ASSERT_EQ_INT(npc->ship->manifest.count, 0);

    if (fly) {
        /* Fixed ports, normal steering. Do not reposition the ship or
         * advance its loading timer by hand on either leg. */
        relay->pos = v2(0, 9000);
        relay->radius = 36;
        w.station_count = SIGNAL_FIRST_OUTPOST_INDEX + 1;
        rebuild_signal_chain(&w);
        bool arrived = false;
        for (int tick = 0; tick < 120 * 420 && !arrived; tick++) {
            w.events.count = 0;
            w.tick++;
            w.time = world_time_from_tick(w.tick);
            step_npc_ships(&w, SIM_DT);
            for (int i = 0; i < w.events.count; i++) {
                const sim_event_t *ev = &w.events.events[i];
                if (ev->type == SIM_EVENT_OPERATOR_POST &&
                    ev->operator_post.phase == CORRIDOR_ARRIVED &&
                    ev->operator_post.npc == tug) arrived = true;
            }
        }
        if (!arrived)
            fprintf(stderr, "Helios tug state=%d dest=%d pos=%.1f,%.1f loaded=%u crossed=%d active=%d\n",
                    npc->state, npc->dest_station, npc->ship->pos.x, npc->ship->pos.y,
                    (unsigned)npc->ship->manifest.count, npc->corridor_crossed, npc->active);
        ASSERT(arrived);
        ASSERT_EQ_INT(npc->ship->manifest.count, 0);
        return;
    }

    /* Stage the navigation waypoints. Only the normal NPC update may
     * move the cargo, certify the crossing or hand it to a hopper. */
    npc->ship->pos = pod->pos;
    npc->state_timer = 0;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->dest_station, CORRIDOR_WORKS);
    ASSERT_EQ_INT(pod->manifest_count, 6);
    ASSERT_EQ_INT(npc->ship->manifest.count, load);
    ASSERT(!memcmp(npc->ship->manifest.units, frames + 6, load * sizeof(frames[0])));
    npc->ship->pos = relay->pos;
    step_npc_ships(&w, SIM_DT);
    step_npc_ships(&w, SIM_DT);
    ASSERT(npc->corridor_crossed);
    station_module_t *m = &works->modules[inlet];
    vec2 center = module_world_pos_ring(works, m->ring, m->slot);
    vec2 berth = v2_add(center, v2_scale(v2_norm(v2_sub(center, works->pos)), 180.0f));
    npc->ship->pos = berth;
    npc->state_timer = 0;
    npc->ship->manifest.units[0].pub[0] ^= 1;
    step_npc_ships(&w, SIM_DT);
    ASSERT(npc->corridor_crossed);
    ASSERT_EQ_INT(npc->ship->manifest.count, load);
    npc->ship->manifest.units[0] = frames[6];
    npc->ship->pos = berth;
    npc->state_timer = 0;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->ship->manifest.count, 0);
    ASSERT(!npc->corridor_crossed);
    int delivered = 0;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *arrival = &w.cargo_pods[i];
        if (!arrival->active || cargo_pod_custody_station(arrival) != CORRIDOR_WORKS ||
            arrival->commodity != COMMODITY_FRAME) continue;
        ASSERT(cargo_pod_is_tractored_by_module(arrival, CORRIDOR_WORKS, inlet));
        ASSERT_EQ_INT(arrival->manifest_count, load);
        ASSERT(!memcmp(arrival->manifest_units, frames + 6, load * sizeof(frames[0])));
        delivered++;
    }
    ASSERT_EQ_INT(delivered, 1);
    const signal_channel_msg_t *report = signal_channel_at(&w, w.signal_channel.count - 1);
    ASSERT(report != NULL && report->sender_station == CORRIDOR_WORKS);
    char expected[64];
    snprintf(expected, sizeof(expected), "GULL-7 brought %d Kepler frame%s through",
             load, load == 1 ? "" : "s");
    ASSERT(strstr(report->text, expected) != NULL);
    float prior_price = station_buy_price(works, COMMODITY_FRAME);
    world_refresh_station_physical_inventories(&w);
    ASSERT(station_buy_price(works, COMMODITY_FRAME) < prior_price);
    int phase = CORRIDOR_DEPARTED;
    for (int i = 0; i < w.events.count; i++) {
        const sim_event_t *ev = &w.events.events[i];
        if (ev->type != SIM_EVENT_OPERATOR_POST) continue;
        ASSERT_EQ_INT(ev->operator_post.phase, phase);
        ASSERT_EQ_INT(ev->operator_post.npc, tug);
        ASSERT_EQ_INT(ev->operator_post.station, CORRIDOR_WORKS);
        ASSERT_EQ_INT(ev->operator_post.frames, load);
        phase++;
    }
    ASSERT_EQ_INT(phase, CORRIDOR_ARRIVED + 1);
    ASSERT_EQ_INT(w.gull.flights, 1);
}

TEST(test_helios_distress_requires_a_real_blocked_freight_run) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    memset(w.asteroids, 0, sizeof(w.asteroids));
    station_t *relay = &w.stations[SIGNAL_FIRST_OUTPOST_INDEX];
    relay->pos = v2(0, 9000);
    relay->signal_range = OUTPOST_SIGNAL_RANGE;
    relay->signal_connected = true;
    ASSERT(corridor_open(w.stations));
    int tug = -1;
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        npc_ship_t *candidate = &w.npc_ships[n];
        if (candidate->active && candidate->role == NPC_ROLE_TOW &&
            candidate->home_station == CORRIDOR_WORKS) tug = n;
    }
    ASSERT(tug >= 0);
    npc_ship_t *npc = &w.npc_ships[tug];
    npc->state = NPC_STATE_TRAVEL_TO_DEST;
    npc->dest_station = CORRIDOR_WORKS;
    npc->state_timer = 1.75f;
    npc->ship->vel = v2(0, 0);
    npc->ship->pos = v2(0, 10600);
    asteroid_t *rock = &w.asteroids[0];
    *rock = (asteroid_t){
        .active = true, .tier = ASTEROID_TIER_M, .radius = 40.0f,
        .hp = 100, .max_hp = 100, .pos = v2(0, 10690), .rock_pub = { 0x92 }
    };

    /* Empty, outbound and unverified freight must not call for a rescue. */
    generate_npc_distress_contracts(&w, 6.0f);
    ASSERT(!npc->rescue_contract_tag);
    cargo_unit_t frames[12] = {0};
    make_corridor_stock(&w, frames);
    ASSERT(ship_manifest_push_with_chain(npc->ship, &frames[0], NULL));
    npc->dest_station = CORRIDOR_YARD;
    generate_npc_distress_contracts(&w, 6.0f);
    ASSERT(!npc->rescue_contract_tag);
    npc->dest_station = CORRIDOR_WORKS;
    npc->ship->manifest.units[0].pub[0] ^= 1;
    generate_npc_distress_contracts(&w, 6.0f);
    ASSERT(!npc->rescue_contract_tag);
    npc->ship->manifest.units[0] = frames[0];
    npc->home_station = CORRIDOR_YARD;
    generate_npc_distress_contracts(&w, 6.0f);
    ASSERT(!npc->rescue_contract_tag);
    npc->home_station = CORRIDOR_WORKS;

    /* The yard exit and rocks off the flight line are not emergencies. */
    npc->ship->pos = w.stations[CORRIDOR_YARD].pos;
    rock->pos = v2_add(npc->ship->pos, v2(0, 90));
    generate_npc_distress_contracts(&w, 6.0f);
    ASSERT(!npc->rescue_contract_tag);
    npc->ship->pos = v2(0, 10600);
    rock->pos = v2(90, 10600);
    generate_npc_distress_contracts(&w, 6.0f);
    ASSERT(!npc->rescue_contract_tag);
    rock->active = false;
    generate_npc_distress_contracts(&w, 6.0f);
    ASSERT(!npc->rescue_contract_tag);

    /* A short burst of movement resets only the emergency countdown. */
    rock->active = true;
    rock->pos = v2(0, 10690);
    generate_npc_distress_contracts(&w, 5.0f);
    npc->ship->vel = v2(0, 25);
    generate_npc_distress_contracts(&w, 1.0f);
    npc->ship->vel = v2(0, 0);
    generate_npc_distress_contracts(&w, 5.0f);
    ASSERT(!npc->rescue_contract_tag);
    w.events.count = 0;
    generate_npc_distress_contracts(&w, 1.0f);
    ASSERT_EQ_INT(npc->rescue_contract_tag, 1);
    contract_t *call = &w.contracts[0];
    ASSERT(call->active && contract_ownership_is_open(call));
    ASSERT_EQ_INT(call->action, CONTRACT_FRACTURE);
    ASSERT_EQ_INT(call->station_index, CORRIDOR_WORKS);
    ASSERT_EQ_INT(call->rescue_tug_tag, tug + 1);
    ASSERT_EQ_INT(call->target_index, 0);
    ASSERT(!memcmp(call->target_pub, rock->rock_pub, sizeof(call->target_pub)));
    ASSERT_EQ_INT(w.events.count, 1);
    const sim_event_t *radio = &w.events.events[0];
    ASSERT_EQ_INT(radio->type, SIM_EVENT_OPERATOR_POST);
    ASSERT_EQ_INT(radio->operator_post.phase, CORRIDOR_DISTRESS);
    ASSERT_EQ_INT(radio->operator_post.npc, tug);
    ASSERT_EQ_INT(radio->operator_post.rescue_contract_tag, 1);
    ASSERT_EQ_INT(radio->operator_post.frames, 1);

    call->age = 59.5f;
    generate_npc_distress_contracts(&w, SIM_DT);
    ASSERT(call->age < 59.5f);
    generate_npc_distress_contracts(&w, 6.0f);
    ASSERT_EQ_INT(w.events.count, 1);
    ASSERT(!w.contracts[1].active);
    ASSERT_EQ_FLOAT(npc->state_timer, 1.75f, 0.001f);
    ASSERT_EQ_INT(npc->ship->manifest.count, 1);
    ASSERT(!memcmp(&npc->ship->manifest.units[0], &frames[0], sizeof(frames[0])));

    /* Recycling an asteroid slot cannot preserve a rescue pairing. */
    rock->rock_pub[0] ^= 1;
    generate_npc_distress_contracts(&w, SIM_DT);
    ASSERT(!npc->rescue_contract_tag && !call->rescue_tug_tag);
    ASSERT_EQ_INT(w.events.count, 1);

    /* A fresh call binds the replacement rock. Only its rescuer hears thanks. */
    call->active = false;
    generate_npc_distress_contracts(&w, 6.0f);
    ASSERT_EQ_INT(npc->rescue_contract_tag, 1);
    ASSERT_EQ_INT(call->rescue_tug_tag, tug + 1);
    server_player_t *pilot = &w.players[0];
    pilot->id = 0;
    player_init_ship(pilot, &w);
    pilot->docked = false;
    pilot->ship->pos = v2(0, 10570);
    actor_principal_t owner;
    ASSERT(test_make_verified_player_principal(pilot, 0x74, &owner));
    ASSERT(contract_ownership_try_claim_player(call, &w, pilot->id));
    corridor_on_fracture(&w, 0, -1);
    corridor_on_fracture(&w, 0, 1);
    ASSERT_EQ_INT(w.gull.rescues, 0);
    ASSERT(call->active && npc->rescue_contract_tag);

    /* The tug brakes under an effective cutting beam without touching
     * cargo or skipping ahead. A claim with no hit still permits flight. */
    nav_path_t *path = nav_npc_path(tug);
    *path = (nav_path_t){.age = 0.125f};
    npc->ship->vel = v2(10, 0);
    pilot->hover_asteroid = 0;
    pilot->beam_active = true;
    pilot->beam_hit = true;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_FLOAT(npc->input.thrust, -1.0f, 0.001f);
    ASSERT(v2_len_sq(npc->ship->vel) < 100.0f);
    ASSERT_EQ_FLOAT(path->age, 0.125f, 0.001f);
    ASSERT_EQ_INT(npc->ship->manifest.count, 1);
    ASSERT_EQ_INT(w.gull.rescues, 0);
    pilot->beam_hit = false;
    step_npc_ships(&w, SIM_DT);
    ASSERT(path->age != 0.125f);
    w.events.count = 0;
    fracture_asteroid(&w, 0, v2(0, 1), pilot->id);
    ASSERT(path->age > 5.0f);
    ASSERT_EQ_INT(w.gull.rescues, 1);
    ASSERT_EQ_INT(w.gull.count, 1);
    ASSERT(!memcmp(w.gull.pilots[0], pilot->pubkey, sizeof(pilot->pubkey)));
    int thanks = 0;
    for (int i = 0; i < w.events.count; i++) {
        const sim_event_t *ev = &w.events.events[i];
        if (ev->type != SIM_EVENT_OPERATOR_POST || ev->operator_post.phase != CORRIDOR_RESCUED)
            continue;
        ASSERT_EQ_INT(ev->player_id, pilot->id);
        ASSERT_EQ_INT(ev->operator_post.npc, tug);
        ASSERT(sim_event_visible_to_recipient(ev, pilot->id));
        ASSERT(!sim_event_visible_to_recipient(ev, 1));
        thanks++;
    }
    ASSERT_EQ_INT(thanks, 1);
}

TEST(test_helios_tug_delivers_verified_frames_across_relay) {
    check_helios_shuttle(false, 12);
}

TEST(test_helios_tug_flies_both_legs_without_waypoint_teleports) {
    check_helios_shuttle(true, 12);
}

/* Each stock level needs its own station history. The harness allocates
 * one directory per test, and each fixture issues the same press batches. */
TEST(test_helios_tug_waits_at_prospect_reserve) {
    check_helios_shuttle(false, 6);
}

TEST(test_helios_tug_takes_one_spare_frame) {
    check_helios_shuttle(false, 7);
}

TEST(test_helios_tug_takes_two_spare_frames) {
    check_helios_shuttle(false, 8);
}

TEST(test_frame_press_recovers_unclaimed_verified_ingots) {
    WORLD_DECL;
    world_reset(&w);
    test_world_clear_npcs(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = &w.stations[1];
    int press = -1;
    for (int m = 0; m < st->module_count; m++)
        if (st->modules[m].type == MODULE_FRAME_PRESS) press = m;
    ASSERT(press >= 0);
    int hopper = station_find_hopper_for(st, COMMODITY_FERRITE_INGOT);
    ASSERT(hopper >= 0);
    cargo_unit_t old_ingots[16] = {0};
    uint8_t fragment_id[32] = {0x27};
    for (int i = 0; i < 16; i++) {
        ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                          fragment_id, (uint16_t)i, &old_ingots[i]));
        chain_payload_smelt_t smelt = {0};
        memcpy(smelt.fragment_pub, fragment_id, 32);
        memcpy(smelt.ingot_pub, old_ingots[i].pub, 32);
        smelt.prefix_class = old_ingots[i].prefix_class;
        ASSERT(chain_log_emit(&w, &w.stations[0], CHAIN_EVT_SMELT,
                              &smelt, sizeof(smelt)) != 0);
    }
    cargo_unit_t old_frames[24] = {0};
    for (int i = 0; i < 16; i++) {
        ASSERT(hash_legacy_migrate_unit((const uint8_t *)"KEPLERv1",
                                        COMMODITY_FRAME, (uint16_t)i, &old_frames[i]));
        old_frames[i].origin_station = 1;
    }
    for (int i = 16; i < 24; i++) {
        cargo_unit_t *frame = &old_frames[i];
        ASSERT(hash_product(RECIPE_FRAME_BASIC, &old_ingots[14 + (i - 16) / 4],
                            1, (uint16_t)(i % 4), frame));
        frame->origin_station = 1;
        chain_payload_craft_t craft = {.recipe_id = RECIPE_FRAME_BASIC, .input_count = 1};
        memcpy(craft.input_pubs[0], old_ingots[14 + (i - 16) / 4].pub, 32);
        memcpy(craft.output_pub, frame->pub, 32);
        ASSERT(chain_log_emit(&w, st, CHAIN_EVT_CRAFT, &craft, sizeof(craft)) != 0);
    }
    vec2 press_pos = module_world_pos_ring(st, st->modules[press].ring, st->modules[press].slot);
    int stock = spawn_cargo_pod_with_manifest(&w, press_pos, v2(0, 0),
        COMMODITY_FRAME, old_frames, 24, CARGO_POD_CARGO);
    int stale = spawn_cargo_pod_with_manifest(&w, press_pos, v2(0, 0),
        COMMODITY_FERRITE_INGOT, old_ingots, 14, CARGO_POD_CARGO);
    ASSERT(stock >= 0 && stale >= 0);
    cargo_pod_set_station_custody(&w.cargo_pods[stock], 1);
    for (int i = 0; i < 2; i++) {
        int slot = i == 0 ? stock : stale;
        cargo_pod_t *pod = &w.cargo_pods[slot];
        ASSERT(world_cargo_pod_set_module_tractor(&w, slot, 1, press));
        ASSERT(cargo_pod_module_tractor_anchor(&w, pod, 1, press, &pod->pos));
        pod->vel = station_ring_point_velocity(st, st->modules[press].ring, pod->pos);
    }
    uint64_t before = st->chain_event_count;
    int ledger_before = st->ledger_count;
    for (int lane = 0; lane < 2; lane++) {
        int module = lane == 0 ? press : hopper;
        const station_module_t *receiver = &st->modules[module];
        vec2 center = module_world_pos_ring(st, receiver->ring, receiver->slot);
        cargo_unit_t ingots[2] = {0};
        for (int i = 0; i < 2; i++) {
            uint8_t fragment[32] = {0xb2, (uint8_t)lane, (uint8_t)i};
            ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                              fragment, 0, &ingots[i]));
            ASSERT(test_anchor_smelt_unit(&w, 0, &ingots[i]));
        }
        int slot = spawn_cargo_pod_with_manifest(
            &w, center, v2(0, 0), COMMODITY_FERRITE_INGOT, ingots, 2,
            CARGO_POD_CARGO);
        ASSERT(slot >= 0);
        cargo_pod_t *pod = &w.cargo_pods[slot];
        cargo_unit_t shell = {0};
        ASSERT(hash_legacy_migrate_unit((const uint8_t *)"PROSHELL",
                                        COMMODITY_FRAME, lane, &shell));
        cargo_pod_set_shell_frame(pod, &shell);
        ASSERT(world_cargo_pod_set_module_tractor(&w, slot, 1, module));
        vec2 hold;
        ASSERT(cargo_pod_module_tractor_anchor(&w, pod, 1, module, &hold));
        pod->pos = hold;
        pod->vel = station_ring_point_velocity(st, receiver->ring, hold);
        pod->manifest_units[0].pub[0] ^= 1;
        sim_step_station_production(&w, 1.0f);
        ASSERT_EQ_INT(cargo_pod_custody_station(pod), -1);
        ASSERT_EQ_INT(pod->quantity, 2);
        pod->manifest_units[0] = ingots[1];
        sim_step_station_production(&w, 1.0f);
        ASSERT_EQ_INT(cargo_pod_custody_station(pod), -1);
        pod->manifest_units[0] = ingots[0];
        pod->vel = v2(140, 0);
        sim_step_station_production(&w, 1.0f);
        ASSERT_EQ_INT(cargo_pod_custody_station(pod), -1);
        pod->vel = station_ring_point_velocity(st, receiver->ring, hold);
        cargo_pod_set_station_custody(pod, 0);
        sim_step_station_production(&w, 1.0f);
        ASSERT_EQ_INT(cargo_pod_custody_station(pod), 0);
        ASSERT_EQ_INT(pod->quantity, 2);
        cargo_pod_clear_station_custody(pod);
        pod->tow_owner_quarantine_record_id = 4;
        sim_step_station_production(&w, 1.0f);
        ASSERT_EQ_INT(cargo_pod_custody_station(pod), -1);
        pod->tow_owner_quarantine_record_id = 0;
        ASSERT(test_make_principal(ACTOR_PRINCIPAL_PLAYER, 0xb8,
                                   &pod->tow_owner_principal));
        sim_step_station_production(&w, 1.0f);
        ASSERT_EQ_INT(cargo_pod_custody_station(pod), -1);
        pod->tow_owner_principal = actor_principal_none();
        sim_step_station_production(&w, 0.0f);
        ASSERT_EQ_INT(cargo_pod_custody_station(pod), 1);
        ASSERT_EQ_INT(pod->quantity, 2);
        sim_step_station_production(&w, 1.0f);
        ASSERT_EQ_INT(station_module_flow_diag(st, press), STATION_FLOW_DIAG_RUNNING);
        ASSERT_EQ_INT(pod->quantity, 1);
        ASSERT_EQ_INT(pod->commodity, COMMODITY_FERRITE_INGOT);
        ASSERT(memcmp(pod->manifest_units[0].pub, ingots[0].pub, 32) == 0);
        ASSERT(memcmp(pod->shell_frame.pub, shell.pub, 32) == 0);
        sim_step_station_production(&w, 1.0f);
        ASSERT_EQ_INT(pod->commodity, COMMODITY_FRAME);
        ASSERT_EQ_INT(pod->quantity, 1);
        ASSERT(memcmp(pod->manifest_units[0].pub, shell.pub, 32) == 0);
        int produced = 0;
        for (int i = 0; i < MAX_CARGO_PODS; i++) {
            const cargo_pod_t *frames = &w.cargo_pods[i];
            if (i == stock || !cargo_pod_has_exact_manifest(frames, COMMODITY_FRAME) ||
                frames->manifest_units[0].origin_station != 1) continue;
            ASSERT(frames->has_shell_frame);
            ASSERT_EQ_INT(frames->shell_frame.recipe_id, RECIPE_FRAME_BASIC);
            produced += frames->quantity + 1;
        }
        ASSERT_EQ_INT(produced, (lane + 1) * 2 * CELL_STRUTS_PER_INGOT);
        ASSERT_EQ_INT(st->chain_event_count - before, produced);
        ASSERT_EQ_INT(cargo_pod_custody_station(&w.cargo_pods[stale]), -1);
        ASSERT_EQ_INT(w.cargo_pods[stale].quantity, 14);
        ASSERT_EQ_INT(w.cargo_pods[stock].quantity, 24);
        ASSERT(memcmp(w.cargo_pods[stock].manifest_units,
                      old_frames, sizeof(old_frames)) == 0);
        ASSERT_EQ_INT(st->ledger_count, ledger_before);
    }
}

TEST(test_station_hopper_accepts_player_towed_ingot_pod) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    server_player_t *sp = &w.players[0];
    cargo_unit_t input = {0};
    int press_idx = -1;
    uint8_t fragment_a[32] = {0};

    fragment_a[31] = 0x23;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_a, 0, &input));
    ASSERT(test_anchor_smelt_unit(&w, 1, &input));
    ASSERT(station_finished_mint(st, COMMODITY_FRAME, 1, NULL) == 1);
    ASSERT(test_anchor_station_legacy_cargo(&w, 1));

    vec2 ferrite_hopper_pos = st->pos;
    ASSERT(test_hopper_pos_for(st, COMMODITY_FERRITE_INGOT,
                               &ferrite_hopper_pos));
    vec2 hopper_out = v2_norm(v2_sub(ferrite_hopper_pos, st->pos));
    ferrite_hopper_pos = v2_add(ferrite_hopper_pos, v2_scale(
        hopper_out, STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    int input_pod = spawn_cargo_pod_with_manifest(
        &w, ferrite_hopper_pos, v2(0.0f, 0.0f),
        COMMODITY_FERRITE_INGOT, &input, 1, CARGO_POD_CARGO);
    ASSERT(input_pod >= 0);

    player_init_ship(sp, &w);
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = true;
    memset(sp->session_token, 0x23,
           sizeof(sp->session_token));
    ASSERT(world_cargo_pod_set_player_tractor(&w, input_pod, 0));

    sim_step_station_production(&w, 1.0f);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT), 0);
    ASSERT(test_first_exact_pod_with_units(
               &w, COMMODITY_FRAME, CELL_STRUTS_PER_INGOT) != NULL);
}

TEST(test_frame_press_consumes_dock_held_ingot_pod) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    cargo_unit_t input = {0};
    cargo_unit_t expected_first = {0};
    int dock_idx = test_first_dock_module_idx(st);
    int press_idx = -1;
    uint8_t fragment_a[32] = {0};

    fragment_a[31] = 0x27;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(dock_idx >= 0);
    ASSERT(press_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_a, 0, &input));
    ASSERT(test_anchor_smelt_unit(&w, 1, &input));
    ASSERT(hash_product(RECIPE_FRAME_BASIC, &input, 1, 0,
                        &expected_first));
    ASSERT(station_finished_mint(st, COMMODITY_FRAME, 1, NULL) == 1);
    ASSERT(test_anchor_station_legacy_cargo(&w, 1));

    vec2 dock_pos = module_world_pos_ring(
        st, st->modules[dock_idx].ring, st->modules[dock_idx].slot);
    vec2 press_pos = module_world_pos_ring(
        st, st->modules[press_idx].ring, st->modules[press_idx].slot);
    vec2 dock_lane = v2_scale(v2_add(dock_pos, press_pos), 0.5f);
    int input_pod = spawn_cargo_pod_with_manifest(
        &w, dock_lane, v2(0.0f, 0.0f),
        COMMODITY_FERRITE_INGOT, &input, 1, CARGO_POD_CARGO);
    ASSERT(input_pod >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, input_pod, 1, dock_idx));

    /* Dock custody is not production delivery. */
    sim_step_station_production(&w, 1.0f);
    ASSERT_EQ_INT(test_count_exact_pod_units(
                      &w, COMMODITY_FERRITE_INGOT), 1);

    int ferrite_hopper = station_find_hopper_for(
        st, COMMODITY_FERRITE_INGOT);
    ASSERT(ferrite_hopper >= 0);
    const station_module_t *hopper = &st->modules[ferrite_hopper];
    vec2 hopper_pos = module_world_pos_ring(st, hopper->ring, hopper->slot);
    vec2 hopper_out = v2_norm(v2_sub(hopper_pos, st->pos));
    w.cargo_pods[input_pod].pos = v2_add(hopper_pos, v2_scale(
        hopper_out, STATION_MODULE_COL_RADIUS +
                    w.cargo_pods[input_pod].radius + 8.0f));
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, input_pod, 1, ferrite_hopper));
    sim_step_station_production(&w, 1.0f);

    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT), 0);
    const cargo_pod_t *pod = test_first_exact_pod_with_units(
        &w, COMMODITY_FRAME, CELL_STRUTS_PER_INGOT);
    ASSERT(pod != NULL);
    ASSERT(memcmp(pod->manifest_units[0].pub, expected_first.pub, 32) == 0);
    int output_hopper = station_find_output_hopper_for_module(
        st, &st->modules[press_idx]);
    ASSERT(output_hopper >= 0);
    ASSERT(cargo_pod_is_tractored_by_module(pod, 1, output_hopper));
}

TEST(test_frame_press_reclaims_dock_held_frame_pod_as_output_crate) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    cargo_unit_t input = {0};
    int dock_idx = test_first_dock_module_idx(st);
    int press_idx = -1;
    uint8_t fragment_a[32] = {0};

    fragment_a[31] = 0x28;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(dock_idx >= 0);
    ASSERT(press_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_FINE,
                      fragment_a, 0, &input));
    ASSERT(test_anchor_smelt_unit(&w, 1, &input));
    ASSERT(station_manifest_push_with_chain(st, &input, NULL));
    st->modules[press_idx].input_buffer = 1.0f;

    vec2 dock_pos = module_world_pos_ring(
        st, st->modules[dock_idx].ring, st->modules[dock_idx].slot);
    vec2 press_pos = module_world_pos_ring(
        st, st->modules[press_idx].ring, st->modules[press_idx].slot);
    vec2 dock_lane = v2_scale(v2_add(dock_pos, press_pos), 0.5f);
    int frame_pod = test_spawn_frame_pod(&w, dock_lane, 1);
    ASSERT(frame_pod >= 0);
    ASSERT(test_anchor_pod_legacy_cargo(&w, 1, frame_pod));
    int output_hopper = station_find_output_hopper_for_module(
        st, &st->modules[press_idx]);
    ASSERT(output_hopper >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, frame_pod, 1, output_hopper));
    w.cargo_pods[frame_pod].pos = module_world_pos_ring(
        st, st->modules[output_hopper].ring,
        st->modules[output_hopper].slot);
    vec2 output_anchor = v2(0.0f, 0.0f);
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[frame_pod], 1,
        output_hopper, &output_anchor));
    w.cargo_pods[frame_pod].pos = output_anchor;

    sim_step_station_production(&w, 1.0f);

    ASSERT(w.cargo_pods[frame_pod].active);
    ASSERT_EQ_INT(w.cargo_pods[frame_pod].manifest_count,
                  1 + CELL_STRUTS_PER_INGOT);
    ASSERT_EQ_INT(w.cargo_pods[frame_pod].quantity,
                  1 + CELL_STRUTS_PER_INGOT);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[frame_pod],
                                            1, output_hopper));
    ASSERT_EQ_INT(st->manifest.count, 0);
}

TEST(test_kepler_frame_press_accepts_player_repositioned_local_frame_crate) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    server_player_t *sp = &w.players[0];
    int press_idx = -1;

    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);

    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    vec2 press_pos = module_world_pos_ring(
        st, st->modules[press_idx].ring, st->modules[press_idx].slot);
    int frame_pod = test_spawn_frame_pod(
        &w, v2_add(press_pos, v2(24.0f, 0.0f)), 1);
    ASSERT(frame_pod >= 0);
    w.cargo_pods[frame_pod].manifest_units[0].origin_station = 1;

    step_station_cargo_pod_tractors(&w, SIM_DT);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[frame_pod],
                                            1, press_idx));

    player_init_ship(sp, &w);
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = true;
    memset(sp->session_token, 0x24,
           sizeof(sp->session_token));
    sp->docked = false;
    sp->ship->pos = w.cargo_pods[frame_pod].pos;
    sp->ship->tractor_active = true;
    sp->input.tractor_hold = true;

    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], frame_pod);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[frame_pod]), 0);
    ASSERT(!cargo_pod_has_module_tractor(&w.cargo_pods[frame_pod]));

    w.cargo_pods[frame_pod].pos = press_pos;
    step_station_cargo_pod_tractors(&w, SIM_DT);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    sp->input.tractor_hold = false;
    sp->input.release_tow = true;
    world_sim_step(&w, SIM_DT);
    step_station_cargo_pod_tractors(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[frame_pod]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[frame_pod],
                                            1, press_idx));
}

TEST(test_furnace_accepts_player_towed_frame_shell_pod) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[0];
    server_player_t *sp = &w.players[0];
    int furnace_idx = -1;

    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FURNACE &&
            module_instance_input_ore(&st->modules[i]) == COMMODITY_FERRITE_ORE) {
            furnace_idx = i;
            break;
        }
    }
    ASSERT(furnace_idx >= 0);
    vec2 furnace_pos = module_world_pos_ring(
        st, st->modules[furnace_idx].ring,
        st->modules[furnace_idx].slot);
    int pod_idx = test_spawn_frame_pod(&w, furnace_pos, 1);
    ASSERT(pod_idx >= 0);

    player_init_ship(sp, &w);
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = true;
    memset(sp->session_token, 0x25,
           sizeof(sp->session_token));
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));

    step_station_cargo_pod_tractors(&w, 0.0f);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                            0, furnace_idx));
}

TEST(test_furnace_accepts_frame_shell_pod_near_smelt_beam) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[0];
    server_player_t *sp = &w.players[0];
    int furnace_idx = -1;
    int ore_hopper_idx = -1;

    for (int arm = 0; arm < MAX_ARMS; arm++) {
        st->arm_speed[arm] = 0.0f;
        st->arm_rotation[arm] = 0.0f;
    }
    for (int i = 0; i < st->module_count; i++) {
        const station_module_t *m = &st->modules[i];
        if (m->type == MODULE_FURNACE &&
            module_instance_input_ore(m) == COMMODITY_FERRITE_ORE) {
            furnace_idx = i;
        }
        if (m->type == MODULE_HOPPER &&
            (commodity_t)m->commodity == COMMODITY_FERRITE_ORE) {
            ore_hopper_idx = i;
        }
    }
    ASSERT(furnace_idx >= 0);
    ASSERT(ore_hopper_idx >= 0);

    vec2 furnace_pos = module_world_pos_ring(st,
        st->modules[furnace_idx].ring, st->modules[furnace_idx].slot);
    vec2 ore_hopper_pos = module_world_pos_ring(st,
        st->modules[ore_hopper_idx].ring, st->modules[ore_hopper_idx].slot);
    (void)ore_hopper_pos;

    int pod_idx = test_spawn_frame_pod(&w, furnace_pos, 1);
    ASSERT(pod_idx >= 0);
    player_init_ship(sp, &w);
    sp->id = 0;
    sp->connected = true;
    sp->session_ready = true;
    memset(sp->session_token, 0x27,
           sizeof(sp->session_token));
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));

    step_station_cargo_pod_tractors(&w, 0.0f);

    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                            0, furnace_idx));
}

TEST(test_frame_shell_pod_targets_furnace_frame_hopper_lane) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = test_reset_single_active_station(&w, 0);
    ASSERT(st != NULL);

    add_furnace_for(st, 2, 0, COMMODITY_FERRITE_INGOT);
    int furnace_idx = 0;
    add_hopper_for(st, 3, 0, COMMODITY_FERRITE_ORE);
    add_hopper_for(st, 3, 0, COMMODITY_FRAME);
    int frame_hopper_idx = 2;

    vec2 furnace_pos = module_world_pos_ring(st,
        st->modules[furnace_idx].ring, st->modules[furnace_idx].slot);
    vec2 ore_hopper_pos = module_world_pos_ring(st,
        st->modules[1].ring, st->modules[1].slot);
    vec2 smelt_lane = v2_scale(v2_add(furnace_pos, ore_hopper_pos), 0.5f);
    vec2 pod_start = v2_add(smelt_lane, v2(96.0f, 0.0f));
    int pod_idx = test_spawn_frame_pod(&w, pod_start, 1);
    ASSERT(pod_idx >= 0);
    step_station_cargo_pod_tractors(&w, SIM_DT);

    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                            0, frame_hopper_idx));
    vec2 frame_hopper_pos = module_world_pos_ring(
        st, st->modules[frame_hopper_idx].ring,
        st->modules[frame_hopper_idx].slot);
    vec2 frame_hopper_out = v2_norm(v2_sub(frame_hopper_pos, st->pos));
    vec2 frame_hopper_mouth = v2_add(frame_hopper_pos, v2_scale(
        frame_hopper_out, STATION_MODULE_COL_RADIUS +
                          w.cargo_pods[pod_idx].radius + 8.0f));
    vec2 to_frame_hopper = v2_sub(
        frame_hopper_mouth, w.cargo_pods[pod_idx].pos);
    ASSERT(v2_dot(w.cargo_pods[pod_idx].vel, to_frame_hopper) > 0.0f);
}

TEST(test_frame_pod_prefers_shipyard_serving_hopper_over_storage_twin) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = test_reset_single_active_station(&w, 0);
    ASSERT(st != NULL);

    add_module_at(st, MODULE_SHIPYARD, 2, 0);
    int shipyard_idx = 0;
    add_hopper_for(st, 3, 0, COMMODITY_FRAME);
    int serving_hopper_idx = 1;
    add_hopper_for(st, 3, 0, COMMODITY_FRAME);
    int storage_twin_idx = 2;

    vec2 shipyard_pos = module_world_pos_ring(st,
        st->modules[shipyard_idx].ring, st->modules[shipyard_idx].slot);
    vec2 hopper_pos = module_world_pos_ring(st,
        st->modules[serving_hopper_idx].ring,
        st->modules[serving_hopper_idx].slot);
    vec2 lane = v2_scale(v2_add(shipyard_pos, hopper_pos), 0.5f);
    int pod_idx = test_spawn_frame_pod(&w, lane, 1);
    ASSERT(pod_idx >= 0);
    step_station_cargo_pod_tractors(&w, 0.0f);

    ASSERT(!cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                             0, storage_twin_idx));
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                            0, serving_hopper_idx));
}

TEST(test_furnace_tractor_holds_frame_pod_outside_module) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    station_t *st = &w.stations[0];
    for (int a = 0; a < MAX_ARMS; a++) {
        st->arm_speed[a] = 0.0f;
        st->arm_omega[a] = 0.0f;
        st->arm_rotation[a] = 0.0f;
    }

    int furnace_idx = -1;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FURNACE &&
            module_instance_input_ore(&st->modules[i]) == COMMODITY_FERRITE_ORE) {
            furnace_idx = i;
            break;
        }
    }
    ASSERT(furnace_idx >= 0);

    vec2 furnace_pos = module_world_pos_ring(st,
        st->modules[furnace_idx].ring, st->modules[furnace_idx].slot);
    int pod_idx = test_spawn_frame_pod(&w, furnace_pos, 1);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, pod_idx, 0, furnace_idx));

    for (int i = 0; i < 180; i++)
        world_sim_step(&w, SIM_DT);

    ASSERT(w.cargo_pods[pod_idx].active);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[pod_idx],
                                            0, furnace_idx));
    vec2 separation = v2_sub(w.cargo_pods[pod_idx].pos, furnace_pos);
    float dist = v2_len(separation);
    float support = cargo_pod_support_radius(&w.cargo_pods[pod_idx],
                                             separation);
    ASSERT(dist >= STATION_MODULE_COL_RADIUS + support - 0.5f);
    vec2 outward = v2_norm(v2_sub(furnace_pos, st->pos));
    ASSERT(v2_dot(v2_sub(w.cargo_pods[pod_idx].pos, furnace_pos), outward) > 0.0f);

    for (int i = 0; i < 1200 &&
         !cargo_pod_module_tractor_arrived(&w, &w.cargo_pods[pod_idx], 0, furnace_idx); i++)
        world_sim_step(&w, SIM_DT);
    ASSERT(cargo_pod_module_tractor_arrived(&w, &w.cargo_pods[pod_idx], 0, furnace_idx));
    vec2 rack = station_refinery_berth_position(st, REFINERY_FRAME_BERTH);
    ASSERT(v2_dist_sq(w.cargo_pods[pod_idx].pos, rack) <= 48.0f * 48.0f);
}

TEST(test_station_production_ejects_laser_pod) {
    WORLD_DECL;
    world_reset(&w);
    /* LASER_FAB lives on Helios (st[2]) under the minimal layout —
     * Kepler is shipyard + frame press only. */
    station_t *st = &w.stations[2];
    cargo_unit_t inputs[3] = {{0}};
    cargo_unit_t expected = {0};
    int laser_idx = -1;
    uint8_t fragment_cr[32] = {0};
    uint8_t frame_pub[32] = {0};

    fragment_cr[31] = 0x33;
    frame_pub[31] = 0x44;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_LASER_FAB) {
            laser_idx = i;
            break;
        }
    }
    ASSERT(laser_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    ASSERT(hash_ingot(COMMODITY_CRYSTAL_INGOT, MINING_GRADE_RARE,
                      fragment_cr, 0, &inputs[0]));
    inputs[1].kind = (uint8_t)CARGO_KIND_FRAME;
    inputs[1].commodity = (uint8_t)COMMODITY_FRAME;
    inputs[1].grade = (uint8_t)MINING_GRADE_FINE;
    inputs[1].quantity = 1;
    inputs[1].recipe_id = (uint16_t)RECIPE_LEGACY_MIGRATE;
    memcpy(inputs[1].pub, frame_pub, sizeof(frame_pub));
    inputs[2] = inputs[1];
    inputs[2].pub[30] = 0x55;
    inputs[2].pub[31] = 0x66;
    ASSERT(hash_product(RECIPE_LASER_BASIC, inputs, 2, 0, &expected));
    ASSERT(test_anchor_smelt_unit(&w, 2, &inputs[0]));
    ASSERT(station_manifest_push_with_chain(st, &inputs[0], NULL));
    ASSERT(station_manifest_push_with_chain(st, &inputs[1], NULL));
    /* Product pods are physical cargo too: a third frame is consumed as the
     * pod shell, separately from the frame consumed by the laser recipe. */
    ASSERT(station_manifest_push_with_chain(st, &inputs[2], NULL));
    ASSERT(test_anchor_station_legacy_cargo(&w, 2));

    st->modules[laser_idx].input_buffer = 1.0f;
    sim_step_station_production(&w, 2.0f);

    ASSERT_EQ_FLOAT(st->_inventory_cache[COMMODITY_LASER_MODULE], 0.0f, 0.001f);
    ASSERT_EQ_FLOAT(st->_inventory_cache[COMMODITY_FRAME], 0.0f, 0.001f);
    ASSERT_EQ_INT(st->manifest.count, 0);
    ASSERT_EQ_INT(manifest_find(&st->manifest, inputs[0].pub), -1);
    ASSERT_EQ_INT(manifest_find(&st->manifest, inputs[1].pub), -1);
    const cargo_pod_t *pod = test_first_exact_pod_with_units(
        &w, COMMODITY_LASER_MODULE, 1);
    ASSERT(pod != NULL);
    ASSERT(memcmp(pod->manifest_units[0].pub, expected.pub, 32) == 0);
    ASSERT(memcmp(pod->manifest_units[0].parent_merkle,
                  expected.parent_merkle, 32) == 0);
    ASSERT_EQ_INT(pod->manifest_units[0].kind, CARGO_KIND_LASER);
    ASSERT_EQ_INT(pod->manifest_units[0].commodity, COMMODITY_LASER_MODULE);
    ASSERT_EQ_INT(pod->manifest_units[0].grade, MINING_GRADE_FINE);
    ASSERT_EQ_INT(pod->manifest_units[0].recipe_id, RECIPE_LASER_BASIC);
    ASSERT(pod->has_shell_frame);
    ASSERT_EQ_INT(pod->shell_frame.commodity, COMMODITY_FRAME);
    int output_hopper = station_find_output_hopper_for_module(
        st, &st->modules[laser_idx]);
    ASSERT(output_hopper >= 0);
    ASSERT(cargo_pod_is_tractored_by_module(pod, 2, output_hopper));
}

TEST(test_station_production_fills_existing_laser_output_pod) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[2];
    cargo_unit_t inputs[2] = {{0}};
    int laser_idx = -1;
    uint8_t fragment_cr[32] = {0};
    uint8_t frame_pub[32] = {0};

    fragment_cr[31] = 0x35;
    frame_pub[31] = 0x45;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_LASER_FAB) {
            laser_idx = i;
            break;
        }
    }
    ASSERT(laser_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    ASSERT(hash_ingot(COMMODITY_CRYSTAL_INGOT, MINING_GRADE_RARE,
                      fragment_cr, 0, &inputs[0]));
    inputs[1].kind = (uint8_t)CARGO_KIND_FRAME;
    inputs[1].commodity = (uint8_t)COMMODITY_FRAME;
    inputs[1].grade = (uint8_t)MINING_GRADE_FINE;
    inputs[1].quantity = 1;
    inputs[1].recipe_id = (uint16_t)RECIPE_LEGACY_MIGRATE;
    memcpy(inputs[1].pub, frame_pub, sizeof(frame_pub));
    ASSERT(test_anchor_smelt_unit(&w, 2, &inputs[0]));
    ASSERT(station_manifest_push_with_chain(st, &inputs[0], NULL));
    ASSERT(station_manifest_push_with_chain(st, &inputs[1], NULL));
    ASSERT(test_anchor_station_legacy_cargo(&w, 2));

    int output_hopper = station_find_output_hopper_for_module(
        st, &st->modules[laser_idx]);
    ASSERT(output_hopper >= 0);
    vec2 laser_pos = module_world_pos_ring(
        st, st->modules[output_hopper].ring,
        st->modules[output_hopper].slot);
    int output_pod = test_spawn_exact_pod(
        &w, laser_pos, COMMODITY_LASER_MODULE, 1);
    ASSERT(output_pod >= 0);
    ASSERT(test_anchor_pod_legacy_cargo(&w, 2, output_pod));
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, output_pod, 2, output_hopper));
    ASSERT(cargo_pod_module_tractor_anchor(
        &w, &w.cargo_pods[output_pod], 2, output_hopper,
        &laser_pos));
    w.cargo_pods[output_pod].pos = laser_pos;
    w.cargo_pods[output_pod].vel = station_ring_point_velocity(
        st, st->modules[output_hopper].ring, laser_pos);
    ASSERT(cargo_pod_module_tractor_arrived(
        &w, &w.cargo_pods[output_pod], 2, output_hopper));

    st->modules[laser_idx].input_buffer = 1.0f;
    sim_step_station_production(&w, 2.0f);

    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_LASER_MODULE), 2);
    ASSERT_EQ_INT(w.cargo_pods[output_pod].manifest_count, 2);
    ASSERT_EQ_INT(w.cargo_pods[output_pod].quantity, 2);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[output_pod],
                                            2, output_hopper));
    ASSERT(test_first_exact_pod_with_units(&w, COMMODITY_LASER_MODULE, 1) == NULL);
}

TEST(test_engine_fab_consumes_frame_pod_and_both_ingot_pods) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[2];
    int engine_idx = -1;
    for (int i = 0; i < st->module_count; i++) {
        if (!st->modules[i].scaffold &&
            st->modules[i].type == MODULE_ENGINE_FAB) {
            engine_idx = i;
            break;
        }
    }
    ASSERT(engine_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
        st->modules[m].craft_progress = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    const commodity_t inputs[3] = {
        COMMODITY_FRAME,
        COMMODITY_CUPRITE_INGOT,
        COMMODITY_CRYSTAL_INGOT,
    };
    int pods[3] = {-1, -1, -1};
    cargo_unit_t recipe_inputs[3] = {{0}};
    for (int input = 0; input < 3; input++) {
        int hopper = station_find_hopper_for(st, inputs[input]);
        ASSERT(hopper >= 0);
        vec2 pos = module_world_pos_ring(
            st, st->modules[hopper].ring, st->modules[hopper].slot);
        uint16_t count = inputs[input] == COMMODITY_FRAME ? 2u : 1u;
        pods[input] = test_spawn_exact_pod(&w, pos, inputs[input], count);
        ASSERT(pods[input] >= 0);
        ASSERT(test_anchor_pod_legacy_cargo(&w, 2, pods[input]));
        recipe_inputs[input] =
            w.cargo_pods[pods[input]].manifest_units[count - 1u];
        ASSERT(world_cargo_pod_set_module_tractor(
            &w, pods[input], 2, hopper));
        ASSERT(cargo_pod_module_tractor_anchor(
            &w, &w.cargo_pods[pods[input]], 2, hopper, &pos));
        w.cargo_pods[pods[input]].pos = pos;
        w.cargo_pods[pods[input]].vel = station_ring_point_velocity(
            st, st->modules[hopper].ring, pos);
        ASSERT(cargo_pod_module_tractor_arrived(
            &w, &w.cargo_pods[pods[input]], 2, hopper));
    }

    cargo_unit_t expected = {0};
    ASSERT(hash_product(
        RECIPE_ENGINE_BASIC, recipe_inputs, 3, 0, &expected));
    step_station_cargo_pod_tractors(&w, 0.0f);
    for (int input = 0; input < 3; input++) {
        ASSERT(cargo_pod_is_tractored_by_module(
            &w.cargo_pods[pods[input]], 2, engine_idx));
        vec2 engine_anchor = {0};
        ASSERT(cargo_pod_module_tractor_anchor(
            &w, &w.cargo_pods[pods[input]], 2, engine_idx,
            &engine_anchor));
        w.cargo_pods[pods[input]].pos = engine_anchor;
        w.cargo_pods[pods[input]].vel = station_ring_point_velocity(
            st, st->modules[engine_idx].ring, engine_anchor);
        ASSERT(cargo_pod_module_tractor_arrived(
            &w, &w.cargo_pods[pods[input]], 2, engine_idx));
    }
    sim_step_station_production(&w, 2.0f);
    const cargo_pod_t *output = test_first_exact_pod_with_units(
        &w, COMMODITY_ENGINE_MODULE, 1);

    ASSERT(output != NULL);
    for (int input = 0; input < 3; input++)
        ASSERT(!w.cargo_pods[pods[input]].active);
    ASSERT(output->has_shell_frame);
    ASSERT_EQ_INT(output->shell_frame.commodity, COMMODITY_FRAME);
    ASSERT_EQ_INT(output->manifest_units[0].kind, CARGO_KIND_ENGINE);
    ASSERT_EQ_INT(output->manifest_units[0].recipe_id,
                  RECIPE_ENGINE_BASIC);
    ASSERT(memcmp(output->manifest_units[0].pub,
                  expected.pub, sizeof(expected.pub)) == 0);
    ASSERT(memcmp(output->manifest_units[0].parent_merkle,
                  expected.parent_merkle,
                  sizeof(expected.parent_merkle)) == 0);
    int output_hopper = station_find_output_hopper_for_module(
        st, &st->modules[engine_idx]);
    ASSERT(output_hopper >= 0);
    ASSERT(cargo_pod_is_tractored_by_module(
        output, 2, output_hopper));
}

/* Manifest-as-truth invariant: production refuses to mint orphan
 * frames. With no FE_INGOT manifest entry to consume, station_manifest_
 * craft_product fails and the float increment is reverted. This is the
 * inverse of the old legacy-path test (which asserted that the float
 * path kept producing without manifest); that behavior is the bug class
 * the manifest-as-truth refactor closes. */
TEST(test_station_production_without_manifest_inputs_refuses_to_mint) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[1];
    int press_idx = -1;

    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FRAME_PRESS) {
            press_idx = i;
            break;
        }
    }
    ASSERT(press_idx >= 0);

    manifest_clear(&st->manifest);
    memset(st->_inventory_cache, 0, sizeof(st->_inventory_cache));
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
        st->modules[m].input_buffer = 0.0f;
        st->modules[m].output_buffer = 0.0f;
    }

    st->modules[press_idx].input_buffer = 2.0f;
    sim_step_station_production(&w, 1.0f);

    /* Float reverted by E1 fix: no manifest input → no manifest output
     * → no orphan float either. */
    ASSERT_EQ_FLOAT(st->_inventory_cache[COMMODITY_FRAME], 0.0f, 0.001f);
    ASSERT_EQ_INT(st->manifest.count, 0);
}

TEST(test_world_sim_step_events_emitted) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    ASSERT(w.players[0].docked);
    /* Launch should emit LAUNCH event */
    w.players[0].input.interact = true;
    world_sim_step(&w, 1.0f / 120.0f);
    bool found_launch = false;
    for (int i = 0; i < w.events.count; i++) {
        if (w.events.events[i].type == SIM_EVENT_LAUNCH) found_launch = true;
    }
    ASSERT(found_launch);
}

TEST(test_miner_and_tug_spawn_clear_of_compact_modules) {
    WORLD_DECL;
    world_reset(&w);
    bool seen[2] = {false};
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        const npc_ship_t *npc = &w.npc_ships[i];
        if (!npc->active || npc->home_station < 0 || npc->home_station > 1) continue;
        const station_t *st = &w.stations[npc->home_station];
        vec2 pos = npc->ship->pos;
        float r = ship_hull_def(npc->ship)->ship_radius;
        ASSERT(v2_len(v2_sub(pos, st->pos)) > st->radius + r);
        for (int j = 0; j < st->module_count; j++) {
            const station_module_t *m = &st->modules[j];
            vec2 center = module_world_pos_ring(st, m->ring, m->slot);
            ASSERT(v2_len(v2_sub(pos, center)) > STATION_MODULE_COL_RADIUS + r);
        }
        vec2 exit = v2_add(pos, v2_scale(ship_forward(npc->ship->angle), 90.0f));
        ASSERT(nav_station_segment_clear(&w, pos, exit, r));
        seen[npc->home_station] = true;
    }
    ASSERT(seen[0] && seen[1]);
}

TEST(test_world_sim_step_npc_miners_work) {
    WORLD_DECL;
    world_reset(&w);
    /* Run for 5 seconds of sim time */
    for (int i = 0; i < 600; i++)
        world_sim_step(&w, 1.0f / 120.0f);
    /* At least one miner should have left docked state */
    bool any_traveling = false;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].role == NPC_ROLE_MINER &&
            w.npc_ships[i].state != NPC_STATE_DOCKED) {
            any_traveling = true;
        }
    }
    ASSERT(any_traveling);
}

TEST(test_embedded_neural_checkpoint_drives_npc_worker) {
    ASSERT(test_load_embedded_flight_brain());

    WORLD_DECL;
    world_reset(&w);

    int npc_idx = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_MINER) {
            npc_idx = i;
            break;
        }
    }
    ASSERT(npc_idx >= 0);

    int ast_idx = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (w.asteroids[i].active && w.asteroids[i].tier != ASTEROID_TIER_S) {
            ast_idx = i;
            break;
        }
    }
    ASSERT(ast_idx >= 0);

    npc_ship_t *npc = &w.npc_ships[npc_idx];
    npc->brain_mode = SERVER_BRAIN_MODE_NEURAL_FLIGHT;
    npc->state = NPC_STATE_TRAVEL_TO_ASTEROID;
    npc->state_timer = 0.0f;
    npc->target_asteroid = ast_idx;
    npc->ship->pos = v2_add(w.asteroids[ast_idx].pos, v2(-900.0f, -80.0f));
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = 0.0f;
    npc->ship->hull = ship_max_hull(npc->ship);
    rebuild_characters_from_npcs(&w);

    uint64_t before_inferences = signal_brain_inference_count();
    vec2 before_pos = npc->ship->pos;
    step_npc_ships(&w, SIM_DT);

    npc = &w.npc_ships[npc_idx];
    ASSERT(signal_brain_inference_count() > before_inferences);
    ASSERT(fabsf(npc->input.turn) > 0.0f || fabsf(npc->input.thrust) > 0.0f);
    ASSERT(v2_dist_sq(npc->ship->pos, before_pos) > 0.0001f);
}

TEST(test_holographic_npc_bootstrap_gate_blocks_forward_thrust) {
    WORLD_DECL;
    world_reset(&w);
    signal_brain_holographic_init();

    npc_ship_t *npc = &w.npc_ships[0];
    ASSERT(test_world_npc_slot_reset(&w, 0));

    station_t *st = &w.stations[0];
    ASSERT(station_exists(st));
    npc->active = true;
    npc->role = NPC_ROLE_MINER;
    npc->state = NPC_STATE_TRAVEL_TO_ASTEROID;
    npc->brain_mode = SERVER_BRAIN_MODE_HOLOGRAPHIC;
    npc->home_station = 0;
    npc->dest_station = 0;
    npc->target_asteroid = 0;
    npc->ship->hull_class = HULL_CLASS_NPC_MINER;
    npc->ship->hull = ship_max_hull(npc->ship);
    npc->ship->pos = v2(st->pos.x - st->radius - 80.0f, st->pos.y);
    npc->ship->vel = v2(80.0f, 0.0f);
    npc->ship->angle = 0.0f;
    hnn_memory_init(&npc->hnn_mem);

    w.asteroids[0].active = true;
    w.asteroids[0].pos = v2(npc->ship->pos.x + 1200.0f, npc->ship->pos.y);
    w.asteroids[0].radius = 80.0f;

    signal_brain_hnn_confidence_metrics_t before =
        signal_brain_hnn_confidence_metrics();
    signal_brain_drive_npc(&w, npc, SIM_DT);
    signal_brain_hnn_confidence_metrics_t after_bootstrap =
        signal_brain_hnn_confidence_metrics();

    ASSERT_EQ_INT(npc->hnn_mem.experience_count, 1);
    ASSERT_EQ_INT(signal_brain_holographic_npc_holonet_active_count(&w, npc), 1);
    ASSERT(npc->input.thrust <= 0.0f);
    ASSERT(!npc->thrusting);
    ASSERT(after_bootstrap.bootstrap_teacher_decisions ==
           before.bootstrap_teacher_decisions + 1);
    ASSERT(after_bootstrap.selected_teacher_decisions ==
           before.selected_teacher_decisions + 1);

    signal_brain_drive_npc(&w, npc, SIM_DT);
    signal_brain_hnn_confidence_metrics_t after_gate =
        signal_brain_hnn_confidence_metrics();
    ASSERT(after_gate.evaluated_decisions ==
           after_bootstrap.evaluated_decisions + 1);
    ASSERT(after_gate.selected_hnn_decisions +
               after_gate.selected_teacher_decisions ==
           after_bootstrap.selected_hnn_decisions +
               after_bootstrap.selected_teacher_decisions + 1);
}

TEST(test_world_network_writes_persist) {
    /* Simulate: world_sim_step runs, then network callback overwrites asteroid,
     * next world_sim_step should see the overwritten state */
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    world_sim_step(&w, 1.0f / 120.0f);
    /* Simulate network overwrite of asteroid 0 */
    w.asteroids[0].active = true;
    w.asteroids[0].hp = 999.0f;
    w.asteroids[0].pos = v2(100.0f, 100.0f);
    world_sim_step(&w, 1.0f / 120.0f);
    /* HP should still be near 999 (only drag/dynamics, no mining) */
    ASSERT(w.asteroids[0].hp > 990.0f);
    ASSERT(w.asteroids[0].active);
}

TEST(test_scenario_full_mining_cycle) {
    /* Test the physical ore flow: create S fragment → tow → deposit at hopper → earn credits */
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].session_ready = true;
    memset(w.players[0].session_token, 0x42, 8);  /* test token */

    /* Create a collectible S-tier fragment directly */
    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { frag = i; break; }
    }
    ASSERT(frag >= 0);
    w.asteroids[frag].active = true;
    w.asteroids[frag].tier = ASTEROID_TIER_S;
    w.asteroids[frag].radius = 8.0f;
    w.asteroids[frag].hp = 1.0f;
    w.asteroids[frag].max_hp = 1.0f;
    w.asteroids[frag].ore = 15.0f;
    w.asteroids[frag].max_ore = 15.0f;
    w.asteroids[frag].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[frag].fracture_child = true;
    w.asteroids[frag].pos = v2(5000.0f, 5000.0f);
    w.asteroids[frag].vel = v2(0.0f, 0.0f);

    ASSERT(world_asteroid_set_player_tractor(&w, frag, 0));

    /* Find the furnace and the smelt-beam silo. The smelt code picks
     * the closest module on an adjacent ring (with current offsets
     * baked in), so mirror that here rather than hard-coding a slot. */
    int furnace_idx = -1, silo_idx = -1;
    for (int m = 0; m < w.stations[0].module_count; m++) {
        if (w.stations[0].modules[m].type == MODULE_FURNACE && !w.stations[0].modules[m].scaffold) {
            furnace_idx = m; break;
        }
    }
    ASSERT(furnace_idx >= 0);
    float start_credits = ledger_balance(&w.stations[0], w.players[0].session_token);

    /* Clear station ore inventory */
    for (int i = 0; i < COMMODITY_RAW_ORE_COUNT; i++)
        w.stations[0]._inventory_cache[i] = 0.0f;

    /* Stop rotation, then mirror the smelt code's silo pick (closest
     * adjacent-ring module to the furnace). */
    for (int a = 0; a < MAX_ARMS; a++) {
        w.stations[0].arm_speed[a] = 0.0f;
        w.stations[0].arm_rotation[a] = 0.0f;
    }
    vec2 furnace_pos = module_world_pos_ring(&w.stations[0],
        w.stations[0].modules[furnace_idx].ring, w.stations[0].modules[furnace_idx].slot);
    {
        int fr = w.stations[0].modules[furnace_idx].ring;
        float best_d = 1e18f;
        int adj_rings[] = { fr + 1, fr - 1 };
        for (int ri = 0; ri < 2; ri++) {
            int adj = adj_rings[ri];
            if (adj < 1 || adj > STATION_NUM_RINGS) continue;
            for (int m2 = 0; m2 < w.stations[0].module_count; m2++) {
                if (w.stations[0].modules[m2].ring != adj) continue;
                vec2 mp2 = module_world_pos_ring(&w.stations[0], adj,
                                                  w.stations[0].modules[m2].slot);
                float dd = v2_dist_sq(furnace_pos, mp2);
                if (dd < best_d) { best_d = dd; silo_idx = m2; }
            }
        }
    }
    ASSERT(silo_idx >= 0);
    vec2 midpoint = station_smelt_cradle(&w.stations[0], furnace_idx, silo_idx);
    ASSERT(station_buy_price(&w.stations[0], COMMODITY_FERRITE_ORE) > 0.0f);
    w.asteroids[frag].pos = midpoint;
    w.asteroids[frag].vel = v2(0.0f, 0.0f);
    w.asteroids[frag].last_fractured_by = 0;
    w.asteroids[frag].last_towed_by = 0;
    /* Credit attribution is strictly token-based now (H1) — mirror what
     * live tow code does at game_sim.c:1343 by stamping the tow/fracture
     * tokens to match the towing player's session. */
    memcpy(w.asteroids[frag].last_towed_token,
           w.players[0].session_token, sizeof(w.asteroids[frag].last_towed_token));
    memcpy(w.asteroids[frag].last_fractured_token,
           w.players[0].session_token, sizeof(w.asteroids[frag].last_fractured_token));
    w.players[0].ship->pos = v2_add(midpoint, v2(100.0f, 0.0f));
    w.players[0].ship->vel = v2(0.0f, 0.0f);
    ASSERT(station_finished_mint(&w.stations[0], COMMODITY_FRAME, 1, NULL) == 1);
    ASSERT(test_anchor_station_legacy_cargo(&w, 0));
    /* Run enough steps for smelt_progress to reach 1.0 (~2 seconds at 120Hz) */
    for (int i = 0; i < 300; i++) world_sim_step(&w, SIM_DT);

    /* Fragment should be consumed */
    ASSERT(w.players[0].ship->towed_count == 0);

    /* Credits are in the station ledger — check balance directly */
    ASSERT(ledger_balance(&w.stations[0], w.players[0].session_token) > start_credits);
}

/* Phase 1-3 manifest-first invariant:
 *   Across every station, connected ship, and loose cargo pod, no pub
 *   appears twice. Runs a smelt + a dock delivery + a buyback through
 *   the normal sim code paths. */
TEST(test_manifest_conservation_across_transactions) {
    WORLD_DECL;
    world_reset(&w);
    w.players[0].session_ready = true;
    memset(w.players[0].session_token, 0x33, 8);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;

    /* Smelt one fragment to populate a loose manifest-bearing cargo pod. */
    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        if (!w.asteroids[i].active) { frag = i; break; }
    ASSERT(frag >= 0);
    w.asteroids[frag] = (asteroid_t){0};
    w.asteroids[frag].active = true;
    w.asteroids[frag].tier = ASTEROID_TIER_S;
    w.asteroids[frag].radius = 8.0f;
    w.asteroids[frag].hp = 1.0f;
    w.asteroids[frag].max_hp = 1.0f;
    w.asteroids[frag].ore = 3.0f;       /* 3 whole units -> 3 pod entries */
    w.asteroids[frag].max_ore = 3.0f;
    w.asteroids[frag].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[frag].fracture_child = true;
    w.asteroids[frag].grade = MINING_GRADE_COMMON;
    ASSERT(world_asteroid_set_player_tractor(&w, frag, 0));
    memcpy(w.asteroids[frag].last_towed_token,
           w.players[0].session_token, sizeof(w.asteroids[frag].last_towed_token));
    memcpy(w.asteroids[frag].last_fractured_token,
           w.players[0].session_token, sizeof(w.asteroids[frag].last_fractured_token));
    /* Place fragment between furnace and silo on station 0. Mirror
     * the smelt code's silo pick (closest module on adjacent ring). */
    int furnace_idx = -1, silo_idx = -1;
    for (int m = 0; m < w.stations[0].module_count; m++) {
        if (w.stations[0].modules[m].type == MODULE_FURNACE) { furnace_idx = m; break; }
    }
    ASSERT(furnace_idx >= 0);
    for (int a = 0; a < MAX_ARMS; a++) {
        w.stations[0].arm_speed[a] = 0.0f;
        w.stations[0].arm_rotation[a] = 0.0f;
    }
    vec2 fpos = module_world_pos_ring(&w.stations[0],
        w.stations[0].modules[furnace_idx].ring, w.stations[0].modules[furnace_idx].slot);
    {
        int fr = w.stations[0].modules[furnace_idx].ring;
        float best_d = 1e18f;
        int adj_rings[] = { fr + 1, fr - 1 };
        for (int ri = 0; ri < 2; ri++) {
            int adj = adj_rings[ri];
            if (adj < 1 || adj > STATION_NUM_RINGS) continue;
            for (int m2 = 0; m2 < w.stations[0].module_count; m2++) {
                if (w.stations[0].modules[m2].ring != adj) continue;
                vec2 mp2 = module_world_pos_ring(&w.stations[0], adj,
                                                  w.stations[0].modules[m2].slot);
                float dd = v2_dist_sq(fpos, mp2);
                if (dd < best_d) { best_d = dd; silo_idx = m2; }
            }
        }
    }
    ASSERT(silo_idx >= 0);
    w.asteroids[frag].pos = station_smelt_cradle(&w.stations[0], furnace_idx, silo_idx);
    ASSERT(station_finished_mint(&w.stations[0], COMMODITY_FRAME, 1, NULL) == 1);
    ASSERT(test_anchor_station_legacy_cargo(&w, 0));
    for (int i = 0; i < 400; i++) world_sim_step(&w, SIM_DT);

    /* Post-smelt: a loose pod should carry 3 COMMON ferrite ingots. */
    const cargo_pod_t *pod = test_first_exact_pod_with_units(
        &w, COMMODITY_FERRITE_INGOT, 3);
    ASSERT(pod != NULL);

    /* Invariant sweep: no pub repeats anywhere. */
    static uint8_t seen_pubs[64][32]; int seen_n = 0;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w.stations[s];
        if (!st->manifest.units) continue;
        for (uint16_t i = 0; i < st->manifest.count; i++) {
            for (int k = 0; k < seen_n; k++) {
                ASSERT(memcmp(seen_pubs[k], st->manifest.units[i].pub, 32) != 0);
            }
            if (seen_n < (int)(sizeof(seen_pubs) / sizeof(seen_pubs[0]))) {
                memcpy(seen_pubs[seen_n++], st->manifest.units[i].pub, 32);
            }
        }
    }
    for (int p = 0; p < MAX_PLAYERS; p++) {
        const ship_t *ship = w.players[p].ship;
        if (!ship->manifest.units) continue;
        for (uint16_t i = 0; i < ship->manifest.count; i++) {
            for (int k = 0; k < seen_n; k++) {
                ASSERT(memcmp(seen_pubs[k], ship->manifest.units[i].pub, 32) != 0);
            }
            if (seen_n < (int)(sizeof(seen_pubs) / sizeof(seen_pubs[0]))) {
                memcpy(seen_pubs[seen_n++], ship->manifest.units[i].pub, 32);
            }
        }
    }
    for (int c = 0; c < MAX_CARGO_PODS; c++) {
        const cargo_pod_t *cp = &w.cargo_pods[c];
        if (!cp->active) continue;
        for (uint16_t i = 0; i < cp->manifest_count; i++) {
            for (int k = 0; k < seen_n; k++) {
                ASSERT(memcmp(seen_pubs[k], cp->manifest_units[i].pub, 32) != 0);
            }
            if (seen_n < (int)(sizeof(seen_pubs) / sizeof(seen_pubs[0]))) {
                memcpy(seen_pubs[seen_n++], cp->manifest_units[i].pub, 32);
            }
        }
    }
}

TEST(test_scenario_two_players_mining) {
    WORLD_DECL;
    world_reset(&w);
    w.players[0].session_ready = true;
    memset(w.players[0].session_token, 0x01, 8);
    w.players[1].session_ready = true;
    memset(w.players[1].session_token, 0x02, 8);
    player_init_ship(&w.players[0], &w);
    player_init_ship(&w.players[1], &w);
    player_seed_credits(&w.players[0], &w);
    player_seed_credits(&w.players[1], &w);
    w.players[0].connected = true;
    w.players[1].connected = true;
    w.players[0].ship->mining_level = SHIP_UPGRADE_MAX_LEVEL;
    w.players[1].ship->mining_level = SHIP_UPGRADE_MAX_LEVEL;

    /* Launch both */
    w.players[0].input.interact = true;
    w.players[1].input.interact = true;
    world_sim_step(&w, SIM_DT);
    w.players[0].input.interact = false;
    w.players[1].input.interact = false;
    ASSERT(!w.players[0].docked);
    ASSERT(!w.players[1].docked);

    /* Create two M-tier test asteroids near station 0 */
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    int ast0 = 0, ast1 = 1;
    w.asteroids[ast0].active = true; w.asteroids[ast0].tier = ASTEROID_TIER_M;
    w.asteroids[ast0].radius = 25.0f; w.asteroids[ast0].hp = 50.0f; w.asteroids[ast0].max_hp = 50.0f;
    w.asteroids[ast0].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[ast0].pos = v2_add(w.stations[0].pos, v2(500.0f, 0.0f));
    w.asteroids[ast1].active = true; w.asteroids[ast1].tier = ASTEROID_TIER_M;
    w.asteroids[ast1].radius = 25.0f; w.asteroids[ast1].hp = 50.0f; w.asteroids[ast1].max_hp = 50.0f;
    w.asteroids[ast1].commodity = COMMODITY_CUPRITE_ORE;
    w.asteroids[ast1].pos = v2_add(w.stations[0].pos, v2(-500.0f, 0.0f));

    float hp0_before = w.asteroids[ast0].hp;
    float hp1_before = w.asteroids[ast1].hp;

    /* Position players near their respective asteroids */
    w.players[0].ship->pos = v2(w.asteroids[ast0].pos.x - 60.0f, w.asteroids[ast0].pos.y);
    w.players[0].ship->angle = 0.0f;
    w.players[0].ship->vel = v2(0.0f, 0.0f);
    w.players[1].ship->pos = v2(w.asteroids[ast1].pos.x - 60.0f, w.asteroids[ast1].pos.y);
    w.players[1].ship->angle = 0.0f;
    w.players[1].ship->vel = v2(0.0f, 0.0f);

    /* Both mine for 120 ticks */
    w.players[0].input.mine = true;
    w.players[1].input.mine = true;
    for (int i = 0; i < 120; i++) {
        w.players[0].ship->pos = v2(w.asteroids[ast0].pos.x - 60.0f, w.asteroids[ast0].pos.y);
        w.players[1].ship->pos = v2(w.asteroids[ast1].pos.x - 60.0f, w.asteroids[ast1].pos.y);
        w.players[0].ship->vel = v2(0.0f, 0.0f);
        w.players[1].ship->vel = v2(0.0f, 0.0f);
        world_sim_step(&w, SIM_DT);
    }
    w.players[0].input.mine = false;
    w.players[1].input.mine = false;

    /* Each asteroid took damage independently */
    ASSERT(w.asteroids[ast0].hp < hp0_before);
    ASSERT(w.asteroids[ast1].hp < hp1_before);

    /* No state bleed: player 0's cargo didn't affect player 1.
     * Both spawned with the same spawn-fee debit at station 0, so
     * their balances should be the same negative number regardless of
     * what either of them mined. */
    float p0 = ledger_balance(&w.stations[0], w.players[0].session_token);
    float p1 = ledger_balance(&w.stations[0], w.players[1].session_token);
    int fee = station_spawn_fee(&w.stations[0]);
    ASSERT_EQ_FLOAT(p0, -(float)fee, 0.01f);
    ASSERT_EQ_FLOAT(p1, -(float)fee, 0.01f);
}

TEST(test_scenario_npc_economy_30_seconds) {
    WORLD_DECL;
    world_reset(&w);

    /* Run 60 sim seconds. Originally 30s, but the NPC mining → tow →
     * smelt pipeline only just barely finishes one cycle by t=30s on
     * macOS, and Linux CI's slightly different float rounding pushes
     * the first delivery past the cutoff. 60s gives ~2× margin while
     * keeping the test fast. */
    for (int i = 0; i < 7200; i++)
        world_sim_step(&w, SIM_DT);

    /* Verify: at least one asteroid was mined (some HP < max_hp or deactivated) */
    bool any_mined = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active ||
            (w.asteroids[i].hp < w.asteroids[i].max_hp && w.asteroids[i].max_hp > 0.0f)) {
            any_mined = true; break;
        }
    }
    ASSERT(any_mined);

    /* Verify: at least one station has either old-style finished stock,
     * a new physical finished-good pod, or raw ore mid-smelt. Originally
     * checked station[0] only, but Helios also has active furnace pairs;
     * on machines where Prospect's ferrite pipeline runs slower than
     * Helios's cuprite/crystal one, station[0] can stay quiet for the
     * first minute even though the economy is clearly working. Looking at
     * every station and loose pod catches both ends. */
    bool any_ingot = false;
    for (int s = 0; s < MAX_STATIONS && !any_ingot; s++) {
        for (int i = COMMODITY_RAW_ORE_COUNT; i < COMMODITY_COUNT; i++) {
            if (w.stations[s]._inventory_cache[i] > 0.0f) { any_ingot = true; break; }
        }
    }
    bool any_pod_ingot = false;
    for (int i = COMMODITY_RAW_ORE_COUNT; i < COMMODITY_COUNT; i++) {
        if (test_count_exact_pod_units(&w, (commodity_t)i) > 0) {
            any_pod_ingot = true;
            break;
        }
    }
    bool ore_consumed = false;
    for (int s = 0; s < MAX_STATIONS && !ore_consumed; s++) {
        for (int i = 0; i < COMMODITY_RAW_ORE_COUNT; i++) {
            if (w.stations[s]._inventory_cache[i] > 0.0f) { ore_consumed = true; break; }
        }
    }
    ASSERT(any_ingot || any_pod_ingot || ore_consumed);

    /* Verify: no negative values anywhere */
    for (int s = 0; s < MAX_STATIONS; s++) {
        for (int i = 0; i < COMMODITY_RAW_ORE_COUNT; i++)
            ASSERT(w.stations[s]._inventory_cache[i] >= 0.0f);
        for (int i = 0; i < COMMODITY_COUNT; i++)
            ASSERT(w.stations[s]._inventory_cache[i] >= 0.0f);
        for (int i = 0; i < PRODUCT_COUNT; i++)
            ASSERT(w.stations[s]._inventory_cache[COMMODITY_FRAME + i] >= 0.0f);
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w.npc_ships[n].active) continue;
        for (int i = 0; i < COMMODITY_COUNT; i++)
            ASSERT(w.npc_ships[n].ship->cargo[i] >= 0.0f);
    }
}

TEST(test_npc_exits_station_with_blocked_rings) {
    /* Slice 1.5b regression — Prospect's NPCs used to get stuck in the
     * inner zone whenever ring 2 had multiple hoppers. Blocking ring-2
     * slots 1, 2, 3, 5 (everything except the dock-radial slot 0 and
     * the existing slot-4 ferrite-ore intake) plus ring-3 slots 0/3/6
     * stresses the layout. With npc_target_clear_of_home_rings routing
     * just-undocked NPCs through the dock-radial exit waypoint, the
     * miner reaches an asteroid placed outside the rings without
     * collision-stalling. */
    WORLD_DECL;
    world_reset(&w);
    /* Block every ring-2 non-dock-radial slot on Prospect, plus a few
     * ring-3 slots, with FERRITE_ORE-tagged hoppers (cheap to add via
     * the seed helper). */
    add_hopper_for(&w.stations[0], 2, 1, COMMODITY_FERRITE_ORE);
    add_hopper_for(&w.stations[0], 2, 2, COMMODITY_FERRITE_ORE);
    add_hopper_for(&w.stations[0], 2, 3, COMMODITY_FERRITE_ORE);
    add_hopper_for(&w.stations[0], 2, 5, COMMODITY_FERRITE_ORE);
    add_hopper_for(&w.stations[0], 3, 0, COMMODITY_FERRITE_ORE);
    add_hopper_for(&w.stations[0], 3, 3, COMMODITY_FERRITE_ORE);
    add_hopper_for(&w.stations[0], 3, 6, COMMODITY_FERRITE_ORE);
    station_rebuild_all_nav(&w);

    /* Find a Prospect miner and force it just-undocked. */
    int miner = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_MINER
            && w.npc_ships[i].home_station == 0) { miner = i; break; }
    }
    ASSERT(miner >= 0);
    w.npc_ships[miner].state = NPC_STATE_DOCKED;
    w.npc_ships[miner].state_timer = 0.0f;

    /* Plant a ferrite asteroid 3000u east of Prospect — well outside
     * any ring envelope. The miner must reach MINING_RANGE of it. */
    int target_a = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { target_a = i; break; }
    }
    ASSERT(target_a >= 0);
    asteroid_t *a = &w.asteroids[target_a];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_M;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->ore = 30.0f;
    a->max_ore = 30.0f;
    a->hp = 100.0f;
    a->max_hp = 100.0f;
    a->radius = 30.0f;
    a->pos = v2_add(w.stations[0].pos, v2(3000.0f, 0.0f));

    /* Run up to 30 sim seconds. The miner must reach NPC_STATE_MINING
     * (not just "near the asteroid") — proximity-only acceptance was
     * loose enough that a regression where the NPC drifts slowly
     * toward the asteroid without ever locking on would still pass.
     * MINING gating requires the asteroid to be in the mining cone,
     * which means the miner has to actually navigate there. */
    bool reached = false;
    for (int i = 0; i < 3600 && !reached; i++) {
        world_sim_step(&w, SIM_DT);
        const npc_ship_t *npc = &w.npc_ships[miner];
        if (npc->state == NPC_STATE_MINING) { reached = true; break; }
    }
    ASSERT(reached);
}

TEST(test_hauler_exits_non_home_station_before_return) {
    WORLD_DECL;
    world_reset(&w);

    int seeded_hauler = test_spawn_hauler_at(&w, 0);
    ASSERT(seeded_hauler >= 0);

    int hauler = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_HAULER) {
            hauler = i;
            break;
        }
    }
    ASSERT(hauler >= 0);

    npc_ship_t *npc = &w.npc_ships[hauler];
    npc->home_station = 0;
    npc->dest_station = 1;
    npc->state = NPC_STATE_RETURN_TO_STATION;
    npc->state_timer = 0.0f;
    npc->ship->hull_class = HULL_CLASS_HAULER;
    npc->ship->pos = w.stations[1].pos;
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = 0.0f;
    ship_t *paired = world_npc_ship_for(&w, hauler);
    ASSERT(paired != NULL);
    paired->pos = npc->ship->pos;
    paired->vel = npc->ship->vel;
    paired->angle = npc->ship->angle;
    *nav_npc_path(hauler) = (nav_path_t){0};

    vec2 expected_exit = station_exit_target(&w.stations[1], npc->ship->pos);
    world_sim_step(&w, SIM_DT);

    const nav_path_t *path = nav_npc_path(hauler);
    ASSERT(v2_dist_sq(path->goal, expected_exit) < 5.0f * 5.0f);

    bool moved = false;
    for (int i = 0; i < 240; i++) {
        world_sim_step(&w, SIM_DT);
        if (v2_dist_sq(npc->ship->pos, w.stations[1].pos) > 25.0f * 25.0f &&
            v2_len(npc->ship->vel) > 1.0f) {
            moved = true;
            break;
        }
    }
    ASSERT(moved);
}

TEST(test_miner_inside_station_nav_envelope_routes_to_outer_gap) {
    WORLD_DECL;
    world_reset(&w);

    int miner = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_MINER
            && w.npc_ships[i].home_station == 2) {
            miner = i;
            break;
        }
    }
    ASSERT(miner >= 0);

    /* Target a rock the world actually maintains. This used to hand-seed
     * one into an inactive slot, but the sim reclaims that slot on the very
     * first step, so the miner was left holding a dead target every time.
     * The test passed anyway because selection then swept the entire world
     * and handed back a real rock somewhere else -- meaning it exercised
     * the global scan, not the nav route it is named for. Selection is
     * bounded by sight now, so the target has to be real to survive.
     *
     * Any fracturable rock outside the station envelope will do; what is
     * under test is that a miner starting INSIDE the envelope routes out
     * through the gap rather than straight through the ring. */
    int target_a = -1;
    float far_d = 0.0f;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        const asteroid_t *cand = &w.asteroids[i];
        if (!mining_level_can_fracture_asteroid(1, cand)) continue;
        float d = v2_dist_sq(cand->pos, w.stations[2].pos);
        if (d < 2500.0f * 2500.0f) continue;   /* clear of the envelope */
        if (d > far_d) { far_d = d; target_a = i; }
    }
    ASSERT(target_a >= 0);

    npc_ship_t *npc = &w.npc_ships[miner];
    npc->state = NPC_STATE_TRAVEL_TO_ASTEROID;
    npc->state_timer = 0.0f;
    npc->target_asteroid = target_a;
    npc_clear_towed_fragment(npc);
    npc->ship->hull_class = HULL_CLASS_NPC_MINER;
    npc->ship->mining_level = 1;
    npc->ship->pos = v2_add(w.stations[2].pos, v2(292.0f, -485.0f));
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = -1.12f;
    ship_t *paired = world_npc_ship_for(&w, miner);
    ASSERT(paired != NULL);
    paired->pos = npc->ship->pos;
    paired->vel = npc->ship->vel;
    paired->angle = npc->ship->angle;
    *nav_npc_path(miner) = (nav_path_t){0};

    vec2 start = npc->ship->pos;
    world_sim_step(&w, SIM_DT);

    const nav_path_t *path = nav_npc_path(miner);
    vec2 expected_exit = station_exit_target(&w.stations[2], start);
    ASSERT(v2_dist_sq(path->goal, expected_exit) < 10.0f * 10.0f);

    bool moved = false;
    for (int i = 0; i < 240; i++) {
        world_sim_step(&w, SIM_DT);
        if (v2_dist_sq(npc->ship->pos, start) > 25.0f * 25.0f &&
            v2_len(npc->ship->vel) > 1.0f) {
            moved = true;
            break;
        }
    }
    ASSERT(moved);
}

TEST(test_hauler_near_station_does_not_post_distress_contract) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));

    int seeded_hauler = test_spawn_hauler_at(&w, 2);
    ASSERT(seeded_hauler >= 0);

    int hauler = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_HAULER) {
            hauler = i;
            break;
        }
    }
    ASSERT(hauler >= 0);

    npc_ship_t *npc = &w.npc_ships[hauler];
    npc->home_station = 2;
    npc->dest_station = 1;
    npc->state = NPC_STATE_RETURN_TO_STATION;
    npc->ship->pos = station_approach_target(&w.stations[2], w.stations[1].pos);
    npc->ship->vel = v2(0.0f, 0.0f);

    int blocker = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { blocker = i; break; }
    }
    ASSERT(blocker >= 0);
    asteroid_t *a = &w.asteroids[blocker];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_M;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->hp = 100.0f;
    a->max_hp = 100.0f;
    a->radius = 40.0f;
    a->pos = v2_add(npc->ship->pos, v2(80.0f, 0.0f));

    generate_npc_distress_contracts(&w, SIM_DT);

    for (int k = 0; k < MAX_CONTRACTS; k++) {
        ASSERT(!(w.contracts[k].active &&
                 w.contracts[k].action == CONTRACT_FRACTURE &&
                 w.contracts[k].target_index == blocker));
    }
}

TEST(test_hauler_distress_requires_sustained_stall) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));

    int seeded_hauler = test_spawn_hauler_at(&w, 0);
    ASSERT(seeded_hauler >= 0);

    int hauler = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_HAULER) {
            hauler = i;
            break;
        }
    }
    ASSERT(hauler >= 0);

    npc_ship_t *npc = &w.npc_ships[hauler];
    npc->home_station = 0;
    npc->dest_station = 1;
    npc->state = NPC_STATE_TRAVEL_TO_DEST;
    npc->ship->pos = v2(1200.0f, 1800.0f);
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->state_timer = 0.0f;

    int blocker = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { blocker = i; break; }
    }
    ASSERT(blocker >= 0);
    asteroid_t *a = &w.asteroids[blocker];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_M;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->hp = 100.0f;
    a->max_hp = 100.0f;
    a->radius = 40.0f;
    a->pos = v2_add(npc->ship->pos, v2(80.0f, 0.0f));

    generate_npc_distress_contracts(&w, 1.0f);
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        ASSERT(!(w.contracts[k].active &&
                 w.contracts[k].action == CONTRACT_FRACTURE &&
                 w.contracts[k].target_index == blocker));
    }

    for (int i = 0; i < 6; i++)
        generate_npc_distress_contracts(&w, 1.0f);

    bool posted = false;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        if (w.contracts[k].active &&
            w.contracts[k].action == CONTRACT_FRACTURE &&
            w.contracts[k].target_index == blocker) {
            posted = true;
            break;
        }
    }
    ASSERT(posted);
    /* Seven seconds elapsed. The first scan consumed six seconds.
     * A lost contract should not cause a scan on every following tick. */
    memset(w.contracts, 0, sizeof(w.contracts));
    generate_npc_distress_contracts(&w, 4.0f);
    ASSERT(!w.contracts[0].active);
    generate_npc_distress_contracts(&w, 1.0f);
    ASSERT(w.contracts[0].active);
    ASSERT_EQ_INT(w.contracts[0].target_index, blocker);
}

TEST(test_hauler_docks_when_reaching_station_lane) {
    WORLD_DECL;
    world_reset(&w);

    int seeded_hauler = test_spawn_hauler_at(&w, 0);
    ASSERT(seeded_hauler >= 0);

    int hauler = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_HAULER) {
            hauler = i;
            break;
        }
    }
    ASSERT(hauler >= 0);

    station_t *kepler = &w.stations[1];
    npc_ship_t *npc = &w.npc_ships[hauler];
    npc->home_station = 0;
    npc->dest_station = 1;
    npc->state = NPC_STATE_TRAVEL_TO_DEST;
    npc->state_timer = 0.0f;
    npc->ship->hull_class = HULL_CLASS_HAULER;
    vec2 lane = station_approach_target(kepler, v2_add(kepler->pos, v2(900.0f, 0.0f)));
    npc->ship->pos = lane;
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = 0.0f;
    ship_t *paired = world_npc_ship_for(&w, hauler);
    ASSERT(paired != NULL);
    paired->pos = npc->ship->pos;
    paired->vel = npc->ship->vel;
    paired->angle = npc->ship->angle;
    *nav_npc_path(hauler) = (nav_path_t){0};

    ASSERT(v2_dist_sq(npc->ship->pos, kepler->pos) >
           (kepler->dock_radius * 0.7f) * (kepler->dock_radius * 0.7f));

    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(npc->state, NPC_STATE_UNLOADING);
    ASSERT(v2_dist_sq(npc->ship->pos, lane) < 5.0f * 5.0f);
}

TEST(test_hauler_does_not_dock_from_outer_station_ring) {
    WORLD_DECL;
    world_reset(&w);

    int seeded_hauler = test_spawn_hauler_at(&w, 0);
    ASSERT(seeded_hauler >= 0);

    int hauler = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_HAULER) {
            hauler = i;
            break;
        }
    }
    ASSERT(hauler >= 0);

    station_t *kepler = &w.stations[1];
    npc_ship_t *npc = &w.npc_ships[hauler];
    npc->home_station = 0;
    npc->dest_station = 1;
    npc->state = NPC_STATE_TRAVEL_TO_DEST;
    npc->state_timer = 0.0f;
    npc->ship->hull_class = HULL_CLASS_HAULER;

    vec2 lane = station_approach_target(kepler, v2_add(kepler->pos, v2(900.0f, 0.0f)));
    vec2 lane_dir = v2_norm(v2_sub(lane, kepler->pos));
    vec2 off_lane = v2(-lane_dir.y, lane_dir.x);
    npc->ship->pos = v2_add(kepler->pos, v2_scale(off_lane, 500.0f));
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = 0.0f;

    ASSERT(v2_dist_sq(npc->ship->pos, kepler->pos) <
           (STATION_RING_RADIUS[station_max_ring(kepler)] + 80.0f) *
           (STATION_RING_RADIUS[station_max_ring(kepler)] + 80.0f));
    ASSERT(v2_dist_sq(npc->ship->pos, lane) > 180.0f * 180.0f);

    ship_t *paired = world_npc_ship_for(&w, hauler);
    ASSERT(paired != NULL);
    paired->pos = npc->ship->pos;
    paired->vel = npc->ship->vel;
    paired->angle = npc->ship->angle;
    *nav_npc_path(hauler) = (nav_path_t){0};

    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
}

TEST(test_kepler_frame_hauler_reaches_helios_dock) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);

    int seeded_hauler = test_spawn_hauler_at(w, 1);
    ASSERT(seeded_hauler >= 0);

    int hauler = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w->npc_ships[i].active && w->npc_ships[i].role == NPC_ROLE_HAULER
            && w->npc_ships[i].home_station == 1) {
            hauler = i;
            break;
        }
    }
    ASSERT(hauler >= 0);

    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (i != hauler) w->npc_ships[i].active = false;
    }

    npc_ship_t *npc = &w->npc_ships[hauler];
    ship_t *ship = world_npc_ship_for(w, hauler);
    ASSERT(ship != NULL);
    ASSERT(test_set_ship_finished_units(ship, COMMODITY_FRAME, 12,
                                        MINING_GRADE_COMMON));
    memset(npc->ship->cargo, 0, sizeof(npc->ship->cargo));
    npc->ship->cargo[COMMODITY_FRAME] = 12.0f;

    memset(w->contracts, 0, sizeof(w->contracts));
    w->contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 2,
        .commodity = COMMODITY_FRAME,
        .quantity_needed = 12.0f,
        .base_price = 5.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    station_t *kepler = &w->stations[1];
    station_t *helios = &w->stations[2];
    npc->home_station = 1;
    npc->dest_station = 2;
    npc->state = NPC_STATE_TRAVEL_TO_DEST;
    npc->state_timer = 0.0f;
    npc->ship->hull_class = HULL_CLASS_HAULER;
    npc->ship->pos = station_approach_target(helios, kepler->pos);
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = 0.0f;
    ship->pos = npc->ship->pos;
    ship->vel = npc->ship->vel;
    ship->angle = npc->ship->angle;
    *nav_npc_path(hauler) = (nav_path_t){0};

    bool reached = false;
    float best_d = 1e18f;
    for (int i = 0; i < 12000; i++) {
        world_sim_step(w, SIM_DT);
        float d = v2_dist_sq(npc->ship->pos, helios->pos);
        if (d < best_d) best_d = d;
        if (npc->state == NPC_STATE_UNLOADING ||
            npc->state == NPC_STATE_RETURN_TO_STATION ||
            npc->state == NPC_STATE_DOCKED) {
            reached = true;
            break;
        }
    }

    if (!reached) {
        const nav_path_t *path = nav_npc_path(hauler);
        vec2 wp = (path->count > 0 && path->current < path->count)
            ? path->waypoints[path->current] : path->goal;
        printf("Kepler hauler did not dock: state=%d pos=(%.1f,%.1f) dist=%.1f best=%.1f speed=%.1f path_goal=(%.1f,%.1f) count=%d cur=%d wp=(%.1f,%.1f)\n",
               (int)npc->state,
               npc->ship->pos.x, npc->ship->pos.y,
               v2_len(v2_sub(npc->ship->pos, helios->pos)),
               sqrtf(best_d),
               v2_len(npc->ship->vel),
               path->goal.x, path->goal.y, path->count, path->current,
               wp.x, wp.y);
    }
    ASSERT(reached);
}

TEST(test_miner_clears_prospect_exit_to_reach_asteroid) {
    WORLD_DECL;
    world_reset(&w);

    int miner = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_MINER
            && w.npc_ships[i].home_station == 0) {
            miner = i;
            break;
        }
    }
    ASSERT(miner >= 0);

    ASSERT(test_load_embedded_flight_brain());
    station_t *st = &w.stations[0];
    st->arm_rotation[0] = 3832.16357421875f;
    st->arm_rotation[1] = 4096.060546875f;
    st->arm_omega[0] = 0.01397651f;
    st->arm_omega[1] = 0.02602358f;
    memset(w.asteroids, 0, sizeof(w.asteroids));
    asteroid_t *rock = &w.asteroids[100];
    rock->active = true;
    rock->tier = ASTEROID_TIER_M;
    rock->commodity = COMMODITY_FERRITE_ORE;
    rock->pos = v2(-2109.0f, -1531.0f);
    rock->hp = rock->max_hp = 33.0f;
    rock->ore = rock->max_ore = 20.0f;
    rock->radius = 22.0f;
    npc_ship_t *npc = &w.npc_ships[miner];
    npc->brain_mode = SERVER_BRAIN_MODE_NEURAL_FLIGHT;
    npc->state = NPC_STATE_TRAVEL_TO_ASTEROID;
    npc->target_asteroid = 100;
    npc_clear_towed_fragment(npc);
    npc->ship->pos = v2(-215.87552f, -2769.22412f);
    npc->ship->vel = v2(20.34064f, -134.67143f);
    npc->ship->angle = -0.77744f;
    *nav_npc_path(miner) = (nav_path_t){0};
    for (int i = 0; i < 3600 && npc->state == NPC_STATE_TRAVEL_TO_ASTEROID; i++) {
        world_sim_step(&w, SIM_DT);
    }
    ASSERT_EQ_INT(npc->target_asteroid, 100);
    ASSERT_EQ_INT(npc->state, NPC_STATE_MINING);
    for (int i = 0; i < 1200 && npc_towed_fragment_index(npc) < 0; i++) {
        world_sim_step(&w, SIM_DT);
    }
    ASSERT(npc_towed_fragment_index(npc) >= 0);
}

static bool test_station_smelt_endpoint_for_ore(const station_t *st, commodity_t ore, vec2 *out_target);

TEST(test_miner_turns_clear_when_blocked_outside_mining_range) {
    WORLD_DECL;
    world_reset(&w);
    int miner = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        npc_ship_t *npc = &w.npc_ships[i];
        if (npc->active && npc->home_station == 0 && npc->role == NPC_ROLE_MINER)
            miner = i;
    }
    ASSERT(miner >= 0);
    npc_ship_t *npc = &w.npc_ships[miner];
    memset(w.asteroids, 0, sizeof(w.asteroids));
    asteroid_t *target = &w.asteroids[140];
    *target = (asteroid_t){
        .active = true, .tier = ASTEROID_TIER_M, .commodity = COMMODITY_FERRITE_ORE,
        .pos = {-1195, 33}, .hp = 43, .max_hp = 43, .ore = 20, .max_ore = 20, .radius = 22,
    };
    w.asteroids[141] = *target;
    w.asteroids[141].pos = v2(-1024, 53);
    npc->state = NPC_STATE_TRAVEL_TO_ASTEROID;
    npc->target_asteroid = 140;
    npc->ship->pos = v2(-982, 28);
    npc->ship->vel = v2(0, 0);
    npc->ship->angle = PI_F;
    npc_clear_towed_fragment(npc);
    for (int i = 0; i < 1200 && npc->state == NPC_STATE_TRAVEL_TO_ASTEROID; i++)
        world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(npc->target_asteroid, 140);
    ASSERT_EQ_INT(npc->state, NPC_STATE_MINING);
}

TEST(test_miner_enters_station_before_smelt_delivery) {
    WORLD_DECL;
    world_reset(&w);

    int miner = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_MINER
            && w.npc_ships[i].home_station == 0) {
            miner = i;
            break;
        }
    }
    ASSERT(miner >= 0);

    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) {
            frag = i;
            break;
        }
    }
    ASSERT(frag >= 0);
    asteroid_t *tow = &w.asteroids[frag];
    memset(tow, 0, sizeof(*tow));
    tow->active = true;
    tow->tier = ASTEROID_TIER_S;
    tow->commodity = COMMODITY_FERRITE_ORE;
    tow->radius = 12.0f;
    tow->ore = 1.0f;
    tow->max_ore = 1.0f;

    npc_ship_t *npc = &w.npc_ships[miner];
    npc->state = NPC_STATE_RETURN_TO_STATION;
    npc->target_asteroid = -1;
    ASSERT(world_asteroid_set_npc_tractor(&w, frag, miner));
    npc->ship->hull_class = HULL_CLASS_NPC_MINER;
    npc->ship->pos = v2_add(w.stations[0].pos, v2(900.0f, 0.0f));
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = PI_F;
    tow->pos = v2_add(npc->ship->pos, v2(40.0f, 0.0f));
    ship_t *paired = world_npc_ship_for(&w, miner);
    ASSERT(paired != NULL);
    paired->pos = npc->ship->pos;
    paired->vel = npc->ship->vel;
    paired->angle = npc->ship->angle;
    *nav_npc_path(miner) = (nav_path_t){0};

    vec2 expected_entry = station_entry_target(&w.stations[0], npc->ship->pos);
    world_sim_step(&w, SIM_DT);

    const nav_path_t *path = nav_npc_path(miner);
    ASSERT(v2_dist_sq(path->goal, expected_entry) < 5.0f * 5.0f);
    for (int i = 0; i < 5400 && npc_towed_fragment_index(npc) == frag; i++) {
        ASSERT_EQ_FLOAT(tow->smelt_progress, 0.0f, 0.0001f);
        world_sim_step(&w, SIM_DT);
    }
    const station_t *station = &w.stations[0];
    int f = -1;
    for (int i = 0; i < station->module_count; i++)
        if (station->modules[i].type == MODULE_FURNACE) f = i;
    ASSERT(f >= 0);
    int h = station_furnace_hopper(station, f);
    ASSERT(h >= 0);
    int pair[] = {f,h};
    for (int i = 0; i < 2; i++) {
        const station_module_t *m = &station->modules[pair[i]];
        vec2 pos = module_world_pos_ring(station, m->ring, m->slot);
        ASSERT(v2_dist_sq(tow->pos, pos) <= HOPPER_PULL_RANGE * HOPPER_PULL_RANGE);
    }
    ASSERT_EQ_INT(npc_towed_fragment_index(npc), -1);
    ASSERT(tow->smelt_progress > 0.0f);
}

static bool test_station_smelt_endpoint_for_ore(const station_t *st,
                                                commodity_t ore,
                                                vec2 *out_target) {
    bool found = false;
    float best_d = 1e18f;
    for (int fm = 0; fm < st->module_count; fm++) {
        const station_module_t *f = &st->modules[fm];
        if (f->type != MODULE_FURNACE || f->scaffold) continue;
        if (module_instance_input_ore(f) != ore) continue;
        int ring = (int)f->ring;
        vec2 furnace_pos = module_world_pos_ring(st, ring, f->slot);
        int adj_rings[2] = { ring + 1, ring - 1 };
        for (int ri = 0; ri < 2; ri++) {
            int adj = adj_rings[ri];
            if (adj < 1 || adj > STATION_NUM_RINGS) continue;
            for (int hm = 0; hm < st->module_count; hm++) {
                const station_module_t *h = &st->modules[hm];
                if (h->ring != adj || h->scaffold) continue;
                if (h->type != MODULE_HOPPER) continue;
                if ((commodity_t)h->commodity != ore) continue;
                vec2 hopper_pos = module_world_pos_ring(st, adj, h->slot);
                float d = v2_dist_sq(furnace_pos, hopper_pos);
                if (d < best_d) {
                    best_d = d;
                    if (out_target)
                        *out_target = station_smelt_cradle(st, fm, hm);
                    found = true;
                }
            }
        }
    }
    return found;
}

static void test_prepare_autopilot_player(world_t *w, server_player_t *sp) {
    memset(sp, 0, sizeof(*sp));
    sp->connected = true;
    sp->id = 0;
    sp->session_ready = true;
    uint8_t token[8] = {0xB0, 0x7A, 0x51, 0x9A, 0x01, 0x02, 0x03, 0x04};
    memcpy(sp->session_token, token, sizeof(token));
    player_init_ship(sp, w);
    memcpy(sp->session_token, token, sizeof(token));
    sp->autopilot_mode = 1;
    sp->autopilot_target = -1;
    sp->autopilot_last_pos = sp->ship->pos;
    sp->autopilot_stuck_timer = 0.0f;
    sp->ship->hull = ship_max_hull(sp->ship);
}

static int test_attach_towed_fragment(world_t *w,
                                      server_player_t *sp,
                                      commodity_t ore,
                                      vec2 pos) {
    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) {
            frag = i;
            break;
        }
    }
    if (frag < 0) return -1;
    asteroid_t *a = &w->asteroids[frag];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = ore;
    a->radius = 12.0f;
    a->ore = 1.0f;
    a->max_ore = 1.0f;
    a->pos = pos;
    a->last_towed_by = (int8_t)sp->id;
    memcpy(a->last_towed_token, sp->session_token, sizeof(a->last_towed_token));
    if (!world_asteroid_set_player_tractor(w, frag, (int)sp->id)) {
        a->active = false;
        return -1;
    }
    return frag;
}

static int test_spawn_collectible_fragment(world_t *w,
                                           commodity_t ore,
                                           vec2 pos) {
    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) {
            frag = i;
            break;
        }
    }
    if (frag < 0) return -1;
    asteroid_t *a = &w->asteroids[frag];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = ore;
    a->radius = 10.0f;
    a->ore = 1.0f;
    a->max_ore = 1.0f;
    a->pos = pos;
    return frag;
}

static int test_spawn_smelt_fragment(world_t *w,
                                     commodity_t ore,
                                     float amount,
                                     vec2 pos) {
    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) {
            frag = i;
            break;
        }
    }
    if (frag < 0) return -1;
    asteroid_t *a = &w->asteroids[frag];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = ore;
    a->radius = 8.0f;
    a->ore = amount;
    a->max_ore = amount;
    a->fracture_child = true;
    a->grade = (uint8_t)MINING_GRADE_COMMON;
    a->pos = pos;
    a->vel = v2(0.0f, 0.0f);
    return frag;
}

TEST(test_furnace_takes_player_ore_outside_heat_zone_once) {
    WORLD_DECL;
    world_reset(&w);
    for (int n = 0; n < MAX_NPC_SHIPS; n++) w.npc_ships[n].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    station_t *st = &w.stations[0];
    for (int arm = 0; arm < MAX_ARMS; arm++)
        st->arm_speed[arm] = st->arm_rotation[arm] = 0;
    int furnace = -1;
    for (int m = 0; m < st->module_count; m++)
        if (st->modules[m].type == MODULE_FURNACE) furnace = m;
    ASSERT(furnace >= 0);
    vec2 center;
    ASSERT(test_station_smelt_endpoint_for_ore(st, COMMODITY_FERRITE_ORE, &center));
    vec2 burner = module_world_pos_ring(st, st->modules[furnace].ring, st->modules[furnace].slot);
    vec2 axis = v2_norm(v2_sub(center, burner));
    vec2 side = v2_perp(axis);
    vec2 drop = v2_add(v2_add(center, v2_scale(side, 120)), v2_scale(axis, -102));
    ASSERT(v2_dist_sq(drop, center) > 150.0f * 150.0f);
    server_player_t *pilot = &w.players[0];
    player_init_ship(pilot, &w);
    actor_principal_t actor = actor_principal_none();
    ASSERT(test_make_verified_player_principal(pilot, 0x5A, &actor));
    pilot->docked = false;
    pilot->ship->pos = v2_add(center, v2_scale(side, 90));
    pilot->ship->vel = v2(0, 0);
    int index = test_attach_towed_fragment(&w, pilot, COMMODITY_FERRITE_ORE, drop);
    ASSERT(index >= 0);
    asteroid_t *ore = &w.asteroids[index];
    ore->fracture_child = true;
    memset(ore->fracture_seed, 19, sizeof(ore->fracture_seed));
    st->chain_append_blocked = true;
    step_furnace_smelting(&w, SIM_DT);
    ASSERT_EQ_INT(asteroid_tractor_player(ore), 0);
    ASSERT_EQ_FLOAT(ore->smelt_progress, 0.0f, 0.0001f);

    st->chain_append_blocked = false;
    int shell = test_spawn_exact_pod(&w, burner, COMMODITY_FRAME, 2);
    ASSERT(shell >= 0);
    ASSERT(test_anchor_pod_legacy_cargo(&w, 0, shell));
    ASSERT(world_cargo_pod_set_module_tractor(&w, shell, 0, furnace));
    cargo_pod_t *pack = &w.cargo_pods[shell];
    ASSERT(cargo_pod_module_tractor_anchor(&w, pack, 0, furnace, &pack->pos));
    st->chain_append_blocked = true;
    step_furnace_smelting(&w, SIM_DT);
    ASSERT_EQ_INT(asteroid_tractor_player(ore), 0);
    st->chain_append_blocked = false;
    step_furnace_smelting(&w, SIM_DT);
    ASSERT(!asteroid_has_tractor(ore));
    ASSERT_EQ_INT(pilot->ship->towed_count, 0);
    ASSERT_EQ_FLOAT(ore->smelt_progress, 1.0f / 255.0f, 0.0001f);
    ASSERT_EQ_INT(station_module_flow_diag(st, furnace), STATION_FLOW_DIAG_RUNNING);
    ASSERT_EQ_INT(pack->quantity, 2);
    bool heated = false;
    for (int tick = 0; tick < 600 && ore->active; tick++) {
        pilot->input.tractor_hold = true;
        world_sim_step(&w, SIM_DT);
        ASSERT_EQ_INT(pilot->ship->towed_count, 0);
        if (ore->active) {
            ASSERT(memcmp(ore->last_towed_token, pilot->session_token, 8) == 0);
            if (ore->smelt_progress > 0.5f) heated = true;
        }
    }
    ASSERT(heated);
    ASSERT(!ore->active);
    ASSERT_EQ_INT(pack->quantity, 1);
    ASSERT(pilot->ship->stat_credits_earned > 0);
    ASSERT_EQ_FLOAT(pilot->ship->stat_ore_mined, 0, 0.001f);
    const cargo_pod_t *pod = test_first_exact_pod_with_units(&w, COMMODITY_FERRITE_INGOT, 1);
    ASSERT(pod && pod->has_shell_frame);
    ASSERT(cargo_receipt_evaluate_physical_origin_at_station(
        &w, 0, &pod->manifest_units[0]).accepted);
}

TEST(test_furnace_casts_signed_billet_without_frame_shell) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    station_t *prospect = &w.stations[0];
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        prospect->arm_speed[arm] = 0.0f;
        prospect->arm_rotation[arm] = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    ASSERT(test_set_station_finished_units(prospect, COMMODITY_FRAME, 0));

    vec2 smelt_target = prospect->pos;
    ASSERT(test_station_smelt_endpoint_for_ore(prospect, COMMODITY_FERRITE_ORE,
                                               &smelt_target));
    vec2 behind = v2_norm(v2_sub(prospect->pos, smelt_target));
    vec2 drop = v2_add(prospect->pos, v2_scale(behind, 60.0f));
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    int pod_units_before =
        test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT);
    w.time = 10.0;
    int frag = test_spawn_smelt_fragment(
        &w, COMMODITY_FERRITE_ORE, 4.0f, drop);
    ASSERT(frag >= 0);

    for (int i = 0; i < 600 && w.asteroids[frag].active; i++)
        world_sim_step(&w, SIM_DT);

    ASSERT(!w.asteroids[frag].active);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT),
                  pod_units_before + 4);
    const cargo_pod_t *pod = test_first_exact_pod_with_units(&w, COMMODITY_FERRITE_INGOT, 4);
    ASSERT(pod && !pod->has_shell_frame);
    ASSERT_EQ_INT(cargo_pod_custody_station(pod), 0);
    for (int i = 0; i < 4; i++)
        ASSERT(cargo_receipt_evaluate_physical_origin_at_station(
            &w, 0, &pod->manifest_units[i]).accepted);
    ASSERT(cargo_pod_hot_billet(pod, w.time));
    ASSERT(!cargo_pod_hot_billet(pod, w.time + BILLET_COOL_SECONDS));
}

TEST(test_pilot_can_withdraw_hot_fragment_and_resume_heating) {
    WORLD_DECL;
    world_reset(&w);
    for (int n = 0; n < MAX_NPC_SHIPS; n++) w.npc_ships[n].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    vec2 center;
    ASSERT(test_station_smelt_endpoint_for_ore(&w.stations[0], COMMODITY_FERRITE_ORE, &center));
    int frag = test_spawn_smelt_fragment(&w, COMMODITY_FERRITE_ORE, 3.0f, center);
    ASSERT(frag >= 0);
    asteroid_t *ore = &w.asteroids[frag];
    server_player_t *pilot = &w.players[0];
    player_init_ship(pilot, &w);
    actor_principal_t actor = actor_principal_none();
    ASSERT(test_make_verified_player_principal(pilot, 0x5A, &actor));
    pilot->docked = false;
    pilot->ship->pos = v2_add(center, v2_scale(v2_norm(v2_sub(center, w.stations[0].pos)), 82.0f));
    pilot->ship->vel = v2(0, 0);
    ore->smelt_progress = 0.64f;
    pilot->input.tractor_hold = true;
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(asteroid_tractor_player(ore), 0);
    step_furnace_smelting(&w, 0.5f);
    ASSERT_EQ_INT(asteroid_tractor_player(ore), 0);
    ASSERT(ore->smelt_progress > 0.5f && ore->smelt_progress < 0.64f);
    ASSERT_EQ_FLOAT(pilot->ship->stat_ore_mined, 0, 0.0001f);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT), 0);
    pilot->input.tractor_hold = false;
    pilot->input.release_tow = true;
    float heat = ore->smelt_progress;
    world_sim_step(&w, SIM_DT);
    ASSERT(!asteroid_has_tractor(ore));
    step_furnace_smelting(&w, SIM_DT);
    ASSERT(ore->smelt_progress > heat);
}

TEST(test_furnace_smelting_consumes_loose_frame_shell) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    station_t *prospect = &w.stations[0];
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        prospect->arm_speed[arm] = 0.0f;
        prospect->arm_rotation[arm] = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    ASSERT(test_set_station_finished_units(prospect, COMMODITY_FRAME, 0));

    vec2 smelt_target = prospect->pos;
    ASSERT(test_station_smelt_endpoint_for_ore(prospect, COMMODITY_FERRITE_ORE,
                                               &smelt_target));
    int furnace_idx = -1;
    for (int i = 0; i < prospect->module_count; i++) {
        if (prospect->modules[i].type == MODULE_FURNACE &&
            module_instance_input_ore(&prospect->modules[i]) ==
                COMMODITY_FERRITE_ORE) {
            furnace_idx = i;
            break;
        }
    }
    ASSERT(furnace_idx >= 0);
    vec2 frame_shell_pos = module_world_pos_ring(
        prospect, prospect->modules[furnace_idx].ring,
        prospect->modules[furnace_idx].slot);
    vec2 furnace_out = v2_norm(v2_sub(frame_shell_pos, prospect->pos));
    frame_shell_pos = v2_add(frame_shell_pos, v2_scale(
        furnace_out, STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    int blocked = test_spawn_exact_pod(&w, frame_shell_pos, COMMODITY_FRAME, 2);
    ASSERT(blocked >= 0);
    cargo_pod_t *mixed = &w.cargo_pods[blocked];
    ASSERT(test_anchor_legacy_cargo_unit(&w, 0, &mixed->manifest_units[0]));
    ASSERT(world_cargo_pod_set_module_tractor(&w, blocked, 0, furnace_idx));
    ASSERT(cargo_pod_module_tractor_anchor(&w, mixed, 0, furnace_idx, &mixed->pos));
    int frame_units_before =
        test_count_exact_pod_units(&w, COMMODITY_FRAME);
    int frame_pod = test_spawn_frame_pod(&w, frame_shell_pos, 1);
    ASSERT(frame_pod >= 0);
    ASSERT(test_anchor_pod_legacy_cargo(&w, 0, frame_pod));
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, frame_pod, 0, furnace_idx));
    cargo_pod_t *valid = &w.cargo_pods[frame_pod];
    ASSERT(cargo_pod_module_tractor_anchor(&w, valid, 0, furnace_idx, &valid->pos));
    int frame_units_with_shell =
        test_count_exact_pod_units(&w, COMMODITY_FRAME);
    ASSERT_EQ_INT(frame_units_with_shell, frame_units_before + 1);

    int frag = test_spawn_smelt_fragment(
        &w, COMMODITY_FERRITE_ORE, 4.0f, smelt_target);
    ASSERT(frag >= 0);

    for (int i = 0; i < 600 && w.asteroids[frag].active; i++)
        step_furnace_smelting(&w, SIM_DT);

    ASSERT_EQ_INT(mixed->quantity, 2);
    ASSERT(!w.asteroids[frag].active);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FRAME),
                  frame_units_with_shell - 1);
    const cargo_pod_t *pod = test_first_exact_pod_with_units(
        &w, COMMODITY_FERRITE_INGOT, 4);
    ASSERT(pod != NULL);
}

TEST(test_furnace_reuses_only_intact_prospect_reserve_as_packaging) {
    WORLD_DECL;
    world_reset(&w);
    station_t *st = &w.stations[0];
    int pod_idx = -1, furnace = -1;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *p = &w.cargo_pods[i];
        if (cargo_pod_has_exact_manifest(p, COMMODITY_FRAME) &&
            p->manifest_units[0].origin_station == 0)
            pod_idx = i;
    }
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FURNACE &&
            module_instance_input_ore(&st->modules[i]) == COMMODITY_FERRITE_ORE)
            furnace = i;
    }
    ASSERT(pod_idx >= 0 && furnace >= 0);
    cargo_pod_t *reserve = &w.cargo_pods[pod_idx];
    ASSERT_EQ_INT(reserve->quantity, 16);
    reserve->quantity = reserve->manifest_count = 4;
    cargo_unit_t expected = reserve->manifest_units[3];
    ASSERT(world_cargo_pod_set_module_tractor(&w, pod_idx, 0, furnace));
    ASSERT(cargo_pod_module_tractor_anchor(&w, reserve, 0, furnace, &reserve->pos));
    vec2 target;
    ASSERT(test_station_smelt_endpoint_for_ore(st, COMMODITY_FERRITE_ORE, &target));
    int frag = test_spawn_smelt_fragment(&w, COMMODITY_FERRITE_ORE, 4.0f, target);
    ASSERT(frag >= 0);
    asteroid_t *ore = &w.asteroids[frag];
    ASSERT(world_is_prospect_shell_reserve(&w, reserve));

    cargo_unit_t past = {0};
    ASSERT(hash_ingot(COMMODITY_FERRITE_INGOT, MINING_GRADE_COMMON,
                      (const uint8_t[32]){42}, 0, &past));
    ASSERT(test_anchor_smelt_unit(&w, 0, &past));
    uint64_t before = st->chain_event_count;
    ASSERT(world_save(&w, TMP("prospect-reserve.sav")));
    ASSERT(world_load(&w, TMP("prospect-reserve.sav")));
    remove(TMP("prospect-reserve.sav"));
    ASSERT_EQ_INT(st->chain_health_status, CHAIN_HEALTH_OK);
    ASSERT(ore->active);
    ASSERT_EQ_INT(cargo_receipt_evaluate_physical_origin_at_station(
                      &w, 0, &expected).origin_status,
                  CARGO_RECEIPT_ORIGIN_RESOLVE_TRANSFORM_NOT_FOUND);
    st->chain_append_blocked = true;
    step_furnace_smelting(&w, SIM_DT);
    ASSERT_EQ_FLOAT(ore->smelt_progress, 0, 0.0001f);
    st->chain_append_blocked = false;
    reserve->manifest_units[3].grade++;
    ASSERT(!world_is_prospect_shell_reserve(&w, reserve));
    reserve->manifest_units[3] = expected;
    reserve->manifest_units[0].pub[0] ^= 1;
    ASSERT(!world_is_prospect_shell_reserve(&w, reserve));
    reserve->manifest_units[0].pub[0] ^= 1;
    cargo_pod_set_station_custody(reserve, 1);
    ASSERT(!world_is_prospect_shell_reserve(&w, reserve));
    cargo_pod_clear_station_custody(reserve);
    int duplicate = test_spawn_frame_pod(&w, v2(8000, 8000), 1);
    ASSERT(duplicate >= 0);
    w.cargo_pods[duplicate].manifest_units[0] = expected;
    ASSERT(!world_is_prospect_shell_reserve(&w, reserve));
    w.cargo_pods[duplicate].active = false;
    ASSERT(world_is_prospect_shell_reserve(&w, reserve));
    ASSERT_EQ_INT(reserve->quantity, 4);
    ASSERT_EQ_INT(station_module_flow_diag(st, furnace), STATION_FLOW_DIAG_NO_INPUT);
    step_furnace_smelting(&w, SIM_DT);
    ASSERT_EQ_INT(station_module_flow_diag(st, furnace), STATION_FLOW_DIAG_RUNNING);
    for (int i = 0; i < 600 && ore->active; i++)
        step_furnace_smelting(&w, SIM_DT);
    ASSERT(!ore->active);
    ASSERT_EQ_INT(reserve->quantity, 3);
    const cargo_pod_t *output = test_first_exact_pod_with_units(
        &w, COMMODITY_FERRITE_INGOT, 4);
    ASSERT(output && output->has_shell_frame);
    ASSERT(memcmp(&output->shell_frame, &expected, sizeof(expected)) == 0);
    ASSERT(!cargo_receipt_evaluate_physical_origin_at_station(
        &w, 0, &output->shell_frame).accepted);
    ASSERT(cargo_receipt_evaluate_physical_origin_at_station(
        &w, 0, &output->manifest_units[0]).accepted);
    ASSERT(st->chain_event_count == before + 4);
}

TEST(test_furnace_physical_smelt_append_failure_is_inert) {
    WORLD_DECL;
    const chain_log_test_fault_point_t faults[] = {
        CHAIN_LOG_TEST_FAULT_WRITE,
        CHAIN_LOG_TEST_FAULT_FLUSH,
    };
    for (int failure_case = 0; failure_case < 3; failure_case++) {
    if (failure_case > 0)
        chain_log_reset(&w.stations[0]);
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++)
        w.npc_ships[i].active = false;

    station_t *st = &w.stations[0];
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        st->arm_speed[arm] = 0.0f;
        st->arm_rotation[arm] = 0.0f;
    }
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));
    ASSERT(test_set_station_finished_units(st, COMMODITY_FRAME, 0));

    vec2 smelt_target = st->pos;
    ASSERT(test_station_smelt_endpoint_for_ore(
        st, COMMODITY_FERRITE_ORE, &smelt_target));
    int furnace_idx = -1;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_FURNACE &&
            module_instance_input_ore(&st->modules[i]) ==
                COMMODITY_FERRITE_ORE) {
            furnace_idx = i;
            break;
        }
    }
    ASSERT(furnace_idx >= 0);

    vec2 shell_pos = module_world_pos_ring(
        st, st->modules[furnace_idx].ring,
        st->modules[furnace_idx].slot);
    vec2 outward = v2_norm(v2_sub(shell_pos, st->pos));
    shell_pos = v2_add(
        shell_pos, v2_scale(
            outward, STATION_MODULE_COL_RADIUS + 18.0f + 8.0f));
    int shell_pod = test_spawn_frame_pod(&w, shell_pos, 1);
    ASSERT(shell_pod >= 0);
    ASSERT(test_anchor_pod_legacy_cargo(&w, 0, shell_pod));
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, shell_pod, 0, furnace_idx));
    ASSERT(cargo_pod_module_tractor_anchor(&w, &w.cargo_pods[shell_pod],
                                         0, furnace_idx, &w.cargo_pods[shell_pod].pos));
    ASSERT(cargo_pod_module_tractor_arrived(&w, &w.cargo_pods[shell_pod], 0, furnace_idx));

    int frag = test_spawn_smelt_fragment(
        &w, COMMODITY_FERRITE_ORE, 4.0f, smelt_target);
    ASSERT(frag >= 0);
    step_furnace_smelting(&w, 0.0f);
    w.asteroids[frag].smelt_progress = 1.0f;

    cargo_pod_t shell_before = w.cargo_pods[shell_pod];
    uint64_t events_before = st->chain_event_count;
    int outputs_before =
        test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT);

    if (failure_case < 2) {
        chain_log_test_fault_inject(
            faults[failure_case], CHAIN_EVT_SMELT, 1);
    } else {
        st->chain_append_blocked = true;
    }
    step_furnace_smelting(&w, 0.0f);
    chain_log_test_fault_clear();

    ASSERT(w.asteroids[frag].active);
    ASSERT_EQ_FLOAT(w.asteroids[frag].ore, 4.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[frag].smelt_progress, 1.0f, 0.001f);
    ASSERT(memcmp(&w.cargo_pods[shell_pod], &shell_before,
                  sizeof(shell_before)) == 0);
    ASSERT_EQ_INT(test_count_exact_pod_units(
                      &w, COMMODITY_FERRITE_INGOT),
                  outputs_before);
    ASSERT_EQ_INT((int)st->chain_event_count, (int)events_before);
    ASSERT(st->chain_append_blocked);
    }
}

TEST(test_autopilot_routes_towed_fragment_to_smelt_even_near_station) {
    WORLD_DECL;
    world_reset(&w);

    station_t *prospect = &w.stations[0];
    vec2 smelt_target = prospect->pos;
    ASSERT(test_station_smelt_endpoint_for_ore(prospect, COMMODITY_FERRITE_ORE,
                                               &smelt_target));

    server_player_t *sp = &w.players[0];
    test_prepare_autopilot_player(&w, sp);
    sp->docked = false;
    sp->current_station = 0;
    sp->nearby_station = 0;
    sp->in_dock_range = true;
    sp->ship->pos = v2_add(prospect->pos, v2(80.0f, 0.0f));
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->autopilot_state = AUTOPILOT_STEP_FIND_TARGET;
    ASSERT(test_attach_towed_fragment(&w, sp, COMMODITY_FERRITE_ORE,
                                      v2_add(sp->ship->pos, v2(35.0f, 0.0f))) >= 0);

    step_autopilot(&w, sp, SIM_DT);

    ASSERT_EQ_INT(sp->autopilot_state, AUTOPILOT_STEP_RETURN_TO_REFINERY);

    step_autopilot(&w, sp, SIM_DT);
    ASSERT_EQ_INT(sp->autopilot_state, AUTOPILOT_STEP_RETURN_TO_REFINERY);
    ASSERT(sp->input.tractor_hold);
}

TEST(test_autopilot_does_not_mix_ore_fragments_while_returning) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    server_player_t *sp = &w.players[0];
    test_prepare_autopilot_player(&w, sp);
    sp->docked = false;
    sp->ship->pos = v2_add(w.stations[0].pos, v2(3000.0f, 0.0f));
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->autopilot_state = AUTOPILOT_STEP_RETURN_TO_REFINERY;

    ASSERT(test_attach_towed_fragment(&w, sp, COMMODITY_CRYSTAL_ORE,
                                      v2_add(sp->ship->pos, v2(35.0f, 0.0f))) >= 0);
    int ferrite = test_spawn_collectible_fragment(
        &w, COMMODITY_FERRITE_ORE, v2_add(sp->ship->pos, v2(20.0f, 0.0f)));
    ASSERT(ferrite >= 0);

    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(sp->ship->towed_count, 1);
    for (int t = 0; t < sp->ship->towed_count; t++)
        ASSERT(sp->ship->towed_fragments[t] != ferrite);
    ASSERT(w.asteroids[ferrite].active);
}

TEST(test_autopilot_smelt_delivery_preempts_repair_dock) {
    WORLD_DECL;
    world_reset(&w);

    station_t *prospect = &w.stations[0];
    vec2 smelt_target = prospect->pos;
    ASSERT(test_station_smelt_endpoint_for_ore(prospect, COMMODITY_FERRITE_ORE,
                                               &smelt_target));

    server_player_t *sp = &w.players[0];
    test_prepare_autopilot_player(&w, sp);
    sp->docked = false;
    sp->current_station = 0;
    sp->nearby_station = 0;
    sp->in_dock_range = true;
    sp->ship->pos = smelt_target;
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->ship->hull = ship_max_hull(sp->ship) * 0.45f;
    sp->autopilot_state = AUTOPILOT_STEP_RETURN_TO_REFINERY;
    ASSERT(test_attach_towed_fragment(&w, sp, COMMODITY_FERRITE_ORE,
                                      v2_add(smelt_target, v2(35.0f, 0.0f))) >= 0);

    step_autopilot(&w, sp, SIM_DT);

    ASSERT_EQ_INT(sp->autopilot_state, AUTOPILOT_STEP_RETURN_TO_REFINERY);
    ASSERT(sp->input.tractor_hold);
    ASSERT(!sp->input.interact);
}

TEST(test_fragment_smelt_full_stock_still_emits_pod) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    station_t *prospect = &w.stations[0];
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        prospect->arm_speed[arm] = 0.0f;
        prospect->arm_rotation[arm] = 0.0f;
    }

    ASSERT(test_set_station_finished_units(prospect, COMMODITY_FERRITE_INGOT,
                                           (int)MAX_PRODUCT_STOCK - 5));
    ASSERT(test_anchor_station_legacy_cargo(&w, 0));

    vec2 smelt_target = prospect->pos;
    ASSERT(test_station_smelt_endpoint_for_ore(prospect, COMMODITY_FERRITE_ORE,
                                               &smelt_target));

    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { frag = i; break; }
    }
    ASSERT(frag >= 0);

    asteroid_t *a = &w.asteroids[frag];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->ore = 12.0f;
    a->max_ore = 12.0f;
    a->radius = 8.0f;
    a->fracture_child = true;
    a->grade = (uint8_t)MINING_GRADE_COMMON;
    a->pos = smelt_target;

    int initial_count = station_finished_count(prospect, COMMODITY_FERRITE_INGOT);
    float initial_stock = station_inventory_amount(
        prospect, COMMODITY_FERRITE_INGOT);
    int initial_frames = station_finished_count(prospect, COMMODITY_FRAME);
    int initial_frame_pod_units =
        test_count_exact_pod_units(&w, COMMODITY_FRAME);
    ASSERT(initial_frame_pod_units > 0);
    int pod_units_before =
        test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT);
    for (int i = 0; i < 600 && w.asteroids[frag].active; i++)
        world_sim_step(&w, 1.0f / 120.0f);

    ASSERT(!w.asteroids[frag].active);
    ASSERT_EQ_INT(station_finished_count(prospect, COMMODITY_FERRITE_INGOT),
                  initial_count);
    ASSERT_EQ_FLOAT(station_inventory_amount(
                        prospect, COMMODITY_FERRITE_INGOT),
                    initial_stock + 12.0f, 0.001f);
    ASSERT_EQ_INT(station_finished_count(prospect, COMMODITY_FRAME),
                  initial_frames);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FRAME),
                  initial_frame_pod_units - 1);
    ASSERT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT) >=
           pod_units_before + 12);
}

TEST(test_fragment_smelt_at_full_stock_keeps_station_stock_and_emits_pod) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    station_t *prospect = &w.stations[0];
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        prospect->arm_speed[arm] = 0.0f;
        prospect->arm_rotation[arm] = 0.0f;
    }

    ASSERT(test_set_station_finished_units(prospect, COMMODITY_FERRITE_INGOT,
                                           (int)MAX_PRODUCT_STOCK));
    ASSERT(test_anchor_station_legacy_cargo(&w, 0));

    vec2 smelt_target = prospect->pos;
    ASSERT(test_station_smelt_endpoint_for_ore(prospect, COMMODITY_FERRITE_ORE,
                                               &smelt_target));

    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { frag = i; break; }
    }
    ASSERT(frag >= 0);

    asteroid_t *a = &w.asteroids[frag];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->ore = 12.0f;
    a->max_ore = 12.0f;
    a->radius = 8.0f;
    a->fracture_child = true;
    a->grade = (uint8_t)MINING_GRADE_COMMON;
    a->pos = smelt_target;

    int initial_count = station_finished_count(prospect, COMMODITY_FERRITE_INGOT);
    float initial_stock = station_inventory_amount(
        prospect, COMMODITY_FERRITE_INGOT);
    int initial_frames = station_finished_count(prospect, COMMODITY_FRAME);
    int initial_frame_pod_units =
        test_count_exact_pod_units(&w, COMMODITY_FRAME);
    ASSERT(initial_frame_pod_units > 0);
    int pod_units_before =
        test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT);
    for (int i = 0; i < 600 && w.asteroids[frag].active; i++)
        world_sim_step(&w, 1.0f / 120.0f);

    ASSERT(!w.asteroids[frag].active);
    ASSERT_EQ_INT(station_finished_count(prospect, COMMODITY_FERRITE_INGOT),
                  initial_count);
    ASSERT_EQ_FLOAT(station_inventory_amount(
                        prospect, COMMODITY_FERRITE_INGOT),
                    initial_stock + 12.0f, 0.001f);
    ASSERT_EQ_INT(station_finished_count(prospect, COMMODITY_FRAME),
                  initial_frames);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FRAME),
                  initial_frame_pod_units - 1);
    ASSERT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT) >=
           pod_units_before + 12);
}

TEST(test_neural_npc_assignment_preserves_miner_hull_for_hauler_work) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_MINER,
                                         HULL_CLASS_NPC_MINER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    ship_asset_t *asset = world_ship_asset_by_id(&w, npc->ship_asset_id);
    ASSERT(asset != NULL);
    ASSERT_EQ_INT(asset->hull_class, HULL_CLASS_NPC_MINER);
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    ASSERT_EQ_INT(npc->brain_mode, SERVER_BRAIN_MODE_NEURAL_FLIGHT);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 2));
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 25.0f,
        .target_index = -1,
        .claimed_by = -1,
    };
    test_clear_knowledge(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    ASSERT(test_add_known_contract(&npc->ship->knowledge, &(contract_summary_t){
        .active = true,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 25.0f,
    }));

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_MINER);
    ASSERT_EQ_INT(npc->ship->hull_class, HULL_CLASS_NPC_MINER);
    ASSERT_EQ_INT(asset->hull_class, HULL_CLASS_NPC_MINER);
    ASSERT_EQ_INT(asset->ship->hull_class, HULL_CLASS_NPC_MINER);
}

TEST(test_neural_npc_assignment_keeps_mining_over_weak_haul_offer) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_MINER,
                                         HULL_CLASS_NPC_MINER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 2));
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 1.0f,
        .target_index = -1,
        .claimed_by = -1,
    };
    ASSERT(test_add_known_contract(&npc->ship->knowledge, &(contract_summary_t){
        .active = true,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 1.0f,
    }));

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_MINER);
    ASSERT_EQ_INT(npc->ship->hull_class, HULL_CLASS_NPC_MINER);
    ASSERT_EQ_FLOAT(npc->ship->cargo[COMMODITY_FERRITE_INGOT], 0.0f, 0.001f);
}

TEST(test_neural_npc_assignment_uses_hauler_hull_for_scaffold_tow) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int c = 0; c < COMMODITY_COUNT; c++)
        w.stations[0]._inventory_cache[c] = MAX_PRODUCT_STOCK;
    for (int c = 0; c < COMMODITY_RAW_ORE_COUNT; c++)
        w.stations[0]._inventory_cache[c] = REFINERY_HOPPER_CAPACITY;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    int plan_slot = SIGNAL_FIRST_OUTPOST_INDEX;
    w.stations[plan_slot].planned = true;
    w.stations[plan_slot].pos = v2_add(w.stations[1].pos, v2(4000.0f, 0.0f));

    vec2 near_kepler = v2_add(w.stations[1].pos, v2(200.0f, 0.0f));
    int sc_idx = spawn_scaffold(&w, MODULE_SIGNAL_RELAY, near_kepler, 0);
    ASSERT(sc_idx >= 0);
    w.scaffolds[sc_idx].state = SCAFFOLD_LOOSE;
    world_scaffold_clear_tractor(&w, sc_idx);

    int slot = test_claim_fresh_npc_hull(&w, 1, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    npc->ship->pos = w.stations[1].pos;
    ship_t *ship = world_npc_ship_for(&w, slot);
    ASSERT(ship != NULL);
    ship->pos = npc->ship->pos;

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->ship->hull_class, HULL_CLASS_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_ASTEROID);
    ASSERT_EQ_INT(npc->target_asteroid, sc_idx);
    ASSERT_EQ_INT(npc->pickup_action, 0xfe);
    bool selected_tow = false;
    for (int i = 0; i < npc->job_diag_count && i < 4; i++) {
        if (npc->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_TOW &&
            npc->job_diag_selected[i] >= 200 &&
            npc->job_diag_hint[i] == (uint16_t)sc_idx) {
            ASSERT(npc->job_diag_factor_hologram[i] > 0);
            ASSERT_EQ_INT(npc->job_diag_memory_kind[i],
                          MARKET_MEMORY_SCAFFOLD_PRESSURE);
            ASSERT(npc->job_diag_memory_station[i] < MAX_STATIONS);
            selected_tow = true;
            break;
        }
    }
    ASSERT(selected_tow);
}

TEST(test_neural_npc_assignment_switches_worker_to_scout_for_fracture_work) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    int asteroid = 0;
    memset(&w.asteroids[asteroid], 0, sizeof(w.asteroids[asteroid]));
    w.asteroids[asteroid].active = true;
    w.asteroids[asteroid].tier = ASTEROID_TIER_M;
    w.asteroids[asteroid].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[asteroid].ore = 40.0f;
    w.asteroids[asteroid].max_ore = 40.0f;
    w.asteroids[asteroid].radius = 48.0f;
    w.asteroids[asteroid].pos = v2_add(w.stations[0].pos, v2(800.0f, 0.0f));
    w.asteroids[asteroid].rock_pub[30] = 0x5c;
    w.asteroids[asteroid].rock_pub[31] = 0x01;

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_FRACTURE,
        .station_index = 0,
        .commodity = COMMODITY_FERRITE_ORE,
        .quantity_needed = 1.0f,
        .base_price = 250.0f,
        .target_index = asteroid,
        .target_pos = w.asteroids[asteroid].pos,
        .claimed_by = -1,
    };
    contract_set_target_pub_from_asteroid(&w.contracts[0],
                                          &w.asteroids[asteroid]);

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_MINER,
                                         HULL_CLASS_NPC_MINER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_MINER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_ASTEROID);
    ASSERT_EQ_INT(npc->target_asteroid, asteroid);
    bool selected_scout = false;
    for (int i = 0; i < npc->job_diag_count && i < 4; i++) {
        if (npc->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_SCOUT &&
            npc->job_diag_selected[i] >= 200 &&
            npc->job_diag_hint[i] == (uint16_t)asteroid) {
            selected_scout = true;
            ASSERT_EQ_INT(npc->job_diag_reason[i],
                          INSPECT_JOB_REASON_DISTRESS_SIGNAL);
            ASSERT(npc->job_diag_factor_proof[i] > 0);
        }
    }
    ASSERT(selected_scout);
}

TEST(test_neural_npc_assignment_repairs_damaged_worker_from_shared_offer) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_REPAIR_KIT, 20));
    int before_kits = station_finished_count(&w.stations[0],
                                             COMMODITY_REPAIR_KIT);

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_MINER,
                                         HULL_CLASS_NPC_MINER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 1.5f * SIM_DT;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    ship_t *ship = world_npc_ship_for(&w, slot);
    ASSERT(ship != NULL);
    npc->ship->hull_class = HULL_CLASS_NPC_MINER;
    ship->hull_class = HULL_CLASS_NPC_MINER;
    ship->hull = npc_max_hull(npc) - 12.0f;

    market_memory_t supply = {0};
    ASSERT(market_memory_from_station_supply(&w.stations[0],
                                             0,
                                             COMMODITY_REPAIR_KIT,
                                             12,
                                             &supply));
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&supply, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    /* The assignment gets its turn as the dock timer expires. */
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(station_finished_count(&w.stations[0],
                                         COMMODITY_REPAIR_KIT), before_kits);
    step_npc_ships(&w, SIM_DT);

    ASSERT(ship->hull > npc_max_hull(npc) - 12.0f);
    ASSERT(npc->hnn_market_mem.experience_count > 0);
    ASSERT_EQ_INT(station_finished_count(&w.stations[0],
                                         COMMODITY_REPAIR_KIT),
                  before_kits - 12);
    bool selected_repair = false;
    for (int i = 0; i < npc->job_diag_count && i < 4; i++) {
        if (npc->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_REPAIR &&
            npc->job_diag_selected[i] >= 200) {
            selected_repair = true;
            ASSERT_EQ_INT(npc->job_diag_reason[i],
                          INSPECT_JOB_REASON_REPAIR_NEED);
            ASSERT_EQ_INT(npc->job_diag_commodity[i], COMMODITY_REPAIR_KIT);
            ASSERT(npc->job_diag_factor_hologram[i] > 0);
            ASSERT_EQ_INT(npc->job_diag_memory_kind[i],
                          MARKET_MEMORY_SUPPLY);
            ASSERT_EQ_INT(npc->job_diag_memory_station[i], 0);
        }
    }
    ASSERT(selected_repair);
}

TEST(test_neural_npc_assignment_executes_delivery_proof_offer) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT, 2));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_DELIVERY,
        .station_index = 2,
        .target_index = 0,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 1.0f,
        .base_price = 500.0f,
        .claimed_by = -1,
    };
    w.contracts[0].proof_flags = CONTRACT_PROOF_REQUIRE_PROOF;

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ship_t *ship = world_npc_ship_for(&w, slot);
    ASSERT(ship != NULL);
    ASSERT(contract_fit_manifest_count(&w.contracts[0], &ship->manifest) > 0);

    delivery_shipment_t *shipment = NULL;
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        if (w.delivery_shipments[i].active &&
            w.delivery_shipments[i].contract_index == 0 &&
            w.delivery_shipments[i].debtor_player == (uint8_t)(MAX_PLAYERS + slot)) {
            shipment = &w.delivery_shipments[i];
            break;
        }
    }
    ASSERT(shipment != NULL);
    ASSERT_EQ_INT(shipment->status, DELIVERY_SHIPMENT_PICKED_UP);
    ASSERT_EQ_INT(shipment->origin_station, 0);
    ASSERT_EQ_INT(shipment->destination_station, 2);
    ASSERT_EQ_INT(shipment->quantity_bound, 1);

    bool selected_proof = false;
    for (int i = 0; i < npc->job_diag_count && i < 4; i++) {
        if (npc->job_diag_kind[i] ==
                (uint8_t)INSPECT_DIAG_JOB_DELIVER_PROOF &&
            npc->job_diag_selected[i] >= 200 &&
            npc->job_diag_source[i] == 0 &&
            npc->job_diag_dest[i] == 2) {
            selected_proof = true;
            ASSERT_EQ_INT(npc->job_diag_reason[i],
                          INSPECT_JOB_REASON_DELIVERY_PROOF);
            ASSERT_EQ_INT(npc->job_diag_commodity[i],
                          COMMODITY_FERRITE_INGOT);
            ASSERT(npc->job_diag_factor_proof[i] > 0);
        }
    }
    ASSERT(selected_proof);

    npc->dest_station = 2;
    npc->state = NPC_STATE_UNLOADING;
    npc->state_timer = 0.0f;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(shipment->status, DELIVERY_SHIPMENT_DELIVERED);
    ASSERT_EQ_INT(shipment->quantity_delivered, 1);
    ASSERT_EQ_INT(contract_fit_manifest_count(&w.contracts[0],
                                              &w.stations[2].manifest), 1);
    ASSERT_EQ_INT(w.contracts[0].active, true);
    ASSERT_EQ_FLOAT(w.contracts[0].quantity_needed, 0.0f, 0.001f);

    npc->dest_station = 0;
    npc->state = NPC_STATE_UNLOADING;
    npc->state_timer = 0.0f;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(shipment->status, DELIVERY_SHIPMENT_CLEARED);
    ASSERT_EQ_INT(w.contracts[0].active, false);
}

TEST(test_neural_npc_assignment_uses_market_memory_demand) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 2));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 25.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    market_memory_t memory = {0};
    ASSERT(market_memory_from_contract_summary(
        &(contract_summary_t){
            .active = true,
            .action = (uint8_t)w.contracts[0].action,
            .station_index = w.contracts[0].station_index,
            .commodity = (uint8_t)w.contracts[0].commodity,
            .quantity_needed = w.contracts[0].quantity_needed,
            .base_price = w.contracts[0].base_price,
            .age_at_copy = w.contracts[0].age,
        },
        &memory));
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&memory, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->ship->hull_class, HULL_CLASS_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->dest_station, 1);
    ASSERT(knowledge_view_contract_count(&npc->ship->knowledge) >= 1);
    ASSERT(ship_finished_count(npc->ship, COMMODITY_FERRITE_INGOT) > 0);
}

TEST(test_hauler_assignment_weights_route_memory) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    /* Equalize distance so the route memories, not map geometry, decide. */
    w.stations[0].pos = v2(0.0f, 0.0f);
    w.stations[1].pos = v2(1000.0f, 0.0f);
    w.stations[2].pos = v2(1000.0f, 0.0f);

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 4));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    for (int i = 0; i < 2; i++) {
        int dest = i == 0 ? 1 : 2;
        w.contracts[i] = (contract_t){
            .active = true,
            .action = CONTRACT_TRACTOR,
            .station_index = (uint8_t)dest,
            .commodity = COMMODITY_FERRITE_INGOT,
            .quantity_needed = 2.0f,
            .base_price = 25.0f,
            .target_index = -1,
            .claimed_by = -1,
        };
        ASSERT(test_add_known_contract(&npc->ship->knowledge, &(contract_summary_t){
            .active = true,
            .action = (uint8_t)CONTRACT_TRACTOR,
            .station_index = (uint8_t)dest,
            .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
            .quantity_needed = 2.0f,
            .base_price = 25.0f,
        }));
    }

    const market_memory_t danger = {
        .active = true,
        .memory_kind = (uint8_t)MARKET_MEMORY_ROUTE_DANGER,
        .station_a = 1,
        .station_b = 0,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .confidence = 255,
        .salience = 255,
        .quantity_hint = 20,
        .observed_tick = 10,
        .subject_nonce = 0xA1,
    };
    const market_memory_t success = {
        .active = true,
        .memory_kind = (uint8_t)MARKET_MEMORY_ROUTE_SUCCESS,
        .station_a = 2,
        .station_b = 0,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .confidence = 255,
        .salience = 255,
        .quantity_hint = 2,
        .observed_tick = 11,
        .subject_nonce = 0xB2,
    };
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&danger, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);
    ASSERT(knowledge_item_from_market_memory(&success, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->dest_station, 2);
    bool found_route_diag = false;
    for (int i = 0; i < npc->job_diag_count && i < 4; i++) {
        if (npc->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_HAUL &&
            npc->job_diag_selected[i] >= 200 &&
            npc->job_diag_dest[i] == 2) {
            found_route_diag = true;
            ASSERT_EQ_INT(npc->job_diag_reason[i],
                          INSPECT_JOB_REASON_ROUTE_MEMORY);
            ASSERT_EQ_INT(npc->job_diag_memory_kind[i],
                          MARKET_MEMORY_ROUTE_SUCCESS);
            ASSERT_EQ_INT(npc->job_diag_proof_kind[i],
                          INSPECT_JOB_PROOF_SUBJECT_HASH);
        }
    }
    ASSERT(found_route_diag);
}

TEST(test_hauler_assignment_explains_selected_route_risk_memory) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    w.stations[0].pos = v2(0.0f, 0.0f);
    w.stations[1].pos = v2(1000.0f, 0.0f);

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 4));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 45.0f,
        .target_index = -1,
        .claimed_by = -1,
    };
    ASSERT(test_add_known_contract(&npc->ship->knowledge, &(contract_summary_t){
        .active = true,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 45.0f,
    }));

    const market_memory_t danger = {
        .active = true,
        .memory_kind = (uint8_t)MARKET_MEMORY_ROUTE_DANGER,
        .station_a = 1,
        .station_b = 0,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .confidence = 255,
        .salience = 255,
        .quantity_hint = 20,
        .observed_tick = 10,
        .subject_nonce = 0xE1,
    };
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&danger, &item));
    item.witness_hash[0] = 0x44;
    item.witness_hash[1] = 0x55;
    item.witness_hash[2] = 0x66;
    item.witness_hash[3] = 0x77;
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->dest_station, 1);
    bool found_risk_diag = false;
    for (int i = 0; i < npc->job_diag_count && i < 4; i++) {
        if (npc->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_HAUL &&
            npc->job_diag_selected[i] >= 200 &&
            npc->job_diag_dest[i] == 1) {
            found_risk_diag = true;
            ASSERT_EQ_INT(npc->job_diag_reason[i],
                          INSPECT_JOB_REASON_ROUTE_RISK);
            ASSERT_EQ_INT(npc->job_diag_memory_kind[i],
                          MARKET_MEMORY_ROUTE_DANGER);
            ASSERT_EQ_INT(npc->job_diag_proof_kind[i],
                          INSPECT_JOB_PROOF_WITNESS_HASH);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][0], 0x44);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][1], 0x55);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][2], 0x66);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][3], 0x77);
        }
    }
    ASSERT(found_risk_diag);
}

TEST(test_risky_hauler_dispatch_emits_escort_route_reputation) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    w.stations[0].pos = v2(0.0f, 0.0f);
    w.stations[1].pos = v2(1000.0f, 0.0f);

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 4));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 45.0f,
        .target_index = -1,
        .claimed_by = -1,
    };
    ASSERT(test_add_known_contract(&npc->ship->knowledge, &(contract_summary_t){
        .active = true,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 45.0f,
    }));

    const market_memory_t danger = {
        .active = true,
        .memory_kind = (uint8_t)MARKET_MEMORY_ROUTE_DANGER,
        .station_a = 1,
        .station_b = 0,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .confidence = 255,
        .salience = 255,
        .quantity_hint = 20,
        .observed_tick = 10,
        .subject_nonce = 0xE2,
    };
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&danger, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->dest_station, 1);
    market_memory_t escort = {0};
    ASSERT(test_view_has_market_memory(&npc->ship->knowledge,
                                       (uint8_t)MARKET_MEMORY_ROUTE_REPUTATION,
                                       1, 0,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       &escort));
    ASSERT_EQ_INT(escort.action, CONTRACT_TRACTOR);
    ASSERT(escort.quantity_hint >= 3);
    ASSERT(test_view_has_market_memory(&w.stations[0].knowledge,
                                       (uint8_t)MARKET_MEMORY_ROUTE_REPUTATION,
                                       1, 0,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       NULL));
}

TEST(test_route_safety_proof_offsets_route_risk_diagnostic) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    w.stations[0].pos = v2(0.0f, 0.0f);
    w.stations[1].pos = v2(1000.0f, 0.0f);

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 4));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 45.0f,
        .target_index = -1,
        .claimed_by = -1,
    };
    ASSERT(test_add_known_contract(&npc->ship->knowledge, &(contract_summary_t){
        .active = true,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 45.0f,
    }));

    const market_memory_t danger = {
        .active = true,
        .memory_kind = (uint8_t)MARKET_MEMORY_ROUTE_DANGER,
        .station_a = 1,
        .station_b = 0,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .confidence = 255,
        .salience = 255,
        .quantity_hint = 20,
        .observed_tick = 10,
        .subject_nonce = 0xE3,
    };
    const market_memory_t patrol = {
        .active = true,
        .memory_kind = (uint8_t)MARKET_MEMORY_ROUTE_REPUTATION,
        .station_a = 1,
        .station_b = 0,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .confidence = 255,
        .salience = 255,
        .quantity_hint = 24,
        .observed_tick = 11,
        .subject_nonce = 0xE4,
    };
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&danger, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);
    ASSERT(knowledge_item_from_market_memory(&patrol, &item));
    item.chain_anchor[0] = 0x91;
    item.chain_anchor[1] = 0x92;
    item.chain_anchor[2] = 0x93;
    item.chain_anchor[3] = 0x94;
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->dest_station, 1);
    bool found_safety_diag = false;
    for (int i = 0; i < npc->job_diag_count && i < 4; i++) {
        if (npc->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_HAUL &&
            npc->job_diag_selected[i] >= 200 &&
            npc->job_diag_dest[i] == 1) {
            found_safety_diag = true;
            ASSERT_EQ_INT(npc->job_diag_reason[i],
                          INSPECT_JOB_REASON_ROUTE_MEMORY);
            ASSERT_EQ_INT(npc->job_diag_memory_kind[i],
                          MARKET_MEMORY_ROUTE_REPUTATION);
            ASSERT_EQ_INT(npc->job_diag_proof_kind[i],
                          INSPECT_JOB_PROOF_CHAIN_ANCHOR);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][0], 0x91);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][1], 0x92);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][2], 0x93);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][3], 0x94);
        }
    }
    ASSERT(found_safety_diag);
}

TEST(test_hauler_assignment_weights_delivery_receipt_memory) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    w.stations[0].pos = v2(0.0f, 0.0f);
    w.stations[1].pos = v2(1000.0f, 0.0f);
    w.stations[2].pos = v2(1000.0f, 0.0f);

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 4));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    for (int i = 0; i < 2; i++) {
        int dest = i == 0 ? 1 : 2;
        w.contracts[i] = (contract_t){
            .active = true,
            .action = CONTRACT_TRACTOR,
            .station_index = (uint8_t)dest,
            .commodity = COMMODITY_FERRITE_INGOT,
            .quantity_needed = 2.0f,
            .base_price = 25.0f,
            .target_index = -1,
            .claimed_by = -1,
        };
        ASSERT(test_add_known_contract(&npc->ship->knowledge, &(contract_summary_t){
            .active = true,
            .action = (uint8_t)CONTRACT_TRACTOR,
            .station_index = (uint8_t)dest,
            .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
            .quantity_needed = 2.0f,
            .base_price = 25.0f,
        }));
    }

    const market_memory_t danger = {
        .active = true,
        .memory_kind = (uint8_t)MARKET_MEMORY_ROUTE_DANGER,
        .station_a = 1,
        .station_b = 0,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .action = (uint8_t)CONTRACT_TRACTOR,
        .confidence = 255,
        .salience = 255,
        .quantity_hint = 20,
        .observed_tick = 10,
        .subject_nonce = 0xC1,
    };
    const market_memory_t receipt = {
        .active = true,
        .memory_kind = (uint8_t)MARKET_MEMORY_DELIVERY_RECEIPT,
        .station_a = 2,
        .station_b = 0,
        .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
        .action = (uint8_t)CONTRACT_DELIVERY,
        .confidence = 255,
        .salience = 255,
        .quantity_hint = 2,
        .observed_tick = 11,
        .subject_nonce = 0xD2,
    };
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&danger, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);
    ASSERT(knowledge_item_from_market_memory(&receipt, &item));
    item.chain_anchor[0] = 0xA7;
    item.chain_anchor[1] = 0xB8;
    item.chain_anchor[2] = 0xC9;
    item.chain_anchor[3] = 0xDA;
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->dest_station, 2);
    bool found_receipt_diag = false;
    for (int i = 0; i < npc->job_diag_count && i < 4; i++) {
        if (npc->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_HAUL &&
            npc->job_diag_selected[i] >= 200 &&
            npc->job_diag_dest[i] == 2) {
            found_receipt_diag = true;
            ASSERT_EQ_INT(npc->job_diag_reason[i],
                          INSPECT_JOB_REASON_RECEIPT_PROOF);
            ASSERT_EQ_INT(npc->job_diag_memory_kind[i],
                          MARKET_MEMORY_DELIVERY_RECEIPT);
            ASSERT_EQ_INT(npc->job_diag_proof_kind[i],
                          INSPECT_JOB_PROOF_CHAIN_ANCHOR);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][0], 0xA7);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][1], 0xB8);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][2], 0xC9);
            ASSERT_EQ_INT(npc->job_diag_proof_prefix[i][3], 0xDA);
        }
    }
    ASSERT(found_receipt_diag);
}

TEST(test_hauler_assignment_weights_route_reputation_memory) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    w.stations[0].pos = v2(0.0f, 0.0f);
    w.stations[1].pos = v2(1000.0f, 0.0f);
    w.stations[2].pos = v2(1000.0f, 0.0f);

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 4));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    for (int i = 0; i < 2; i++) {
        int dest = i == 0 ? 1 : 2;
        w.contracts[i] = (contract_t){
            .active = true,
            .action = CONTRACT_TRACTOR,
            .station_index = (uint8_t)dest,
            .commodity = COMMODITY_FERRITE_INGOT,
            .quantity_needed = 2.0f,
            .base_price = 25.0f,
            .target_index = -1,
            .claimed_by = -1,
        };
        ASSERT(test_add_known_contract(&npc->ship->knowledge, &(contract_summary_t){
            .active = true,
            .action = (uint8_t)CONTRACT_TRACTOR,
            .station_index = (uint8_t)dest,
            .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
            .quantity_needed = 2.0f,
            .base_price = 25.0f,
        }));
    }

    market_memory_t memory = {0};
    knowledge_item_t item;
    ASSERT(market_memory_from_route_reputation(0, 1,
                                               COMMODITY_FERRITE_INGOT,
                                               4,
                                               40.0f,
                                               12,
                                               true,
                                               &memory));
    ASSERT(knowledge_item_from_market_memory(&memory, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);
    ASSERT(market_memory_from_route_reputation(0, 2,
                                               COMMODITY_FERRITE_INGOT,
                                               4,
                                               80.0f,
                                               13,
                                               false,
                                               &memory));
    ASSERT(knowledge_item_from_market_memory(&memory, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->dest_station, 2);
}

TEST(test_hauler_assignment_weights_station_trust_memory) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    w.stations[0].pos = v2(0.0f, 0.0f);
    w.stations[1].pos = v2(1000.0f, 0.0f);
    w.stations[2].pos = v2(1000.0f, 0.0f);

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 4));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    for (int i = 0; i < 2; i++) {
        int dest = i == 0 ? 1 : 2;
        w.contracts[i] = (contract_t){
            .active = true,
            .action = CONTRACT_TRACTOR,
            .station_index = (uint8_t)dest,
            .commodity = COMMODITY_FERRITE_INGOT,
            .quantity_needed = 2.0f,
            .base_price = 25.0f,
            .target_index = -1,
            .claimed_by = -1,
        };
        ASSERT(test_add_known_contract(&npc->ship->knowledge, &(contract_summary_t){
            .active = true,
            .action = (uint8_t)CONTRACT_TRACTOR,
            .station_index = (uint8_t)dest,
            .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
            .quantity_needed = 2.0f,
            .base_price = 25.0f,
        }));
    }

    market_memory_t trust = {0};
    ASSERT(market_memory_from_station_trust(2,
                                            (uint8_t)CONTRACT_TRACTOR,
                                            COMMODITY_FERRITE_INGOT,
                                            8,
                                            200.0f,
                                            15,
                                            &trust));
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&trust, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->dest_station, 2);
    bool found_trust_diag = false;
    for (int i = 0; i < npc->job_diag_count && i < 4; i++) {
        if (npc->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_HAUL &&
            npc->job_diag_selected[i] >= 200 &&
            npc->job_diag_dest[i] == 2) {
            found_trust_diag = true;
            ASSERT(npc->job_diag_factor_proof[i] > 0);
        }
    }
    ASSERT(found_trust_diag);
}

TEST(test_hauler_assignment_weights_supply_memory) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_REPAIR_KIT,
                                           (int)HAULER_RESERVE + 1));
    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 8));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));

    const commodity_t commodities[2] = {
        COMMODITY_REPAIR_KIT,
        COMMODITY_FERRITE_INGOT,
    };
    for (int i = 0; i < 2; i++) {
        w.contracts[i] = (contract_t){
            .active = true,
            .action = CONTRACT_TRACTOR,
            .station_index = 1,
            .commodity = commodities[i],
            .quantity_needed = 1.0f,
            .base_price = 25.0f,
            .target_index = -1,
            .claimed_by = -1,
        };
        ASSERT(test_add_known_contract(&npc->ship->knowledge, &(contract_summary_t){
            .active = true,
            .action = (uint8_t)CONTRACT_TRACTOR,
            .station_index = 1,
            .commodity = (uint8_t)commodities[i],
            .quantity_needed = 1.0f,
            .base_price = 25.0f,
        }));
    }

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT(ship_finished_count(npc->ship, COMMODITY_FERRITE_INGOT) > 0);
    ASSERT_EQ_INT(ship_finished_count(npc->ship, COMMODITY_REPAIR_KIT), 0);
}

TEST(test_hauler_uses_remote_supply_memory_for_pickup) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT, 0));
    ASSERT(test_set_station_finished_units(&w.stations[1],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 3));
    ASSERT(test_set_station_finished_units(&w.stations[2],
                                           COMMODITY_FERRITE_INGOT, 0));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    w.stations[1].pos = v2(1000.0f, 0.0f);
    w.stations[2].pos = v2(1000.0f, 0.0f);

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 2,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 400.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    market_memory_t demand = {0};
    ASSERT(market_memory_from_contract_summary(
        &(contract_summary_t){
            .active = true,
            .action = (uint8_t)w.contracts[0].action,
            .station_index = w.contracts[0].station_index,
            .commodity = (uint8_t)w.contracts[0].commodity,
            .quantity_needed = w.contracts[0].quantity_needed,
            .base_price = w.contracts[0].base_price,
            .age_at_copy = w.contracts[0].age,
        },
        &demand));
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&demand, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    market_memory_t supply = {0};
    ASSERT(market_memory_from_station_supply(&w.stations[1],
                                             1,
                                             COMMODITY_FERRITE_INGOT,
                                             12,
                                             &supply));
    ASSERT(knowledge_item_from_market_memory(&supply, &item));
    item.hops = 2;
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->pickup_station, 1);
    ASSERT_EQ_INT(npc->dest_station, 2);
    ASSERT_EQ_INT(npc->pickup_commodity, COMMODITY_FERRITE_INGOT);
    ASSERT_EQ_INT(ship_finished_count(npc->ship,
                                      COMMODITY_FERRITE_INGOT), 0);
    bool found_remote_pickup_diag = false;
    for (int i = 0; i < npc->job_diag_count && i < 4; i++) {
        if (npc->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_HAUL &&
            npc->job_diag_selected[i] >= 200 &&
            npc->job_diag_source[i] == 1 &&
            npc->job_diag_dest[i] == 2) {
            found_remote_pickup_diag = true;
            ASSERT(npc->job_diag_factor_value[i] > 0);
            ASSERT(npc->job_diag_factor_demand[i] > 0);
            ASSERT(npc->job_diag_factor_supply[i] > 0);
            ASSERT(npc->job_diag_factor_route[i] > 0);
            ASSERT(npc->job_diag_factor_freshness[i] > 0);
            ASSERT(npc->job_diag_factor_capability[i] > 0);
            ASSERT_EQ_INT(npc->job_diag_reason[i],
                          INSPECT_JOB_REASON_REMOTE_SUPPLY);
            ASSERT_EQ_INT(npc->job_diag_memory_kind[i],
                          MARKET_MEMORY_SUPPLY);
            ASSERT_EQ_INT(npc->job_diag_memory_hops[i], 2);
            ASSERT_EQ_INT(npc->job_diag_memory_station[i], 1);
        }
    }
    ASSERT(found_remote_pickup_diag);

    ship_t *ship = world_npc_ship_for(&w, slot);
    ASSERT(ship != NULL);
    npc->ship->pos = station_approach_target(&w.stations[1], npc->ship->pos);
    ship->pos = npc->ship->pos;
    npc->ship->vel = v2(0.0f, 0.0f);
    ship->vel = npc->ship->vel;
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(npc->state, NPC_STATE_UNLOADING);
    npc->state_timer = 0.0f;
    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->pickup_station, -1);
    ASSERT(ship_finished_count(npc->ship, COMMODITY_FERRITE_INGOT) > 0);
    ASSERT_EQ_INT(station_finished_count(&w.stations[1], COMMODITY_FERRITE_INGOT),
                  (int)HAULER_RESERVE);
}

TEST(test_remote_supply_route_starts_from_current_ship_position) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    w.stations[0].pos = v2(0.0f, 0.0f);
    w.stations[1].pos = v2(10000.0f, 0.0f);
    w.stations[2].pos = v2(0.0f, 100.0f);
    w.stations[3].pos = v2(0.0f, 1000.0f);

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT, 0));
    ASSERT(test_set_station_finished_units(&w.stations[1],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 3));
    ASSERT(test_set_station_finished_units(&w.stations[2],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 3));
    ASSERT(test_set_station_finished_units(&w.stations[3],
                                           COMMODITY_FERRITE_INGOT, 0));

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 3,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 400.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    ship_t *ship = world_npc_ship_for(&w, slot);
    ASSERT(ship != NULL);
    npc->state = NPC_STATE_IDLE;
    npc->state_timer = 0.0f;
    npc->ship->pos = w.stations[1].pos;
    npc->ship->vel = v2(0.0f, 0.0f);
    ship->pos = npc->ship->pos;
    ship->vel = npc->ship->vel;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    knowledge_item_t item;
    market_memory_t demand = {0};
    ASSERT(market_memory_from_contract_summary(
        &(contract_summary_t){
            .active = true,
            .action = (uint8_t)w.contracts[0].action,
            .station_index = w.contracts[0].station_index,
            .commodity = (uint8_t)w.contracts[0].commodity,
            .quantity_needed = w.contracts[0].quantity_needed,
            .base_price = w.contracts[0].base_price,
            .age_at_copy = w.contracts[0].age,
        },
        &demand));
    ASSERT(knowledge_item_from_market_memory(&demand, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    market_memory_t supply = {0};
    ASSERT(market_memory_from_station_supply(&w.stations[1],
                                             1,
                                             COMMODITY_FERRITE_INGOT,
                                             12,
                                             &supply));
    ASSERT(knowledge_item_from_market_memory(&supply, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);
    ASSERT(market_memory_from_station_supply(&w.stations[2],
                                             2,
                                             COMMODITY_FERRITE_INGOT,
                                             12,
                                             &supply));
    ASSERT(knowledge_item_from_market_memory(&supply, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->pickup_station, 1);
    ASSERT_EQ_INT(npc->dest_station, 3);
}

TEST(test_failed_remote_pickup_emits_station_risk_memory) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT, 0));
    ASSERT(test_set_station_finished_units(&w.stations[1],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 2));
    ASSERT(test_set_station_finished_units(&w.stations[2],
                                           COMMODITY_FERRITE_INGOT, 0));
    w.stations[1].pos = v2(1000.0f, 0.0f);
    w.stations[2].pos = v2(1000.0f, 0.0f);

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 2,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 400.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    market_memory_t demand = {0};
    ASSERT(market_memory_from_contract_summary(
        &(contract_summary_t){
            .active = true,
            .action = (uint8_t)w.contracts[0].action,
            .station_index = w.contracts[0].station_index,
            .commodity = (uint8_t)w.contracts[0].commodity,
            .quantity_needed = w.contracts[0].quantity_needed,
            .base_price = w.contracts[0].base_price,
            .age_at_copy = w.contracts[0].age,
        },
        &demand));
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&demand, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    market_memory_t supply = {0};
    ASSERT(market_memory_from_station_supply(&w.stations[1],
                                             1,
                                             COMMODITY_FERRITE_INGOT,
                                             12,
                                             &supply));
    ASSERT(knowledge_item_from_market_memory(&supply, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->pickup_station, 1);
    ASSERT_EQ_INT(npc->dest_station, 2);

    ASSERT(test_set_station_finished_units(&w.stations[1],
                                           COMMODITY_FERRITE_INGOT, 0));

    ship_t *ship = world_npc_ship_for(&w, slot);
    ASSERT(ship != NULL);
    npc->ship->pos = station_approach_target(&w.stations[1], npc->ship->pos);
    ship->pos = npc->ship->pos;
    npc->ship->vel = v2(0.0f, 0.0f);
    ship->vel = npc->ship->vel;
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(npc->state, NPC_STATE_UNLOADING);
    npc->state_timer = 0.0f;
    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(npc->state, NPC_STATE_RETURN_TO_STATION);
    ASSERT(test_view_has_market_memory(&npc->ship->knowledge,
                                       (uint8_t)MARKET_MEMORY_STATION_RISK,
                                       1, 0xff,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       NULL));
    ASSERT(test_view_has_market_memory(&w.stations[1].knowledge,
                                       (uint8_t)MARKET_MEMORY_STATION_RISK,
                                       1, 0xff,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       NULL));
}

TEST(test_hauler_assignment_avoids_station_risk_memory) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT, 0));
    ASSERT(test_set_station_finished_units(&w.stations[1],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 3));
    ASSERT(test_set_station_finished_units(&w.stations[2],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 3));

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 3,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 400.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    knowledge_item_t item;
    market_memory_t demand = {0};
    ASSERT(market_memory_from_contract_summary(
        &(contract_summary_t){
            .active = true,
            .action = (uint8_t)w.contracts[0].action,
            .station_index = w.contracts[0].station_index,
            .commodity = (uint8_t)w.contracts[0].commodity,
            .quantity_needed = w.contracts[0].quantity_needed,
            .base_price = w.contracts[0].base_price,
            .age_at_copy = w.contracts[0].age,
        },
        &demand));
    ASSERT(knowledge_item_from_market_memory(&demand, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    market_memory_t supply = {0};
    ASSERT(market_memory_from_station_supply(&w.stations[1],
                                             1,
                                             COMMODITY_FERRITE_INGOT,
                                             12,
                                             &supply));
    ASSERT(knowledge_item_from_market_memory(&supply, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);
    ASSERT(market_memory_from_station_supply(&w.stations[2],
                                             2,
                                             COMMODITY_FERRITE_INGOT,
                                             12,
                                             &supply));
    ASSERT(knowledge_item_from_market_memory(&supply, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    market_memory_t risk = {0};
    ASSERT(market_memory_from_station_risk(1,
                                           (uint8_t)CONTRACT_TRACTOR,
                                           COMMODITY_FERRITE_INGOT,
                                           6,
                                           50.0f,
                                           20,
                                           &risk));
    ASSERT(knowledge_item_from_market_memory(&risk, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->pickup_station, 2);
    ASSERT_EQ_INT(npc->dest_station, 3);
}

TEST(test_hauler_assignment_avoids_destination_station_risk_memory) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_FERRITE_INGOT,
                                           (int)HAULER_RESERVE + 6));
    ASSERT(test_set_station_finished_units(&w.stations[1],
                                           COMMODITY_FERRITE_INGOT, 0));
    ASSERT(test_set_station_finished_units(&w.stations[2],
                                           COMMODITY_FERRITE_INGOT, 0));
    ASSERT(test_anchor_all_station_legacy_cargo(&w));
    w.stations[1].pos = v2(1000.0f, 0.0f);
    w.stations[2].pos = v2(1000.0f, 0.0f);

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 400.0f,
        .target_index = -1,
        .claimed_by = -1,
    };
    w.contracts[1] = w.contracts[0];
    w.contracts[1].station_index = 2;

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    knowledge_item_t item;
    for (int i = 0; i < 2; i++) {
        market_memory_t demand = {0};
        ASSERT(market_memory_from_contract_summary(
            &(contract_summary_t){
                .active = true,
                .action = (uint8_t)w.contracts[i].action,
                .station_index = w.contracts[i].station_index,
                .commodity = (uint8_t)w.contracts[i].commodity,
                .quantity_needed = w.contracts[i].quantity_needed,
                .base_price = w.contracts[i].base_price,
                .age_at_copy = w.contracts[i].age,
            },
            &demand));
        ASSERT(knowledge_item_from_market_memory(&demand, &item));
        knowledge_view_insert(&npc->ship->knowledge, &item);
    }

    market_memory_t supply = {0};
    ASSERT(market_memory_from_station_supply(&w.stations[0],
                                             0,
                                             COMMODITY_FERRITE_INGOT,
                                             12,
                                             &supply));
    ASSERT(knowledge_item_from_market_memory(&supply, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    market_memory_t risk = {0};
    ASSERT(market_memory_from_station_risk(1,
                                           (uint8_t)CONTRACT_TRACTOR,
                                           COMMODITY_FERRITE_INGOT,
                                           6,
                                           50.0f,
                                           20,
                                           &risk));
    ASSERT(knowledge_item_from_market_memory(&risk, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(npc->pickup_station, -1);
    ASSERT_EQ_INT(npc->dest_station, 2);
}

TEST(test_neural_worker_dock_encodes_market_memory_into_hnn) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    int slot = spawn_npc(&w, 0, NPC_ROLE_MINER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    ASSERT_EQ_INT(npc->brain_mode, SERVER_BRAIN_MODE_NEURAL_FLIGHT);
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    memset(&npc->hnn_market_mem, 0, sizeof(npc->hnn_market_mem));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    market_memory_t memory = {0};
    ASSERT(market_memory_from_contract_summary(
        &(contract_summary_t){
            .active = true,
            .action = (uint8_t)CONTRACT_TRACTOR,
            .station_index = 2,
            .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
            .quantity_needed = 3.0f,
            .base_price = 90.0f,
            .age_at_copy = 12.0f,
        },
        &memory));
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&memory, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    gossip_hnn_exchange(&w, 0, npc);

    ASSERT(npc->hnn_market_mem.experience_count > 0);
    ASSERT(w.stations[0].hnn_market_memory.experience_count > 0);
    ASSERT(gossip_hnn_market_resonance(&npc->hnn_market_mem,
                                       &memory,
                                       GOSSIP_HNN_JOB_HAUL) > 0.05f);
}

TEST(test_neural_worker_transports_market_hnn_between_stations) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
        memset(&w.stations[s].hnn_market_memory, 0,
               sizeof(w.stations[s].hnn_market_memory));
        w.stations[s].hnn_market_version = 0;
    }

    int courier_slot = spawn_npc(&w, 0, NPC_ROLE_MINER);
    int listener_slot = spawn_npc(&w, 1, NPC_ROLE_MINER);
    ASSERT(courier_slot >= 0);
    ASSERT(listener_slot >= 0);
    npc_ship_t *courier = &w.npc_ships[courier_slot];
    npc_ship_t *listener = &w.npc_ships[listener_slot];
    memset(&courier->ship->knowledge, 0, sizeof(courier->ship->knowledge));
    memset(&courier->hnn_market_mem, 0, sizeof(courier->hnn_market_mem));
    memset(&listener->ship->knowledge, 0, sizeof(listener->ship->knowledge));
    memset(&listener->hnn_market_mem, 0, sizeof(listener->hnn_market_mem));
    knowledge_view_configure(&courier->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    knowledge_view_configure(&listener->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    courier->hnn_market_station = 0xffu;
    listener->hnn_market_station = 0xffu;

    market_memory_t memory = {0};
    ASSERT(market_memory_from_contract_summary(
        &(contract_summary_t){
            .active = true,
            .action = (uint8_t)CONTRACT_FRACTURE,
            .station_index = 2,
            .commodity = (uint8_t)COMMODITY_FERRITE_ORE,
            .quantity_needed = 1.0f,
            .base_price = 180.0f,
            .age_at_copy = 10.0f,
        },
        &memory));
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&memory, &item));
    knowledge_view_insert(&courier->ship->knowledge, &item);

    gossip_hnn_exchange(&w, 0, courier);
    ASSERT(courier->hnn_market_mem.experience_count > 0);
    ASSERT(w.stations[0].hnn_market_memory.experience_count > 0);
    ASSERT_EQ_INT(w.stations[1].hnn_market_memory.experience_count, 0);

    gossip_hnn_exchange(&w, 1, courier);
    ASSERT(w.stations[1].hnn_market_memory.experience_count > 0);
    ASSERT(gossip_hnn_market_resonance(&w.stations[1].hnn_market_memory,
                                       &memory,
                                       GOSSIP_HNN_JOB_SCOUT) > 0.05f);

    gossip_hnn_exchange(&w, 1, listener);
    ASSERT(listener->hnn_market_mem.experience_count > 0);
    ASSERT(gossip_hnn_market_resonance(&listener->hnn_market_mem,
                                       &memory,
                                       GOSSIP_HNN_JOB_SCOUT) > 0.05f);
}

TEST(test_neural_worker_physically_transports_contract_memory_between_stations) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 2,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 3.0f,
        .base_price = 90.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    gossip_bootstrap_world_stations(&w);
    ASSERT_EQ_INT(knowledge_view_contract_count(&w.stations[2].knowledge), 1);
    ASSERT_EQ_INT(knowledge_view_contract_count(&w.stations[0].knowledge), 0);
    ASSERT(!test_view_has_market_memory(&w.stations[0].knowledge,
                                        (uint8_t)MARKET_MEMORY_DEMAND,
                                        2, 0xff,
                                        (uint8_t)COMMODITY_FERRITE_INGOT,
                                        NULL));

    int slot = test_claim_fresh_npc_hull(&w, 2, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *courier = &w.npc_ships[slot];
    courier->state = NPC_STATE_DOCKED;
    courier->state_timer = 0.0f;
    memset(&courier->ship->knowledge, 0, sizeof(courier->ship->knowledge));
    knowledge_view_configure(&courier->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    gossip_dock_handshake(&w, 2, &courier->ship->knowledge);
    ASSERT_EQ_INT(knowledge_view_contract_count(&courier->ship->knowledge), 1);
    ASSERT(test_view_has_market_memory(&courier->ship->knowledge,
                                       (uint8_t)MARKET_MEMORY_DEMAND,
                                       2, 0xff,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       NULL));

    courier->dest_station = 0;
    courier->pickup_station = -1;
    courier->pickup_commodity = COMMODITY_COUNT;
    courier->pickup_action = (uint8_t)CONTRACT_TRACTOR;
    courier->state = NPC_STATE_UNLOADING;
    courier->state_timer = 0.0f;
    courier->ship->pos = station_approach_target(&w.stations[0],
                                                courier->ship->pos);
    courier->ship->vel = v2(0.0f, 0.0f);

    step_npc_ships(&w, SIM_DT);

    ASSERT(test_view_has_market_memory(&w.stations[0].knowledge,
                                       (uint8_t)MARKET_MEMORY_DEMAND,
                                       2, 0xff,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       NULL));
    contract_summary_t station0_contracts[STATION_KNOWN_ITEM_CAP];
    ASSERT_EQ_INT(test_known_contracts(&w.stations[0].knowledge,
                                       station0_contracts,
                                       STATION_KNOWN_ITEM_CAP), 1);
    ASSERT_EQ_INT(station0_contracts[0].station_index, 2);
}

TEST(test_idle_neural_worker_runs_gossip_courier_trip) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_SCAFFOLDS; i++) w.scaffolds[i].active = false;

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FRAME,
        .quantity_needed = 2.0f,
        .base_price = 110.0f,
        .target_index = -1,
        .claimed_by = -1,
    };
    gossip_bootstrap_world_stations(&w);
    ASSERT_EQ_INT(knowledge_view_contract_count(&w.stations[1].knowledge), 1);
    ASSERT_EQ_INT(knowledge_view_contract_count(&w.stations[2].knowledge), 0);

    int slot = test_claim_fresh_npc_hull(&w, 1, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *courier = &w.npc_ships[slot];
    courier->state = NPC_STATE_DOCKED;
    courier->state_timer = 0.0f;
    memset(&courier->ship->knowledge, 0, sizeof(courier->ship->knowledge));
    knowledge_view_configure(&courier->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(courier->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(courier->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(courier->dest_station, 2);
    ASSERT_EQ_INT(courier->pickup_station, -1);
    ASSERT_EQ_INT(courier->pickup_commodity, COMMODITY_COUNT);
    ASSERT(test_view_has_market_memory(&courier->ship->knowledge,
                                       (uint8_t)MARKET_MEMORY_DEMAND,
                                       1, 0xff,
                                       (uint8_t)COMMODITY_FRAME,
                                       NULL));
    bool selected_courier = false;
    for (int i = 0; i < courier->job_diag_count && i < 4; i++) {
        if (courier->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_HAUL &&
            courier->job_diag_selected[i] >= 200 &&
            courier->job_diag_dest[i] == 2) {
            selected_courier = true;
            ASSERT_EQ_INT(courier->job_diag_reason[i],
                          INSPECT_JOB_REASON_GOSSIP_COURIER);
            ASSERT_EQ_INT(courier->job_diag_commodity[i], COMMODITY_COUNT);
        }
    }
    ASSERT(selected_courier);

    courier->state = NPC_STATE_UNLOADING;
    courier->state_timer = 0.0f;
    courier->ship->pos = station_approach_target(&w.stations[2],
                                                courier->ship->pos);
    courier->ship->vel = v2(0.0f, 0.0f);
    step_npc_ships(&w, SIM_DT);

    ASSERT(test_view_has_market_memory(&w.stations[2].knowledge,
                                       (uint8_t)MARKET_MEMORY_DEMAND,
                                       1, 0xff,
                                       (uint8_t)COMMODITY_FRAME,
                                       NULL));
    bool station2_heard_station1_contract = false;
    contract_summary_t station2_contracts[STATION_KNOWN_ITEM_CAP];
    uint8_t station2_count = test_known_contracts(
        &w.stations[2].knowledge, station2_contracts,
        STATION_KNOWN_ITEM_CAP);
    for (uint8_t i = 0; i < station2_count; i++) {
        if (station2_contracts[i].station_index == 1 &&
            station2_contracts[i].commodity == COMMODITY_FRAME) {
            station2_heard_station1_contract = true;
            break;
        }
    }
    ASSERT(station2_heard_station1_contract);
}

TEST(test_idle_neural_worker_runs_baseline_gossip_without_contracts) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int c = 0; c < COMMODITY_COUNT; c++)
        w.stations[0]._inventory_cache[c] = MAX_PRODUCT_STOCK;
    for (int c = 0; c < COMMODITY_RAW_ORE_COUNT; c++)
        w.stations[0]._inventory_cache[c] = REFINERY_HOPPER_CAPACITY;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_SCAFFOLDS; i++) w.scaffolds[i].active = false;

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *courier = &w.npc_ships[slot];
    courier->state = NPC_STATE_DOCKED;
    courier->state_timer = 0.0f;
    memset(&courier->ship->knowledge, 0, sizeof(courier->ship->knowledge));
    knowledge_view_configure(&courier->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(courier->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(courier->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(courier->dest_station, 1);
    ASSERT_EQ_INT(courier->pickup_station, -1);
    ASSERT_EQ_INT(courier->pickup_commodity, COMMODITY_COUNT);

    bool selected_courier = false;
    for (int i = 0; i < courier->job_diag_count && i < 4; i++) {
        if (courier->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_HAUL &&
            courier->job_diag_selected[i] >= 200 &&
            courier->job_diag_reason[i] == INSPECT_JOB_REASON_GOSSIP_COURIER) {
            selected_courier = true;
            ASSERT_EQ_INT(courier->job_diag_commodity[i], COMMODITY_COUNT);
            break;
        }
    }
    ASSERT(selected_courier);
}

TEST(test_neural_worker_runs_gossip_when_ore_target_unavailable) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(&w.stations[s].knowledge, 0, sizeof(w.stations[s].knowledge));
    }
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    for (int i = 0; i < MAX_SCAFFOLDS; i++) w.scaffolds[i].active = false;

    w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE] = 0.0f;
    ASSERT(test_set_station_finished_units(
        &w.stations[0], COMMODITY_FERRITE_INGOT, 0));
    ASSERT(test_set_station_finished_units(
        &w.stations[0], COMMODITY_FRAME, 0));

    int slot = test_claim_fresh_npc_hull(&w, 0, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *courier = &w.npc_ships[slot];
    courier->state = NPC_STATE_DOCKED;
    courier->state_timer = 0.0f;
    memset(&courier->ship->knowledge, 0, sizeof(courier->ship->knowledge));
    knowledge_view_configure(&courier->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(courier->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(courier->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(courier->dest_station, 1);
    bool selected_courier = false;
    for (int i = 0; i < courier->job_diag_count && i < 4; i++) {
        if (courier->job_diag_kind[i] == (uint8_t)INSPECT_DIAG_JOB_HAUL &&
            courier->job_diag_selected[i] >= 200 &&
            courier->job_diag_reason[i] == INSPECT_JOB_REASON_GOSSIP_COURIER) {
            selected_courier = true;
            break;
        }
    }
    ASSERT(selected_courier);
}

TEST(test_neural_worker_market_hnn_pool_decays_under_new_attention) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(&w.stations[0].knowledge, 0, sizeof(w.stations[0].knowledge));
    memset(&w.stations[0].hnn_market_memory, 0,
           sizeof(w.stations[0].hnn_market_memory));
    w.stations[0].hnn_market_version = 0;

    int slot = spawn_npc(&w, 0, NPC_ROLE_MINER);
    ASSERT(slot >= 0);
    npc_ship_t *courier = &w.npc_ships[slot];
    memset(&courier->ship->knowledge, 0, sizeof(courier->ship->knowledge));
    memset(&courier->hnn_market_mem, 0, sizeof(courier->hnn_market_mem));
    knowledge_view_configure(&courier->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    courier->hnn_market_station = 0xffu;
    courier->hnn_market_version = 0;

    market_memory_t haul_memory = {0};
    ASSERT(market_memory_from_contract_summary(
        &(contract_summary_t){
            .active = true,
            .action = (uint8_t)CONTRACT_TRACTOR,
            .station_index = 2,
            .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
            .quantity_needed = 3.0f,
            .base_price = 90.0f,
            .age_at_copy = 12.0f,
        },
        &haul_memory));
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&haul_memory, &item));
    knowledge_view_insert(&courier->ship->knowledge, &item);
    gossip_hnn_exchange(&w, 0, courier);

    float haul_before = gossip_hnn_market_resonance(
        &w.stations[0].hnn_market_memory, &haul_memory, GOSSIP_HNN_JOB_HAUL);
    ASSERT(haul_before > 0.05f);

    market_memory_t proof_memory = {0};
    ASSERT(market_memory_from_contract_summary(
        &(contract_summary_t){
            .active = true,
            .action = (uint8_t)CONTRACT_DELIVERY,
            .station_index = 3,
            .commodity = (uint8_t)COMMODITY_LASER_MODULE,
            .quantity_needed = 1.0f,
            .base_price = 180.0f,
            .age_at_copy = 2.0f,
        },
        &proof_memory));

    for (int i = 0; i < 10; i++) {
        memset(&courier->ship->knowledge, 0, sizeof(courier->ship->knowledge));
        knowledge_view_configure(&courier->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
        hnn_memory_init(&courier->hnn_market_mem);
        courier->hnn_market_station = 0xffu;
        courier->hnn_market_version = 0;
        ASSERT(knowledge_item_from_market_memory(&proof_memory, &item));
        knowledge_view_insert(&courier->ship->knowledge, &item);
        gossip_hnn_exchange(&w, 0, courier);
    }

    ASSERT(w.stations[0].hnn_market_memory.experience_count <= 16);
    float haul_after = gossip_hnn_market_resonance(
        &w.stations[0].hnn_market_memory, &haul_memory, GOSSIP_HNN_JOB_HAUL);
    float proof_after = gossip_hnn_market_resonance(
        &w.stations[0].hnn_market_memory,
        &proof_memory,
        GOSSIP_HNN_JOB_DELIVER_PROOF);
    ASSERT(proof_after > 0.05f);
    ASSERT(haul_after < haul_before);
    ASSERT(proof_after > haul_after);
}

TEST(test_neural_worker_market_hnn_pool_decays_when_idle) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    memset(&w.stations[0].knowledge, 0, sizeof(w.stations[0].knowledge));
    memset(&w.stations[0].hnn_market_memory, 0,
           sizeof(w.stations[0].hnn_market_memory));
    w.stations[0].hnn_market_version = 0;
    w.stations[0].hnn_market_decay_tick = 0;

    int slot = spawn_npc(&w, 0, NPC_ROLE_MINER);
    ASSERT(slot >= 0);
    npc_ship_t *courier = &w.npc_ships[slot];
    memset(&courier->ship->knowledge, 0, sizeof(courier->ship->knowledge));
    memset(&courier->hnn_market_mem, 0, sizeof(courier->hnn_market_mem));
    knowledge_view_configure(&courier->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    courier->hnn_market_station = 0xffu;
    courier->hnn_market_version = 0;
    courier->hnn_market_decay_tick = 0;

    market_memory_t memory = {0};
    ASSERT(market_memory_from_contract_summary(
        &(contract_summary_t){
            .active = true,
            .action = (uint8_t)CONTRACT_TRACTOR,
            .station_index = 2,
            .commodity = (uint8_t)COMMODITY_FERRITE_INGOT,
            .quantity_needed = 3.0f,
            .base_price = 90.0f,
            .age_at_copy = 12.0f,
        },
        &memory));
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&memory, &item));
    knowledge_view_insert(&courier->ship->knowledge, &item);
    gossip_hnn_exchange(&w, 0, courier);

    ASSERT(w.stations[0].hnn_market_memory.experience_count > 0);
    ASSERT(gossip_hnn_market_resonance(&w.stations[0].hnn_market_memory,
                                       &memory,
                                       GOSSIP_HNN_JOB_HAUL) > 0.05f);

    memset(&w.stations[0].knowledge, 0, sizeof(w.stations[0].knowledge));
    knowledge_view_configure(&w.stations[0].knowledge, STATION_KNOWN_ITEM_CAP);
    memset(&courier->ship->knowledge, 0, sizeof(courier->ship->knowledge));
    knowledge_view_configure(&courier->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    hnn_memory_init(&courier->hnn_market_mem);
    courier->hnn_market_station = 0xffu;
    courier->hnn_market_version = 0;
    courier->hnn_market_decay_tick = 0;

    w.tick += 120u * 60u;
    gossip_hnn_exchange(&w, 0, courier);

    ASSERT_EQ_INT(w.stations[0].hnn_market_memory.experience_count, 0);
    ASSERT(gossip_hnn_market_resonance(&w.stations[0].hnn_market_memory,
                                       &memory,
                                       GOSSIP_HNN_JOB_HAUL) == 0.0f);
}

TEST(test_neural_npc_assignment_preserves_hauler_hull_for_ore_work) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    ASSERT(test_set_station_finished_units(&w.stations[2], COMMODITY_FRAME, 0));
    ASSERT(test_set_station_finished_units(&w.stations[2], COMMODITY_LASER_MODULE, 0));
    ASSERT(test_set_station_finished_units(&w.stations[2], COMMODITY_TRACTOR_MODULE, 0));

    int slot = test_claim_fresh_npc_hull(&w, 2, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    ship_asset_t *asset = world_ship_asset_by_id(&w, npc->ship_asset_id);
    ASSERT(asset != NULL);
    ASSERT_EQ_INT(asset->hull_class, HULL_CLASS_HAULER);
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    test_clear_knowledge(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    memset(npc->ship->cargo, 0, sizeof(npc->ship->cargo));
    ASSERT_EQ_INT(npc->brain_mode, SERVER_BRAIN_MODE_NEURAL_FLIGHT);

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->ship->hull_class, HULL_CLASS_HAULER);
    ASSERT_EQ_INT(asset->hull_class, HULL_CLASS_HAULER);
    ASSERT_EQ_INT(asset->ship->hull_class, HULL_CLASS_HAULER);
}

TEST(test_hauler_damage_emits_route_danger_memory) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    int slot = spawn_npc(&w, 0, NPC_ROLE_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->role = NPC_ROLE_HAULER;
    npc->state = NPC_STATE_TRAVEL_TO_DEST;
    npc->home_station = 0;
    npc->dest_station = 1;
    ASSERT(test_set_ship_finished_units(npc->ship,
                                        COMMODITY_FERRITE_INGOT, 1,
                                        MINING_GRADE_COMMON));
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    ship_t *ship = world_npc_ship_for(&w, slot);
    ASSERT(ship != NULL);
    ship->hull = 100.0f;
    apply_npc_ship_damage_attributed(&w, slot, 12.0f, NULL,
                                     DEATH_CAUSE_ASTEROID);

    market_memory_t danger = {0};
    ASSERT(test_view_has_market_memory(&npc->ship->knowledge,
                                       (uint8_t)MARKET_MEMORY_ROUTE_DANGER,
                                       1, 0,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       &danger));
    ASSERT_EQ_INT(danger.action, CONTRACT_TRACTOR);
    ASSERT(danger.salience >= 120);
    ASSERT_EQ_INT(danger.quantity_hint, 12);
    market_memory_t risk = {0};
    ASSERT(test_view_has_market_memory(&npc->ship->knowledge,
                                       (uint8_t)MARKET_MEMORY_ROUTE_RISK,
                                       1, 0,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       &risk));
    ASSERT_EQ_INT(risk.action, CONTRACT_TRACTOR);
    ASSERT_EQ_INT(risk.quantity_hint, 1);
}

TEST(test_route_reputation_reduces_hauler_damage) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    int slot = spawn_npc(&w, 0, NPC_ROLE_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    npc->role = NPC_ROLE_HAULER;
    npc->state = NPC_STATE_TRAVEL_TO_DEST;
    npc->home_station = 0;
    npc->dest_station = 1;
    ASSERT(test_set_ship_finished_units(npc->ship,
                                        COMMODITY_FERRITE_INGOT, 1,
                                        MINING_GRADE_COMMON));
    memset(&npc->ship->knowledge, 0, sizeof(npc->ship->knowledge));
    knowledge_view_configure(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);

    market_memory_t patrol = {0};
    ASSERT(market_memory_from_route_reputation(0, 1,
                                               COMMODITY_FERRITE_INGOT,
                                               8,
                                               180.0f,
                                               42,
                                               false,
                                               &patrol));
    knowledge_item_t item;
    ASSERT(knowledge_item_from_market_memory(&patrol, &item));
    knowledge_view_insert(&npc->ship->knowledge, &item);

    ship_t *ship = world_npc_ship_for(&w, slot);
    ASSERT(ship != NULL);
    ship->hull = 100.0f;
    apply_npc_ship_damage_attributed(&w, slot, 20.0f, NULL,
                                     DEATH_CAUSE_ASTEROID);

    ASSERT(ship->hull > 80.0f);
    ASSERT(ship->hull < 100.0f);

    market_memory_t danger = {0};
    ASSERT(test_view_has_market_memory(&npc->ship->knowledge,
                                       (uint8_t)MARKET_MEMORY_ROUTE_DANGER,
                                       1, 0,
                                       (uint8_t)COMMODITY_FERRITE_INGOT,
                                       &danger));
    ASSERT(danger.quantity_hint < 20);
    ASSERT(danger.quantity_hint >= 12);
}

TEST(test_legacy_hauler_brain_mode_upgrades_before_assignment) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    ASSERT(test_set_station_finished_units(&w.stations[2], COMMODITY_FRAME, 0));
    ASSERT(test_set_station_finished_units(&w.stations[2], COMMODITY_LASER_MODULE, 0));
    ASSERT(test_set_station_finished_units(&w.stations[2], COMMODITY_TRACTOR_MODULE, 0));

    int slot = test_claim_fresh_npc_hull(&w, 2, NPC_ROLE_HAULER,
                                         HULL_CLASS_HAULER);
    ASSERT(slot >= 0);
    npc_ship_t *npc = &w.npc_ships[slot];
    ship_asset_t *asset = world_ship_asset_by_id(&w, npc->ship_asset_id);
    ASSERT(asset != NULL);
    ASSERT_EQ_INT(asset->hull_class, HULL_CLASS_HAULER);
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0.0f;
    npc->brain_mode = SERVER_BRAIN_MODE_NONE;
    test_clear_knowledge(&npc->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    memset(npc->ship->cargo, 0, sizeof(npc->ship->cargo));

    step_npc_ships(&w, SIM_DT);

    ASSERT_EQ_INT(npc->brain_mode, SERVER_BRAIN_MODE_NEURAL_FLIGHT);
    ASSERT_EQ_INT(npc->role, NPC_ROLE_HAULER);
    ASSERT_EQ_INT(npc->ship->hull_class, HULL_CLASS_HAULER);
    ASSERT_EQ_INT(asset->hull_class, HULL_CLASS_HAULER);
    ASSERT_EQ_INT(asset->ship->hull_class, HULL_CLASS_HAULER);
}

TEST(test_neural_bot_contract_logistics_buys_and_delivers_ingot) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    station_t *prospect = &w.stations[0];
    station_t *kepler = &w.stations[1];
    ASSERT(test_set_station_finished_units(prospect, COMMODITY_FERRITE_INGOT, 4));
    ASSERT(test_set_station_finished_units(prospect, COMMODITY_FRAME, 1));
    ASSERT(test_set_station_finished_units(kepler, COMMODITY_FERRITE_INGOT, 0));
    int prospect_market_pod = test_spawn_station_market_exact_pod(
        &w, 0, COMMODITY_FERRITE_INGOT, 1);
    ASSERT(prospect_market_pod >= 0);

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 25.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    server_player_t *sp = &w.players[0];
    sp->connected = true;
    sp->id = 0;
    sp->session_ready = true;
    uint8_t token[8] = {0xB0, 0x7A, 0xC0, 0x01, 0x02, 0x03, 0x04, 0x05};
    memcpy(sp->session_token, token, sizeof(token));
    ASSERT(server_finalize_generated_bot_identity(
        &w, 0, 0));
    player_init_ship(sp, &w);
    ledger_earn_by_pubkey(
        prospect, sp->pubkey, 100.0f);

    sp->server_brain_mode = SERVER_BRAIN_MODE_NEURAL_FLIGHT;
    sp->autopilot_mode = 1;
    sp->autopilot_state = AUTOPILOT_STEP_SELL;
    sp->autopilot_target = -1;
    sp->autopilot_timer = 1.0f;
    sp->autopilot_last_pos = sp->ship->pos;
    sp->autopilot_stuck_timer = 0.0f;
    sp->ship->hull = ship_max_hull(sp->ship);
    sp->docked = true;
    sp->current_station = 0;
    sp->nearby_station = 0;
    sp->in_dock_range = true;
    anchor_ship_in_station(sp, &w);

    uint64_t contract_decisions_before =
        signal_intelligence_contract_decision_count();
    uint64_t contract_teacher_before =
        signal_intelligence_contract_teacher_decision_count();

    world_sim_step(&w, SIM_DT);
    ASSERT(signal_intelligence_contract_decision_count() > contract_decisions_before);
    ASSERT(signal_intelligence_contract_teacher_decision_count() > contract_teacher_before);
    ASSERT_EQ_INT(sp->autopilot_state, AUTOPILOT_STEP_LOGISTICS_BUY);
    ASSERT_EQ_INT(sp->autopilot_station_target, 1);
    ASSERT_EQ_INT(sp->autopilot_cargo, COMMODITY_FERRITE_INGOT);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(ship_finished_count(sp->ship, COMMODITY_FERRITE_INGOT), 0);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], prospect_market_pod);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT), 1);
    ASSERT_EQ_INT(station_finished_count(prospect, COMMODITY_FERRITE_INGOT), 4);
    ASSERT_EQ_INT(station_finished_count(prospect, COMMODITY_FRAME), 1);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(sp->autopilot_state, AUTOPILOT_STEP_LOGISTICS_TRAVEL);
    ASSERT_EQ_INT(sp->autopilot_station_target, 1);

    sp->docked = true;
    sp->current_station = 1;
    sp->nearby_station = 1;
    sp->in_dock_range = true;
    sp->autopilot_state = AUTOPILOT_STEP_LOGISTICS_DELIVER;
    sp->autopilot_timer = 0.0f;
    anchor_ship_in_station(sp, &w);

    int delivered_pod = sp->ship->towed_pods[0];
    int kepler_hopper_idx =
        station_find_hopper_for(kepler, COMMODITY_FERRITE_INGOT);
    ASSERT(delivered_pod >= 0);
    ASSERT(kepler_hopper_idx >= 0);
    int kepler_before = station_finished_count(kepler, COMMODITY_FERRITE_INGOT);
    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(ship_finished_count(sp->ship, COMMODITY_FERRITE_INGOT), 0);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 0);
    ASSERT(w.cargo_pods[delivered_pod].active);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[delivered_pod]), -1);
    ASSERT(cargo_pod_is_tractored_by_module(&w.cargo_pods[delivered_pod],
                                            1, kepler_hopper_idx));
    ASSERT_EQ_INT(station_finished_count(kepler, COMMODITY_FERRITE_INGOT),
                  kepler_before);
    ASSERT_EQ_FLOAT(w.contracts[0].quantity_needed, 1.0f, 0.001f);

    bool sold_at_kepler = false;
    for (int i = 0; i < w.events.count; i++) {
        if (w.events.events[i].type == SIM_EVENT_SELL &&
            w.events.events[i].sell.station == 1 &&
            w.events.events[i].sell.by_contract) {
            sold_at_kepler = true;
            break;
        }
    }
    ASSERT(sold_at_kepler);
}

TEST(test_autopilot_toggle_with_towed_pod_plans_logistics_delivery) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 1.0f,
        .base_price = 70.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->id = 0;
    sp->session_ready = true;
    sp->docked = false;
    sp->current_station = 0;
    sp->nearby_station = -1;
    sp->in_dock_range = false;
    sp->ship->hull = ship_max_hull(sp->ship);
    sp->ship->pos = v2_add(w.stations[0].pos, v2(700.0f, 0.0f));
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->input.toggle_autopilot = true;

    int pod_idx = test_spawn_exact_pod(&w, v2_add(sp->ship->pos, v2(-55.0f, 0.0f)),
                                       COMMODITY_FERRITE_INGOT, 1);
    ASSERT(pod_idx >= 0);
    ASSERT(world_cargo_pod_set_player_tractor(&w, pod_idx, 0));

    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(sp->autopilot_mode, 1);
    ASSERT_EQ_INT(sp->autopilot_state, AUTOPILOT_STEP_LOGISTICS_TRAVEL);
    ASSERT_EQ_INT(sp->autopilot_station_target, 1);
    ASSERT_EQ_INT(sp->autopilot_cargo, COMMODITY_FERRITE_INGOT);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], pod_idx);
}

TEST(test_neural_bot_logistics_buys_on_station_credit) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    memset(w.cargo_pods, 0, sizeof(w.cargo_pods));

    station_t *prospect = &w.stations[0];
    ASSERT(test_set_station_finished_units(prospect, COMMODITY_FERRITE_INGOT, 4));
    ASSERT(test_set_station_finished_units(prospect, COMMODITY_FRAME, 1));
    int prospect_market_pod = test_spawn_station_market_exact_pod(
        &w, 0, COMMODITY_FERRITE_INGOT, 1);
    ASSERT(prospect_market_pod >= 0);

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 2.0f,
        .base_price = 25.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    server_player_t *sp = &w.players[0];
    sp->connected = true;
    sp->id = 0;
    sp->session_ready = true;
    uint8_t token[8] = {0xB0, 0x7A, 0xC0, 0x09, 0x02, 0x03, 0x04, 0x05};
    memcpy(sp->session_token, token, sizeof(token));
    ASSERT(server_finalize_generated_bot_identity(
        &w, 0, 0));
    player_init_ship(sp, &w);

    sp->server_brain_mode = SERVER_BRAIN_MODE_NEURAL_FLIGHT;
    sp->autopilot_mode = 1;
    sp->autopilot_state = AUTOPILOT_STEP_SELL;
    sp->autopilot_target = -1;
    sp->autopilot_timer = 1.0f;
    sp->autopilot_last_pos = sp->ship->pos;
    sp->autopilot_stuck_timer = 0.0f;
    sp->ship->hull = ship_max_hull(sp->ship);
    sp->docked = true;
    sp->current_station = 0;
    sp->nearby_station = 0;
    sp->in_dock_range = true;
    anchor_ship_in_station(sp, &w);

    ASSERT_EQ_FLOAT(ledger_balance_by_pubkey(
                        prospect, sp->pubkey),
                    0.0f, 0.001f);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(sp->autopilot_state, AUTOPILOT_STEP_LOGISTICS_BUY);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(ship_finished_count(sp->ship, COMMODITY_FERRITE_INGOT), 0);
    ASSERT_EQ_INT(sp->ship->towed_pod_count, 1);
    ASSERT_EQ_INT(sp->ship->towed_pods[0], prospect_market_pod);
    ASSERT_EQ_INT(test_count_exact_pod_units(&w, COMMODITY_FERRITE_INGOT), 1);
    ASSERT_EQ_INT(station_finished_count(prospect, COMMODITY_FERRITE_INGOT), 4);
    ASSERT_EQ_INT(station_finished_count(prospect, COMMODITY_FRAME), 1);
    ASSERT_EQ_FLOAT(ledger_balance_by_pubkey(
                        prospect, sp->pubkey),
                    0.0f, 0.001f);

    test_move_pod_past_station_charge_boundary(&w, 0, prospect_market_pod);
    world_sim_step(&w, SIM_DT);
    ASSERT(ledger_balance_by_pubkey(
               prospect, sp->pubkey) < 0.0f);
}

TEST(test_neural_autopilot_flight_records_decision_reason) {
    if (!signal_intelligence_flight_loaded()) {
        TEST_WARN("flight intelligence unavailable; skipping flight reason replay");
        return;
    }

    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        w.asteroids[i].active = false;
    for (int i = 0; i < MAX_NPC_SHIPS; i++)
        w.npc_ships[i].active = false;

    station_t *prospect = &w.stations[0];
    w.asteroids[0] = (asteroid_t){
        .active = true,
        .tier = ASTEROID_TIER_M,
        .commodity = COMMODITY_FERRITE_ORE,
        .pos = { prospect->pos.x + 3650.0f, prospect->pos.y + 250.0f },
        .radius = 40.0f,
        .hp = 30.0f,
        .max_hp = 30.0f,
        .ore = 30.0f,
        .max_ore = 30.0f,
    };
    spatial_grid_build(&w);

    server_player_t *sp = &w.players[0];
    sp->connected = true;
    sp->id = 0;
    sp->session_ready = true;
    player_init_ship(sp, &w);
    sp->server_brain_mode = SERVER_BRAIN_MODE_NEURAL_FLIGHT;
    sp->autopilot_mode = 1;
    sp->autopilot_state = AUTOPILOT_STEP_FLY_TO_TARGET;
    sp->autopilot_target = 0;
    sp->autopilot_station_target = -1;
    sp->autopilot_last_pos = sp->ship->pos;
    sp->ship->hull = ship_max_hull(sp->ship);
    sp->ship->pos = (vec2){ prospect->pos.x + 3000.0f, prospect->pos.y };
    sp->ship->vel = (vec2){0};
    sp->ship->angle = 0.0f;
    sp->docked = false;
    sp->current_station = -1;
    sp->nearby_station = -1;
    sp->in_dock_range = false;

    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(sp->autopilot_decision_valid, 1);
    ASSERT_EQ_INT(sp->autopilot_decision_candidate_count,
                  SIGNAL_BRAIN_FLIGHT_ACTION_COUNT);
    ASSERT(sp->autopilot_decision_action < SIGNAL_BRAIN_FLIGHT_ACTION_COUNT);
    ASSERT(sp->autopilot_decision_flags &
           SIGNAL_DECISION_REASON_ADVISORY_ONLY);
    ASSERT(sp->autopilot_decision_flags &
           SIGNAL_DECISION_REASON_HARD_APPROVED);
    ASSERT(sp->autopilot_decision_flags &
           SIGNAL_DECISION_REASON_HAS_SIGNAL_CONTEXT);
    ASSERT(sp->autopilot_decision_flags &
           (SIGNAL_DECISION_REASON_USED_NEURAL |
            SIGNAL_DECISION_REASON_HARD_OVERRIDE));
    ASSERT(sp->autopilot_decision_signal_quality > 0.70f);
    ASSERT(sp->autopilot_decision_route_risk >= 0.0f);
    ASSERT(sp->autopilot_decision_route_risk <= 1.0f);
}

TEST(test_autopilot_prioritizes_raw_ore_contract_mining_target) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        w.asteroids[i].active = false;

    station_t *helios = &w.stations[2];
    helios->_inventory_cache[COMMODITY_CUPRITE_ORE] = 0.0f;
    helios->_inventory_cache[COMMODITY_CRYSTAL_ORE] = 0.0f;
    ASSERT(test_set_station_finished_units(
        helios, COMMODITY_CUPRITE_INGOT, 0));
    ASSERT(test_set_station_finished_units(
        helios, COMMODITY_LASER_MODULE, 0));
    ASSERT(test_set_station_finished_units(
        helios, COMMODITY_CRYSTAL_INGOT, 0));
    ASSERT(test_set_station_finished_units(
        helios, COMMODITY_TRACTOR_MODULE, 0));

    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 2,
        .commodity = COMMODITY_CUPRITE_ORE,
        .quantity_needed = 0.0f,
        .base_price = 21.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    int crystal = 0;
    int cuprite = 1;
    w.asteroids[crystal] = (asteroid_t){
        .active = true,
        .tier = ASTEROID_TIER_M,
        .commodity = COMMODITY_CRYSTAL_ORE,
        .pos = { helios->pos.x + 350.0f, helios->pos.y + 850.0f },
        .radius = 30.0f,
        .hp = 30.0f,
        .ore = 30.0f,
        .max_ore = 30.0f,
    };
    w.asteroids[cuprite] = (asteroid_t){
        .active = true,
        .tier = ASTEROID_TIER_M,
        .commodity = COMMODITY_CUPRITE_ORE,
        .pos = { helios->pos.x + 1300.0f, helios->pos.y + 950.0f },
        .radius = 30.0f,
        .hp = 30.0f,
        .ore = 30.0f,
        .max_ore = 30.0f,
    };

    server_player_t *sp = &w.players[0];
    test_prepare_autopilot_player(&w, sp);
    sp->server_brain_mode = SERVER_BRAIN_MODE_NEURAL_FLIGHT;
    sp->autopilot_state = AUTOPILOT_STEP_FIND_TARGET;
    sp->current_station = 2;
    sp->nearby_station = 2;
    sp->docked = false;
    sp->in_dock_range = false;
    sp->ship->mining_level = 2;
    sp->ship->pos = (vec2){ helios->pos.x, helios->pos.y + 700.0f };
    sp->ship->vel = (vec2){0};

    step_autopilot(&w, sp, SIM_DT);

    ASSERT_EQ_INT(sp->autopilot_state, AUTOPILOT_STEP_FLY_TO_TARGET);
    ASSERT_EQ_INT(sp->autopilot_target, cuprite);
}

TEST(test_miner_routes_crystal_to_crystal_smelt_endpoint) {
    WORLD_DECL;
    world_reset(&w);

    int miner = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_MINER
            && w.npc_ships[i].home_station == 2) {
            miner = i;
            break;
        }
    }
    ASSERT(miner >= 0);

    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { frag = i; break; }
    }
    ASSERT(frag >= 0);
    asteroid_t *tow = &w.asteroids[frag];
    memset(tow, 0, sizeof(*tow));
    tow->active = true;
    tow->tier = ASTEROID_TIER_S;
    tow->commodity = COMMODITY_CRYSTAL_ORE;
    tow->radius = 12.0f;
    tow->ore = 1.0f;
    tow->max_ore = 1.0f;

    npc_ship_t *npc = &w.npc_ships[miner];
    npc->state = NPC_STATE_RETURN_TO_STATION;
    npc->target_asteroid = -1;
    ASSERT(world_asteroid_set_npc_tractor(&w, frag, miner));
    npc->ship->hull_class = HULL_CLASS_NPC_MINER;
    npc->ship->pos = v2_add(w.stations[2].pos, v2(100.0f, 0.0f));
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = 0.0f;
    tow->pos = v2_add(npc->ship->pos, v2(40.0f, 0.0f));
    ship_t *paired = world_npc_ship_for(&w, miner);
    ASSERT(paired != NULL);
    paired->pos = npc->ship->pos;
    paired->vel = npc->ship->vel;
    paired->angle = npc->ship->angle;
    *nav_npc_path(miner) = (nav_path_t){0};

    vec2 crystal_endpoint = {0};
    ASSERT(test_station_smelt_endpoint_for_ore(&w.stations[2],
                                               COMMODITY_CRYSTAL_ORE,
                                               &crystal_endpoint));

    world_sim_step(&w, SIM_DT);

    const nav_path_t *path = nav_npc_path(miner);
    ASSERT(v2_dist_sq(path->goal, crystal_endpoint) < 5.0f * 5.0f);
}

TEST(test_miner_drops_fragment_without_matching_smelt_endpoint) {
    WORLD_DECL;
    world_reset(&w);

    int miner = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_MINER
            && w.npc_ships[i].home_station == 2) {
            miner = i;
            break;
        }
    }
    ASSERT(miner >= 0);

    for (int m = 0; m < w.stations[2].module_count; m++) {
        station_module_t *mod = &w.stations[2].modules[m];
        if (mod->type == MODULE_FURNACE &&
            (commodity_t)mod->commodity == COMMODITY_CRYSTAL_INGOT) {
            mod->commodity = (uint8_t)COMMODITY_CUPRITE_INGOT;
        }
    }
    ASSERT(!test_station_smelt_endpoint_for_ore(&w.stations[2],
                                                COMMODITY_CRYSTAL_ORE,
                                                NULL));

    int frag = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { frag = i; break; }
    }
    ASSERT(frag >= 0);
    asteroid_t *tow = &w.asteroids[frag];
    memset(tow, 0, sizeof(*tow));
    tow->active = true;
    tow->tier = ASTEROID_TIER_S;
    tow->commodity = COMMODITY_CRYSTAL_ORE;
    tow->radius = 12.0f;
    tow->ore = 1.0f;
    tow->max_ore = 1.0f;

    npc_ship_t *npc = &w.npc_ships[miner];
    npc->state = NPC_STATE_RETURN_TO_STATION;
    npc->target_asteroid = -1;
    npc_set_towed_fragment_index(npc, frag);
    npc->ship->pos = v2_add(w.stations[2].pos, v2(100.0f, 0.0f));
    ship_t *paired = world_npc_ship_for(&w, miner);
    ASSERT(paired != NULL);
    paired->pos = npc->ship->pos;

    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(npc_towed_fragment_index(npc), -1);
    ASSERT_EQ_INT(npc->state, NPC_STATE_IDLE);
}

TEST(test_scenario_upgrade_requires_products) {
    WORLD_DECL;
    world_reset(&w);
    w.players[0].session_ready = true;
    memset(w.players[0].session_token, 0x01, 8);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    ASSERT(w.players[0].docked);

    /* Launch then dock at station 2 (Helios Works - has laser upgrade) */
    w.players[0].input.interact = true;
    world_sim_step(&w, SIM_DT);
    w.players[0].input.interact = false;
    ASSERT(!w.players[0].docked);

    /* Dock directly at station 2 for test */
    w.players[0].docked = true;
    w.players[0].current_station = 2;
    w.players[0].nearby_station = 2;
    w.players[0].in_dock_range = true;
    w.players[0].ship->pos = w.stations[2].pos;
    w.players[0].ship->vel = v2(0.0f, 0.0f);
    ASSERT(w.players[0].docked);
    ASSERT_EQ_INT(w.players[0].current_station, 2);

    /* Give player enough credits at station 2 */
    ledger_earn(&w.stations[2], w.players[0].session_token, 1000.0f);
    int level_before = w.players[0].ship->mining_level;

    /* Set inventory for PRODUCT_LASER_MODULE to 0 */
    ASSERT(test_set_station_finished_units(
        &w.stations[2], COMMODITY_LASER_MODULE, 0));

    /* Try upgrade_mining -- should fail (no product stock) */
    w.players[0].input.upgrade_mining = true;
    world_sim_step(&w, SIM_DT);
    w.players[0].input.upgrade_mining = false;
    ASSERT_EQ_INT(w.players[0].ship->mining_level, level_before);

    /* Mint manifest + float in lockstep. The manifest reconcile pass at
     * end of tick now snaps inventory[c] DOWN to manifest_count for
     * finished goods, so a bare float assignment would get trimmed to
     * zero before the upgrade path runs. Use the helper for correctness. */
    station_finished_mint(&w.stations[2], COMMODITY_LASER_MODULE, 20, NULL);

    /* Try upgrade_mining -- should succeed */
    w.players[0].input.upgrade_mining = true;
    world_sim_step(&w, SIM_DT);
    w.players[0].input.upgrade_mining = false;
    ASSERT_EQ_INT(w.players[0].ship->mining_level, level_before + 1);
}

static contract_t *test_starter_refit_work_order(
    world_t *w, int *out_index) {
    if (out_index) *out_index = -1;
    if (!w) return NULL;
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        if (!w->contracts[i].active ||
            !starter_refit_work_order_matches(
                &w->contracts[i])) {
            continue;
        }
        if (out_index) *out_index = i;
        return &w->contracts[i];
    }
    return NULL;
}

TEST(test_starter_laser_reserve_has_fixed_trusted_origin) {
    WORLD_DECL;
    world_reset(&w);
    world_seed_station_chain_genesis(&w);

    station_t *kepler = &w.stations[1];
    static const uint8_t reserve_origin[8] =
        { 'K','E','P','L','A','S','R','1' };
    bool found[8] = {false};
    int laser_units = 0;
    const ship_receipts_t *custody =
        cargo_store_receipts_const(
            &kepler->cargo_store);
    ASSERT(custody != NULL);
    ASSERT_EQ_INT(custody->count,
                  kepler->manifest.count);
    ASSERT(custody->chains != NULL);
    for (uint16_t unit_idx = 0;
         unit_idx < kepler->manifest.count; unit_idx++) {
        const cargo_unit_t *unit =
            &kepler->manifest.units[unit_idx];
        if ((commodity_t)unit->commodity !=
            COMMODITY_LASER_MODULE) {
            continue;
        }
        laser_units++;
        ASSERT_EQ_INT(unit->recipe_id,
                      RECIPE_LEGACY_MIGRATE);
        ASSERT_EQ_INT(unit->origin_station, 1);

        int matched_index = -1;
        for (uint16_t reserve_idx = 0;
             reserve_idx < 8; reserve_idx++) {
            cargo_unit_t expected = {0};
            ASSERT(hash_legacy_migrate_unit(
                reserve_origin,
                COMMODITY_LASER_MODULE,
                reserve_idx, &expected));
            if (memcmp(unit->pub, expected.pub,
                       sizeof(unit->pub)) == 0) {
                matched_index = (int)reserve_idx;
                break;
            }
        }
        ASSERT(matched_index >= 0);
        ASSERT(!found[matched_index]);
        found[matched_index] = true;

        cargo_receipt_origin_proof_t origin = {0};
        ASSERT_EQ_INT(
            cargo_receipt_resolve_local_origin(
                kepler, unit->pub, &origin),
            CARGO_RECEIPT_ORIGIN_RESOLVE_VERIFIED);
        ASSERT_EQ_INT(origin.event_type,
                      CARGO_RECEIPT_ORIGIN_EVENT_CRAFT);
        ASSERT_EQ_INT(origin.craft_recipe_id,
                      RECIPE_LEGACY_MIGRATE);
        ASSERT(memcmp(origin.output_cargo_pub,
                      unit->pub, 32) == 0);
        ASSERT(memcmp(origin.authority,
                      kepler->station_pubkey, 32) == 0);

        const cargo_receipt_chain_t *chain =
            &custody->chains[unit_idx];
        cargo_receipt_station_evaluation_t accepted =
            cargo_receipt_evaluate_at_station(
                &w, 1, unit, chain);
        ASSERT(accepted.accepted);
        if (chain->len == 0) {
            /*
             * Genesis stock is still in its authoring station's custody,
             * so the normal local-origin exception is its valid receipt
             * state until the first physical transfer.
             */
            ASSERT(accepted.local_origin_without_receipt);
        } else {
            ASSERT_EQ_INT(
                cargo_receipt_chain_verify(
                    chain->links, chain->len,
                    unit->pub),
                CARGO_RECEIPT_OK);
        }
    }
    ASSERT_EQ_INT(laser_units, 8);
    for (int reserve_idx = 0;
         reserve_idx < 8; reserve_idx++) {
        ASSERT(found[reserve_idx]);
    }
}

TEST(test_fresh_world_kepler_starter_laser_refit_bootstrap) {
    WORLD_DECL;
    world_reset(&w);
    test_world_clear_npcs(&w);

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->id = 0;
    actor_principal_t player_principal =
        actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        sp, 0x62, &player_principal));
    station_t *kepler = &w.stations[1];
    station_t *prospect = &w.stations[0];
    int need = (int)ceilf(upgrade_product_cost(sp->ship,
                                               SHIP_UPGRADE_MINING));
    ASSERT_EQ_INT(need, 8);
    ASSERT_EQ_INT(station_finished_count(kepler,
                                         COMMODITY_LASER_MODULE), need);

    float refit_price = upgrade_station_credit_cost(
        kepler, sp->ship, SHIP_UPGRADE_MINING, need);
    ASSERT(refit_price > 0.0f);
    ASSERT(!can_afford_upgrade(kepler, sp->ship,
                               SHIP_UPGRADE_MINING, 0.0f));

    int work_index = -1;
    contract_t *work =
        test_starter_refit_work_order(&w, &work_index);
    ASSERT(work != NULL);
    ASSERT_EQ_INT((int)work->quantity_needed, need);
    ASSERT_EQ_INT(work->required_recipe_id, RECIPE_SMELT);
    ASSERT((work->proof_flags &
            CONTRACT_PROOF_REQUIRE_PROOF) != 0);
    ASSERT(contract_price(work) * (float)need +
               FLOAT_EPSILON >=
           refit_price);

    /* The stock exists but is not free: a zero-balance attempt is inert. */
    sp->docked = true;
    sp->current_station = 1;
    sp->nearby_station = 1;
    sp->in_dock_range = true;
    sp->ship->pos = kepler->pos;
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->input.upgrade_mining = true;
    world_sim_step(&w, SIM_DT);
    sp->input.upgrade_mining = false;

    ASSERT_EQ_INT(sp->ship->mining_level, 0);
    ASSERT_EQ_INT(station_finished_count(kepler,
                                         COMMODITY_LASER_MODULE), need);
    ASSERT_EQ_FLOAT(ledger_balance_by_pubkey(
                        kepler, sp->pubkey),
                    0.0f, 0.001f);
    ASSERT(test_starter_refit_work_order(
               &w, NULL) != NULL);

    /*
     * Mine/smelt leg: a physical Ferrite fragment is recipe-smelted at
     * Prospect into an exact station-custody pod. Freeze the ring endpoints
     * only so the deterministic test does not chase a rotating beam.
     */
    sp->docked = true;
    sp->current_station = 0;
    sp->nearby_station = 0;
    sp->in_dock_range = true;
    anchor_ship_in_station(sp, &w);
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        prospect->arm_speed[arm] = 0.0f;
        prospect->arm_rotation[arm] = 0.0f;
    }
    vec2 smelt_target = prospect->pos;
    ASSERT(test_station_smelt_endpoint_for_ore(
        prospect, COMMODITY_FERRITE_ORE,
        &smelt_target));
    int furnace_idx = -1;
    for (int i = 0; i < prospect->module_count; i++) {
        if (!prospect->modules[i].scaffold &&
            prospect->modules[i].type ==
                MODULE_FURNACE &&
            module_instance_input_ore(
                &prospect->modules[i]) ==
                COMMODITY_FERRITE_ORE) {
            furnace_idx = i;
            break;
        }
    }
    ASSERT(furnace_idx >= 0);
    for (int i = 0; i < MAX_CARGO_PODS; i++)
        world_cargo_pod_clear_tractor(&w, i);
    memset(w.cargo_pods, 0,
           sizeof(w.cargo_pods));
    vec2 shell_pos = module_world_pos_ring(
        prospect, prospect->modules[furnace_idx].ring,
        prospect->modules[furnace_idx].slot);
    vec2 shell_out =
        v2_norm(v2_sub(shell_pos, prospect->pos));
    shell_pos = v2_add(
        shell_pos,
        v2_scale(
            shell_out,
            STATION_MODULE_COL_RADIUS +
                18.0f + 8.0f));
    int shell_pod = test_spawn_frame_pod(
        &w, shell_pos, 1);
    ASSERT(shell_pod >= 0);
    ASSERT(test_anchor_pod_legacy_cargo(
        &w, 0, shell_pod));
    ASSERT(world_cargo_pod_set_module_tractor(
        &w, shell_pod, 0, furnace_idx));
    ASSERT(cargo_pod_module_tractor_anchor(&w, &w.cargo_pods[shell_pod],
                                         0, furnace_idx, &w.cargo_pods[shell_pod].pos));
    ASSERT(cargo_pod_module_tractor_arrived(&w, &w.cargo_pods[shell_pod], 0, furnace_idx));

    int fragment = test_spawn_smelt_fragment(
        &w, COMMODITY_FERRITE_ORE,
        (float)need, smelt_target);
    ASSERT(fragment >= 0);
    asteroid_t *ore = &w.asteroids[fragment];
    ore->last_fractured_by = 0;
    ore->last_towed_by = 0;
    memcpy(ore->last_fractured_token,
           sp->session_token,
           sizeof(ore->last_fractured_token));
    memcpy(ore->last_towed_token,
           sp->session_token,
           sizeof(ore->last_towed_token));

    int smelt_steps = 0;
    while (w.asteroids[fragment].active &&
           smelt_steps < 600) {
        step_furnace_smelting(&w, SIM_DT);
        w.time += SIM_DT;
        w.tick++;
        smelt_steps++;
    }
    ASSERT(!w.asteroids[fragment].active);

    int ingot_pod = -1;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        cargo_pod_t *pod = &w.cargo_pods[i];
        if (!cargo_pod_has_exact_manifest(
                pod, COMMODITY_FERRITE_INGOT) ||
            pod->manifest_count != (uint16_t)need) {
            continue;
        }
        bool all_smelted = true;
        for (uint16_t u = 0;
             u < pod->manifest_count; u++) {
            if (pod->manifest_units[u].recipe_id !=
                    RECIPE_SMELT ||
                pod->manifest_units[u].origin_station != 0) {
                all_smelted = false;
                break;
            }
        }
        if (all_smelted) {
            ingot_pod = i;
            break;
        }
    }
    ASSERT(ingot_pod >= 0);
    world_cargo_pod_clear_tractor(&w, ingot_pod);
    w.cargo_pods[ingot_pod].pos = sp->ship->pos;
    ASSERT(world_cargo_pod_set_player_tractor(
        &w, ingot_pod, 0));

    uint8_t selection_token[32];
    ASSERT(server_cargo_pod_selection_token(
        &w, ingot_pod, selection_token));
    uint16_t presented = 0;
    ASSERT_EQ_INT(
        server_present_towed_pod(
            &w, 0, (uint8_t)ingot_pod,
            selection_token, NULL, NULL,
            &presented),
        CARGO_POD_PRESENT_OK);
    ASSERT_EQ_INT(presented, need);
    ASSERT_EQ_INT(ship_finished_count(
                      sp->ship,
                      COMMODITY_FERRITE_INGOT),
                  need);

    const ship_receipts_t *receipts =
        ship_get_receipts_const(sp->ship);
    ASSERT(receipts != NULL);
    ASSERT_EQ_INT(receipts->count,
                  sp->ship->manifest.count);
    for (uint16_t u = 0;
         u < sp->ship->manifest.count; u++) {
        const cargo_unit_t *unit =
            &sp->ship->manifest.units[u];
        ASSERT_EQ_INT(unit->recipe_id, RECIPE_SMELT);
        ASSERT(contract_fit_is_ok(
            contract_fit_cargo_unit(work, unit)));
        ASSERT(receipts->chains[u].len > 0);
        cargo_receipt_station_evaluation_t trust =
            cargo_receipt_evaluate_at_station(
                &w, 1, unit,
                &receipts->chains[u]);
        ASSERT(trust.accepted);
    }

    /*
     * Physical haul leg: run the real player autopilot from Prospect to
     * Kepler. The whole scenario, including smelt, must remain far below
     * one in-game hour.
     */
    sp->docked = false;
    sp->current_station = 0;
    sp->nearby_station = -1;
    sp->in_dock_range = false;
    sp->ship->pos = v2_add(
        prospect->pos, v2(0.0f, 1600.0f));
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->server_brain_mode =
        SERVER_BRAIN_MODE_HEURISTIC_LOGISTICS;
    sp->autopilot_mode = 1;
    sp->autopilot_state =
        AUTOPILOT_STEP_LOGISTICS_TRAVEL;
    sp->autopilot_station_target = 1;
    sp->autopilot_cargo =
        COMMODITY_FERRITE_INGOT;
    sp->autopilot_timer = 0.0f;
    sp->autopilot_stuck_timer = 0.0f;
    int travel_steps = 0;
    while (!(sp->docked &&
             sp->current_station == 1) &&
           travel_steps < 120 * 180) {
        world_sim_step(&w, SIM_DT);
        travel_steps++;
    }
    ASSERT(sp->docked);
    ASSERT_EQ_INT(sp->current_station, 1);
    ASSERT(w.time < 3600.0f);

    sp->autopilot_mode = 0;
    sp->autopilot_state = AUTOPILOT_STEP_FIND_TARGET;
    sp->input.service_sell = true;
    sp->input.service_sell_only =
        COMMODITY_FERRITE_INGOT;
    sp->input.service_sell_one = false;
    float balance_before_work =
        ledger_balance_by_pubkey(kepler, sp->pubkey);
    world_sim_step(&w, SIM_DT);
    sp->input.service_sell = false;

    float balance_after_work =
        ledger_balance_by_pubkey(kepler, sp->pubkey);
    ASSERT(balance_after_work > balance_before_work);
    ASSERT_EQ_FLOAT(
        balance_after_work - balance_before_work,
        (float)llroundf(contract_price(
            &w.contracts[work_index])) *
            (float)need,
        0.001f);
    ASSERT_EQ_INT(ship_finished_count(
                      sp->ship,
                      COMMODITY_FERRITE_INGOT),
                  0);
    ASSERT_EQ_INT(station_finished_count(
                      kepler,
                      COMMODITY_FERRITE_INGOT),
                  need);
    ASSERT(!w.contracts[work_index].active);
    ASSERT(w.contracts[work_index].quantity_needed <=
           FLOAT_EPSILON);

    /* The paid work-order handoff is also a real production delivery. The
     * transferred, receipt-backed Prospect ingots must become ordinary
     * Kepler Frame Press input rather than stopping at the station ledger. */
    for (int batch = 0; batch < need; batch++)
        sim_step_station_production(&w, 1.0f);
    world_refresh_station_physical_inventories(&w);
    ASSERT_EQ_INT(station_finished_count(
                      kepler,
                      COMMODITY_FERRITE_INGOT),
                  0);
    ASSERT_EQ_FLOAT(station_inventory_amount(
                        kepler,
                        COMMODITY_FRAME),
                    (float)(need * CELL_STRUTS_PER_INGOT),
                    0.001f);

    float live_refit_price =
        upgrade_station_credit_cost(
            kepler, sp->ship,
            SHIP_UPGRADE_MINING, need);
    ASSERT(balance_after_work + FLOAT_EPSILON >=
           live_refit_price);
    ASSERT(can_afford_upgrade(
        kepler, sp->ship, SHIP_UPGRADE_MINING,
        balance_after_work));

    sp->input.upgrade_mining = true;
    world_sim_step(&w, SIM_DT);
    sp->input.upgrade_mining = false;
    float balance_after_refit =
        ledger_balance_by_pubkey(kepler, sp->pubkey);

    ASSERT_EQ_INT(sp->ship->mining_level, 1);
    ASSERT_EQ_INT(station_finished_count(
                      kepler,
                      COMMODITY_LASER_MODULE),
                  0);
    ASSERT_EQ_FLOAT(
        balance_after_work - balance_after_refit,
        live_refit_price, 0.01f);
    ASSERT(test_starter_refit_work_order(
               &w, NULL) == NULL);
    ASSERT(w.time < 3600.0f);
}

TEST(test_starter_refit_partial_contributor_cannot_deadlock_fresh_player) {
    WORLD_DECL;
    world_reset(&w);
    test_world_clear_npcs(&w);

    int work_index = -1;
    contract_t *work =
        test_starter_refit_work_order(&w, &work_index);
    ASSERT(work != NULL);
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        if (i != work_index)
            memset(&w.contracts[i], 0,
                   sizeof(w.contracts[i]));
    }

    server_player_t *first = &w.players[0];
    player_init_ship(first, &w);
    first->id = 0;
    actor_principal_t first_principal =
        actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        first, 0x82, &first_principal));
    first->docked = true;
    first->current_station = 1;
    first->nearby_station = 1;
    first->in_dock_range = true;
    ASSERT(test_add_trusted_smelt_ingots(
        &w, first, 1, 0x31, 8100));

    contract_t work_before =
        w.contracts[work_index];
    uint64_t kepler_chain_before =
        w.stations[1].chain_event_count;
    float first_payout =
        server_deliver_trusted_manifest_contract_cargo(
            &w, 0, COMMODITY_FERRITE_INGOT, 1);
    ASSERT_EQ_FLOAT(first_payout, 0.0f, 0.001f);
    ASSERT(memcmp(&w.contracts[work_index],
                  &work_before,
                  sizeof(work_before)) == 0);
    ASSERT_EQ_INT(
        (int)w.stations[1].chain_event_count,
        (int)kepler_chain_before);
    ASSERT_EQ_INT(ship_finished_count(
                      first->ship,
                      COMMODITY_FERRITE_INGOT),
                  1);
    ASSERT_EQ_FLOAT(ledger_balance_by_pubkey(
                        &w.stations[1],
                        first->pubkey),
                    0.0f, 0.001f);
    ASSERT(w.contracts[work_index].active);
    ASSERT_EQ_FLOAT(
        w.contracts[work_index].quantity_needed,
        8.0f, 0.001f);
    ASSERT(contract_ownership_is_open(
        &w.contracts[work_index]));

    /*
     * A partial contributor cannot price-fragment or claim the public
     * quota. They leave permanently with the one-unit attempt still inert.
     */
    first->connected = false;
    first->session_ready = false;

    server_player_t *fresh = &w.players[1];
    player_init_ship(fresh, &w);
    fresh->id = 1;
    actor_principal_t fresh_principal =
        actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        fresh, 0xC2, &fresh_principal));
    fresh->docked = true;
    fresh->current_station = 1;
    fresh->nearby_station = 1;
    fresh->in_dock_range = true;
    ASSERT(test_add_trusted_smelt_ingots(
        &w, fresh, 8, 0x51, 8200));

    station_t *kepler = &w.stations[1];
    int reserve_units =
        (int)ceilf(upgrade_product_cost(
            fresh->ship, SHIP_UPGRADE_MINING));
    float live_refit = upgrade_station_credit_cost(
        kepler, fresh->ship,
        SHIP_UPGRADE_MINING, reserve_units);
    ASSERT(live_refit > 0.0f);
    float visible_unit_payout =
        contract_price(&w.contracts[work_index]);
    float fresh_payout =
        server_deliver_trusted_manifest_contract_cargo(
            &w, 1, COMMODITY_FERRITE_INGOT, 8);
    ASSERT_EQ_FLOAT(
        fresh_payout,
        (float)llroundf(visible_unit_payout) *
            (float)reserve_units,
        0.001f);
    ASSERT(fresh_payout + FLOAT_EPSILON >=
           live_refit);
    float fresh_balance = ledger_balance_by_pubkey(
        kepler, fresh->pubkey);
    ASSERT(fresh_balance + FLOAT_EPSILON >=
           live_refit);
    ASSERT(can_afford_upgrade(
        kepler, fresh->ship,
        SHIP_UPGRADE_MINING, fresh_balance));
    ASSERT(!w.contracts[work_index].active);
    ASSERT(w.contracts[work_index].quantity_needed <=
           FLOAT_EPSILON);
    ASSERT(contract_ownership_is_open(
        &w.contracts[work_index]));

    fresh->input.upgrade_mining = true;
    world_sim_step(&w, SIM_DT);
    fresh->input.upgrade_mining = false;
    ASSERT_EQ_INT(fresh->ship->mining_level, 1);
    ASSERT_EQ_INT(station_finished_count(
                      kepler,
                      COMMODITY_LASER_MODULE),
                  0);
    ASSERT(test_starter_refit_work_order(
               &w, NULL) == NULL);
}

TEST(test_starter_refit_ledger_full_failure_is_byte_inert) {
    WORLD_DECL;
    world_reset(&w);
    test_world_clear_npcs(&w);

    int work_index = -1;
    contract_t *work =
        test_starter_refit_work_order(&w, &work_index);
    ASSERT(work != NULL);
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        if (i != work_index)
            memset(&w.contracts[i], 0,
                   sizeof(w.contracts[i]));
    }

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->id = 0;
    actor_principal_t player_principal =
        actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        sp, 0xA2, &player_principal));
    sp->docked = true;
    sp->current_station = 1;
    sp->nearby_station = 1;
    sp->in_dock_range = true;
    ASSERT(test_add_trusted_smelt_ingots(
        &w, sp, 8, 0x71, 8300));

    station_t *kepler = &w.stations[1];
    memset(kepler->ledger, 0,
           sizeof(kepler->ledger));
    kepler->ledger_count = STATION_LEDGER_MAX;
    for (int i = 0; i < STATION_LEDGER_MAX; i++) {
        kepler->ledger[i].player_pubkey[0] = 0xE1;
        kepler->ledger[i].player_pubkey[31] =
            (uint8_t)(i + 1);
        kepler->ledger[i].balance =
            5.0f + (float)i;
        kepler->ledger[i].lifetime_supply =
            10.0f + (float)i;
    }

    cargo_store_t ship_before = {0};
    cargo_store_t station_before = {0};
    ASSERT(cargo_store_clone(
        &ship_before, &sp->ship->cargo_store));
    ASSERT(cargo_store_clone(
        &station_before, &kepler->cargo_store));
    contract_t contract_before =
        w.contracts[work_index];
    station_ledger_entry_t
        ledger_before[STATION_LEDGER_MAX];
    memcpy(ledger_before, kepler->ledger,
           sizeof(ledger_before));
    int ledger_count_before = kepler->ledger_count;
    uint64_t chain_count_before =
        kepler->chain_event_count;
    uint8_t chain_hash_before[32];
    memcpy(chain_hash_before,
           kepler->chain_last_hash,
           sizeof(chain_hash_before));
    float inventory_before[COMMODITY_COUNT];
    memcpy(inventory_before,
           kepler->_inventory_cache,
           sizeof(inventory_before));
    float residue_before[COMMODITY_COUNT];
    memcpy(residue_before,
           kepler->_finished_residue,
           sizeof(residue_before));
    bool manifest_dirty_before =
        kepler->manifest_dirty;
    float credits_before =
        sp->ship->stat_credits_earned;
    int events_before = w.events.count;

    ASSERT_EQ_FLOAT(
        server_deliver_trusted_manifest_contract_cargo(
            &w, 0, COMMODITY_FERRITE_INGOT, 8),
        0.0f, 0.001f);
    ASSERT(test_cargo_store_matches(
        &sp->ship->cargo_store, &ship_before));
    ASSERT(test_cargo_store_matches(
        &kepler->cargo_store, &station_before));
    ASSERT(memcmp(&w.contracts[work_index],
                  &contract_before,
                  sizeof(contract_before)) == 0);
    ASSERT_EQ_INT(kepler->ledger_count,
                  ledger_count_before);
    ASSERT(memcmp(kepler->ledger, ledger_before,
                  sizeof(ledger_before)) == 0);
    ASSERT_EQ_INT((int)kepler->chain_event_count,
                  (int)chain_count_before);
    ASSERT(memcmp(kepler->chain_last_hash,
                  chain_hash_before,
                  sizeof(chain_hash_before)) == 0);
    ASSERT(memcmp(kepler->_inventory_cache,
                  inventory_before,
                  sizeof(inventory_before)) == 0);
    ASSERT(memcmp(kepler->_finished_residue,
                  residue_before,
                  sizeof(residue_before)) == 0);
    ASSERT_EQ_INT(kepler->manifest_dirty,
                  manifest_dirty_before);
    ASSERT_EQ_FLOAT(
        sp->ship->stat_credits_earned,
        credits_before, 0.001f);
    ASSERT_EQ_INT(w.events.count, events_before);

    cargo_store_cleanup(&ship_before);
    cargo_store_cleanup(&station_before);
}

TEST(test_starter_refit_mid_batch_chain_failure_rolls_back_and_retries) {
    WORLD_DECL;
    world_reset(&w);
    test_world_clear_npcs(&w);

    int work_index = -1;
    contract_t *work =
        test_starter_refit_work_order(&w, &work_index);
    ASSERT(work != NULL);
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        if (i != work_index)
            memset(&w.contracts[i], 0,
                   sizeof(w.contracts[i]));
    }

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->id = 0;
    actor_principal_t player_principal =
        actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        sp, 0xB2, &player_principal));
    sp->docked = true;
    sp->current_station = 1;
    sp->nearby_station = 1;
    sp->in_dock_range = true;
    ASSERT(test_add_trusted_smelt_ingots(
        &w, sp, 8, 0x91, 8400));

    station_t *kepler = &w.stations[1];
    cargo_store_t ship_before = {0};
    cargo_store_t station_before = {0};
    ASSERT(cargo_store_clone(
        &ship_before, &sp->ship->cargo_store));
    ASSERT(cargo_store_clone(
        &station_before, &kepler->cargo_store));
    contract_t contract_before =
        w.contracts[work_index];
    station_ledger_entry_t
        ledger_before[STATION_LEDGER_MAX];
    memcpy(ledger_before, kepler->ledger,
           sizeof(ledger_before));
    int ledger_count_before = kepler->ledger_count;
    uint64_t chain_count_before =
        kepler->chain_event_count;
    uint8_t chain_hash_before[32];
    memcpy(chain_hash_before,
           kepler->chain_last_hash,
           sizeof(chain_hash_before));
    float inventory_before[COMMODITY_COUNT];
    memcpy(inventory_before,
           kepler->_inventory_cache,
           sizeof(inventory_before));
    float residue_before[COMMODITY_COUNT];
    memcpy(residue_before,
           kepler->_finished_residue,
           sizeof(residue_before));
    bool manifest_dirty_before =
        kepler->manifest_dirty;
    float credits_before =
        sp->ship->stat_credits_earned;
    int events_before = w.events.count;

    /*
     * Fail immediately before the fourth TRANSFER. The chain writer has
     * already written three complete TRANSFER+TRADE pairs, so this exercises
     * real mid-batch truncation rather than a preflight rejection.
     */
    chain_log_test_fault_inject(
        CHAIN_LOG_TEST_FAULT_WRITE,
        CHAIN_EVT_TRANSFER, 4);
    ASSERT_EQ_FLOAT(
        server_deliver_trusted_manifest_contract_cargo(
            &w, 0, COMMODITY_FERRITE_INGOT, 8),
        0.0f, 0.001f);
    chain_log_test_fault_clear();

    ASSERT(test_cargo_store_matches(
        &sp->ship->cargo_store, &ship_before));
    ASSERT(test_cargo_store_matches(
        &kepler->cargo_store, &station_before));
    ASSERT(memcmp(&w.contracts[work_index],
                  &contract_before,
                  sizeof(contract_before)) == 0);
    ASSERT_EQ_INT(kepler->ledger_count,
                  ledger_count_before);
    ASSERT(memcmp(kepler->ledger, ledger_before,
                  sizeof(ledger_before)) == 0);
    ASSERT_EQ_INT((int)kepler->chain_event_count,
                  (int)chain_count_before);
    ASSERT(memcmp(kepler->chain_last_hash,
                  chain_hash_before,
                  sizeof(chain_hash_before)) == 0);
    ASSERT(memcmp(kepler->_inventory_cache,
                  inventory_before,
                  sizeof(inventory_before)) == 0);
    ASSERT(memcmp(kepler->_finished_residue,
                  residue_before,
                  sizeof(residue_before)) == 0);
    ASSERT_EQ_INT(kepler->manifest_dirty,
                  manifest_dirty_before);
    ASSERT_EQ_FLOAT(
        sp->ship->stat_credits_earned,
        credits_before, 0.001f);
    ASSERT_EQ_INT(w.events.count, events_before);
    ASSERT(kepler->chain_append_blocked);
    ASSERT_EQ_INT(kepler->chain_health_status,
                  CHAIN_HEALTH_FAILED);

    uint64_t verified_count = 0;
    uint8_t verified_hash[32] = {0};
    chain_log_verify_report_t report = {0};
    ASSERT(chain_log_verify_station(
        kepler, &verified_count,
        verified_hash, &report));
    ASSERT_EQ_INT((int)verified_count,
                  (int)chain_count_before);
    ASSERT(memcmp(verified_hash,
                  chain_hash_before,
                  sizeof(verified_hash)) == 0);

    /*
     * After explicit operator-style health recovery, the same intact batch
     * can complete from the exact pre-fault head.
     */
    chain_log_health_set(
        kepler, CHAIN_HEALTH_OK, false,
        chain_count_before, chain_hash_before, NULL);
    float visible_unit_payout =
        contract_price(&w.contracts[work_index]);
    float payout =
        server_deliver_trusted_manifest_contract_cargo(
            &w, 0, COMMODITY_FERRITE_INGOT, 8);
    ASSERT_EQ_FLOAT(
        payout,
        (float)llroundf(visible_unit_payout) * 8.0f,
        0.001f);
    ASSERT_EQ_FLOAT(
        ledger_balance_by_pubkey(kepler, sp->pubkey),
        payout, 0.001f);
    ASSERT_EQ_INT(ship_finished_count(
                      sp->ship,
                      COMMODITY_FERRITE_INGOT),
                  0);
    ASSERT(!w.contracts[work_index].active);
    ASSERT(w.contracts[work_index].quantity_needed <=
           FLOAT_EPSILON);
    ASSERT_EQ_INT(
        (int)kepler->chain_event_count,
        (int)(chain_count_before + 16u));
    ASSERT(chain_log_verify_station(
        kepler, &verified_count,
        verified_hash, &report));
    ASSERT_EQ_INT((int)verified_count,
                  (int)kepler->chain_event_count);
    ASSERT(memcmp(verified_hash,
                  kepler->chain_last_hash,
                  sizeof(verified_hash)) == 0);

    cargo_store_cleanup(&ship_before);
    cargo_store_cleanup(&station_before);
}

TEST(test_starter_laser_bootstrap_components_are_seed_independent) {
    WORLD_DECL;
    /*
     * Supported seed equivalence classes: zero invokes the documented
     * fallback; every non-zero uint32_t is accepted verbatim. Exercise the
     * operational replay/soak examples plus both signed boundaries and the
     * unsigned maximum. The starter path below is authored inventory/work,
     * not procedural belt output, so no seed-dependent branch remains.
     */
    const struct {
        uint32_t requested;
        uint32_t expected;
    } supported_seeds[] = {
        { 0u,          2037u },
        { 1u,             1u },
        { 663u,         663u },
        { 2037u,       2037u },
        { 4242u,       4242u },
        { 0x7fffffffu, 0x7fffffffu },
        { 0x80000000u, 0x80000000u },
        { 0xffffffffu, 0xffffffffu },
    };
    for (size_t i = 0;
         i < sizeof(supported_seeds) /
                 sizeof(supported_seeds[0]);
         i++) {
        w.rng = supported_seeds[i].requested;
        world_reset(&w);
        ASSERT_EQ_INT(
            w.belt_seed,
            supported_seeds[i].expected);
        ASSERT_EQ_INT(station_finished_count(
                          &w.stations[1],
                          COMMODITY_LASER_MODULE),
                      8);
        contract_t *work =
            test_starter_refit_work_order(&w, NULL);
        ASSERT(work != NULL);
        ASSERT_EQ_INT((int)work->quantity_needed, 8);
        ship_t fresh_ship = {0};
        float live_price =
            upgrade_station_credit_cost(
                &w.stations[1], &fresh_ship,
                SHIP_UPGRADE_MINING, 8);
        ASSERT(live_price > 0.0f);
        ASSERT(contract_price(work) * 8.0f +
                   FLOAT_EPSILON >=
               live_price);
        ASSERT(station_is_active(&w.stations[0]));
        ASSERT(station_can_smelt(
            &w.stations[0],
            COMMODITY_FERRITE_ORE));
        ASSERT(test_count_exact_pod_units(
                   &w, COMMODITY_FRAME) > 0);

        bool found_l3_helios_miner = false;
        for (int n = 0; n < MAX_NPC_SHIPS; n++) {
            npc_ship_t *npc = &w.npc_ships[n];
            if (!npc->active || npc->role != NPC_ROLE_MINER ||
                npc->home_station != 2) {
                continue;
            }
            found_l3_helios_miner =
                npc->ship->mining_level >= 2;
            break;
        }
        ASSERT(found_l3_helios_miner);

        int loaner_count = 0;
        for (int a = 0; a < MAX_SHIP_ASSETS; a++) {
            const ship_asset_t *asset = &w.ship_assets[a];
            if (!asset->active || !asset->loaner) continue;
            loaner_count++;
            ASSERT_EQ_INT(
                asset->stored_ship.mining_level, 0);
        }
        ASSERT(loaner_count > 0);
    }
}

TEST(test_starter_laser_recovery_is_physical_and_never_free) {
    WORLD_DECL;
    world_reset(&w);

    station_t *kepler = &w.stations[1];
    station_t *helios = &w.stations[2];

    /* The finite opening reserve/order has been consumed. */
    ASSERT(test_set_station_finished_units(
        kepler, COMMODITY_LASER_MODULE, 0));
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        if (starter_refit_work_order_matches(
                &w.contracts[i])) {
            w.contracts[i].active = false;
            w.contracts[i].quantity_needed = 0.0f;
        }
    }

    /*
     * Kepler's ordinary scarcity policy exposes the recovery sink. Isolate
     * the other shipyard-kit targets so Laser Modules are deterministic.
     */
    memset(w.contracts, 0, sizeof(w.contracts));
    ASSERT(test_set_station_finished_units(
        kepler, COMMODITY_FRAME, 12));
    ASSERT(test_set_station_finished_units(
        kepler, COMMODITY_TRACTOR_MODULE, 12));
    world_sim_step(&w, SIM_DT);
    contract_t *laser_import = NULL;
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        contract_t *candidate = &w.contracts[i];
        if (candidate->active &&
            candidate->action == CONTRACT_TRACTOR &&
            candidate->station_index == 1 &&
            candidate->commodity ==
                COMMODITY_LASER_MODULE) {
            laser_import = candidate;
            break;
        }
    }
    ASSERT(laser_import != NULL);
    ASSERT((laser_import->proof_flags &
            CONTRACT_PROOF_REQUIRE_RECIPE) != 0);
    ASSERT_EQ_INT(laser_import->required_recipe_id,
                  RECIPE_LASER_BASIC);

    /*
     * Helios recovery is a real fab batch. While the station is shut down
     * the inputs remain and nothing appears; restoring it emits a physical
     * recipe-provenanced module pod accepted by Kepler's live import.
     */
    cargo_store_cleanup(&helios->cargo_store);
    ASSERT(station_manifest_bootstrap(helios));
    memset(helios->_inventory_cache, 0,
           sizeof(helios->_inventory_cache));
    memset(helios->_finished_residue, 0,
           sizeof(helios->_finished_residue));
    int laser_fab = -1;
    for (int i = 0; i < helios->module_count; i++) {
        helios->modules[i].input_buffer = 0.0f;
        helios->modules[i].output_buffer = 0.0f;
        if (!helios->modules[i].scaffold &&
            helios->modules[i].type ==
                MODULE_LASER_FAB) {
            laser_fab = i;
        }
    }
    ASSERT(laser_fab >= 0);

    cargo_unit_t inputs[3] = {{0}};
    uint8_t fragment_pub[32] = {0};
    fragment_pub[31] = 0x71;
    ASSERT(hash_ingot(
        COMMODITY_CRYSTAL_INGOT,
        MINING_GRADE_COMMON,
        fragment_pub, 0, &inputs[0]));
    ASSERT(hash_legacy_migrate_unit(
        (const uint8_t *)"RECOVFR1",
        COMMODITY_FRAME, 0, &inputs[1]));
    ASSERT(hash_legacy_migrate_unit(
        (const uint8_t *)"RECOVFR2",
        COMMODITY_FRAME, 0, &inputs[2]));
    ASSERT(test_anchor_smelt_unit(
        &w, 2, &inputs[0]));
    ASSERT(station_manifest_push_with_chain(
        helios, &inputs[0], NULL));
    ASSERT(station_manifest_push_with_chain(
        helios, &inputs[1], NULL));
    ASSERT(station_manifest_push_with_chain(
        helios, &inputs[2], NULL));
    ASSERT(test_anchor_station_legacy_cargo(&w, 2));
    helios->modules[laser_fab].input_buffer = 1.0f;

    int output_before = test_count_exact_pod_units(
        &w, COMMODITY_LASER_MODULE);
    float signal_range = helios->signal_range;
    helios->signal_range = 0.0f;
    sim_step_station_production(&w, 2.0f);
    ASSERT_EQ_INT(test_count_exact_pod_units(
                      &w,
                      COMMODITY_LASER_MODULE),
                  output_before);
    ASSERT_EQ_INT(helios->manifest.count, 3);

    helios->signal_range = signal_range;
    sim_step_station_production(&w, 2.0f);
    const cargo_pod_t *recovered =
        test_first_exact_pod_with_units(
            &w, COMMODITY_LASER_MODULE, 1);
    ASSERT(recovered != NULL);
    ASSERT_EQ_INT(
        recovered->manifest_units[0].recipe_id,
        RECIPE_LASER_BASIC);
    ASSERT(contract_fit_is_ok(
        contract_fit_cargo_unit(
            laser_import,
            &recovered->manifest_units[0])));

    ship_t fresh_ship = {0};
    float recovered_retail =
        upgrade_station_credit_cost(
            kepler, &fresh_ship,
            SHIP_UPGRADE_MINING, 8);
    ASSERT(recovered_retail > 0.0f);
    ASSERT(test_starter_refit_work_order(
               &w, NULL) == NULL);
}

TEST(test_scenario_emergency_recovery) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;

    /* Launch */
    w.players[0].input.interact = true;
    world_sim_step(&w, SIM_DT);
    w.players[0].input.interact = false;
    ASSERT(!w.players[0].docked);

    /* Give player some cargo */
    w.players[0].ship->cargo[COMMODITY_FERRITE_ORE] = 50.0f;

    /* Set hull to 1.0 (near death) */
    w.players[0].ship->hull = 1.0f;

    /* Give high velocity towards a ring 1 module to trigger collision damage.
     * Signal relay is at ring 1, slot 1 (slot 0 is dock — no collision). */
    vec2 mod = module_world_pos_ring(&w.stations[0], 1, 1);
    w.players[0].ship->pos = v2(mod.x + 60.0f, mod.y);
    w.players[0].ship->vel = v2(-2000.0f, 0.0f);

    /* Run sim for a few ticks */
    for (int i = 0; i < 10; i++)
        world_sim_step(&w, SIM_DT);

    /* Verify: player is docked (emergency recovery triggered) */
    ASSERT(w.players[0].docked);

    /* Verify: hull is restored to max */
    ASSERT_EQ_FLOAT(w.players[0].ship->hull, ship_max_hull(w.players[0].ship), 0.01f);

    /* Verify: cargo is cleared (lost on recovery) */
    ASSERT(ship_total_cargo(w.players[0].ship) < 0.01f);
}

TEST(test_scenario_product_cap_pauses_production) {
    WORLD_DECL;
    world_reset(&w);

    /* Fill Kepler's authoritative frame store to the production cap. */
    ASSERT(test_set_station_finished_units(
        &w.stations[1], COMMODITY_FRAME, (int)MAX_PRODUCT_STOCK));

    ASSERT(test_set_station_finished_units(
        &w.stations[1], COMMODITY_FERRITE_INGOT, 20));

    /* Run 120 ticks */
    for (int i = 0; i < 120; i++)
        world_sim_step(&w, SIM_DT);

    /* Verify inventory didn't exceed MAX_PRODUCT_STOCK */
    ASSERT(station_inventory_amount(
        &w.stations[1], COMMODITY_FRAME) <= MAX_PRODUCT_STOCK + 0.01f);
}

TEST(test_signal_strength_at_station) {
    /* At a station's position, signal should be 1.0 (full strength) */
    WORLD_DECL;
    world_reset(&w);
    ASSERT(signal_strength_at(&w, w.stations[0].pos) > 0.95f);
    ASSERT(signal_strength_at(&w, w.stations[1].pos) > 0.95f);
    ASSERT(signal_strength_at(&w, w.stations[2].pos) > 0.95f);
}

TEST(test_signal_strength_falls_off) {
    /* Signal should decrease linearly from 1.0 at station to 0.0 at range edge.
     * Sample south of Prospect Refinery where Kepler/Helios don't reach, so
     * the overlap boost (multi-station reinforcement) isn't in play. */
    WORLD_DECL;
    world_reset(&w);
    /* Station 0 at (0, -2400), signal_range = 9000. Point 5000u south
     * is comfortably outside Kepler/Helios ranges, so only Prospect covers it
     * (and the bilinear cache cells around it are also single-station,
     * so the overlap boost doesn't leak in via interpolation). */
    float half = signal_strength_at(&w, v2_add(w.stations[0].pos, v2(0.0f, -5000.0f)));
    ASSERT(half > 0.3f && half < 0.7f);
}

TEST(test_signal_overlap_boosts_strength) {
    /* Overlap mechanic: two connected stations covering the same point
     * give 2x the best single-station strength; three-or-more overlap
     * caps at 3x. The starter triangle overlaps all three signals at the
     * center, so the boost saturates there. */
    WORLD_DECL;
    world_reset(&w);
    /* The inner basin sits inside both Prospect and Kepler coverage. */
    vec2 inner_mid = v2_scale(v2_add(w.stations[0].pos, w.stations[1].pos), 0.5f);
    float boosted = signal_strength_at(&w, inner_mid);
    ASSERT_EQ_FLOAT(boosted, 1.0f, 0.01f);
}

TEST(test_sector_one_broken_helios_corridor) {
    WORLD_DECL;
    world_reset(&w);

    ASSERT(w.stations[2].pos.y > w.stations[1].pos.y + 12000.0f);
    ASSERT(!station_provides_signal(&w.stations[SIGNAL_FREEPORT_STATION_INDEX]));

    vec2 blackglass = w.stations[SIGNAL_FREEPORT_STATION_INDEX].pos;
    float gap_signal = signal_strength_at(&w, blackglass);
    ASSERT(gap_signal > 0.0f);
    ASSERT(gap_signal < 0.25f);

    vec2 old_corridor_mid = v2(0.0f, 11000.0f);
    float mid_signal = signal_strength_at(&w, old_corridor_mid);
    ASSERT(mid_signal > 0.0f);
    ASSERT(mid_signal < 0.25f);

    ASSERT(signal_strength_at(&w, w.stations[2].pos) > 0.95f);
}

TEST(test_freeport_dock_beacon_restores_local_control) {
    WORLD_DECL;
    world_reset(&w);

    station_t *freeport = &w.stations[SIGNAL_FREEPORT_STATION_INDEX];
    ASSERT(station_exists(freeport));
    ASSERT(!station_provides_signal(freeport));
    ASSERT(signal_strength_at(&w, freeport->pos) < 0.25f);

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->current_station = SIGNAL_FREEPORT_STATION_INDEX;
    sp->nearby_station = SIGNAL_FREEPORT_STATION_INDEX;
    sp->docked = true;
    sp->dock_berth = -1;
    anchor_ship_in_station(sp, &w);

    float berth_signal = signal_strength_at(&w, sp->ship->pos);
    ASSERT(berth_signal > 0.35f);
    ASSERT(signal_control_scale(berth_signal) > 0.35f);
}

TEST(test_signal_zero_outside_range) {
    /* Far from all stations, signal should be 0.0 */
    WORLD_DECL;
    world_reset(&w);
    ASSERT_EQ_FLOAT(signal_strength_at(&w, v2(100000.0f, 100000.0f)), 0.0f, 0.01f);
}

TEST(test_signal_max_of_stations) {
    /* When inside multiple stations' ranges, signal is the maximum, not sum */
    WORLD_DECL;
    world_reset(&w);
    /* Midpoint between station 0 and station 1 should get max of the two signals,
     * not their sum. Signal is never > 1.0. */
    float s = signal_strength_at(&w, v2(-160.0f, 0.0f));
    ASSERT(s <= 1.0f);
    ASSERT(s > 0.0f);
}

TEST(test_ship_thrust_scales_with_signal) {
    /* At low signal, ship should accelerate slower */
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    /* Place ship at station (full signal) → thrust → measure velocity */
    w.players[0].ship->pos = w.stations[0].pos;
    w.players[0].ship->vel = v2(0.0f, 0.0f);
    w.players[0].ship->angle = 0.0f;
    w.players[0].input.thrust = 1.0f;
    world_sim_step(&w, SIM_DT);
    float vel_full_signal = w.players[0].ship->vel.x;
    /* Place ship far from all stations (low/zero signal) → same thrust → should be slower */
    w.players[0].ship->pos = v2(40000.0f, 0.0f); /* outside all station signal ranges */
    w.players[0].ship->vel = v2(0.0f, 0.0f);
    w.players[0].input.thrust = 1.0f;
    world_sim_step(&w, SIM_DT);
    float vel_low_signal = w.players[0].ship->vel.x;
    /* After #82: vel_low_signal should be significantly less than vel_full_signal */
    /* Currently both are the same — no signal scaling */
    ASSERT(vel_low_signal < vel_full_signal * 0.7f);
}

TEST(test_zero_signal_preserves_ship_momentum_without_boundary_pull) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = false;
    sp->ship->pos = v2(40000.0f, 0.0f);
    sp->ship->vel = v2(120.0f, 0.0f);
    sp->ship->angle = 0.0f;
    ASSERT(signal_strength_at(&w, sp->ship->pos) < 0.01f);

    vec2 start = sp->ship->pos;
    world_sim_step_player_only(&w, 0, SIM_DT);

    ASSERT(sp->ship->pos.x > start.x);
    ASSERT(sp->ship->vel.x > 0.0f);
    ASSERT(sp->ship->vel.x < 120.0f);
    ASSERT_EQ_FLOAT(sp->ship->vel.y, 0.0f, 0.001f);
}

TEST(test_player_only_prediction_preserves_authoritative_interactions) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = false;
    w.interactions.count = 1;
    w.interactions.items[0] = (sim_interaction_t){
        .type = SIM_INTERACTION_TRACTOR_BEAM,
        .visual = SIM_INTERACTION_VISUAL_STATION_FRAGMENT_TRACTOR,
        .source = {
            .type = SIM_INTERACTION_ENTITY_STATION_MODULE,
            .index = 0,
            .aux = 1,
        },
        .target = {
            .type = SIM_INTERACTION_ENTITY_ASTEROID,
            .index = 7,
            .aux = -1,
        },
        .range = HOPPER_PULL_RANGE,
        .intensity = 0.75f,
    };

    world_sim_step_player_only(&w, 0, SIM_DT);

    ASSERT_EQ_INT(w.interactions.count, 1);
    ASSERT_EQ_INT(w.interactions.items[0].visual,
                  SIM_INTERACTION_VISUAL_STATION_FRAGMENT_TRACTOR);
    ASSERT_EQ_INT(w.interactions.items[0].target.index, 7);
}

TEST(test_asteroid_outside_signal_despawns) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_L;
    w.asteroids[0].radius = 40.0f;
    w.asteroids[0].hp = 100.0f;
    w.asteroids[0].max_hp = 100.0f;
    w.asteroids[0].pos = v2(40000.0f, 0.0f);
    w.asteroids[0].vel = v2(0.0f, 0.0f);
    world_sim_step(&w, SIM_DT);
    ASSERT(!w.asteroids[0].active);
}

TEST(test_npc_miners_avoid_zero_signal_asteroids) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    for (int i = 1; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_L;
    w.asteroids[0].radius = 50.0f;
    w.asteroids[0].hp = 120.0f;
    w.asteroids[0].max_hp = 120.0f;
    w.asteroids[0].pos = v2(260.0f, -240.0f);

    w.asteroids[1].active = true;
    w.asteroids[1].tier = ASTEROID_TIER_XL;
    w.asteroids[1].radius = 80.0f;
    w.asteroids[1].hp = 240.0f;
    w.asteroids[1].max_hp = 240.0f;
    w.asteroids[1].pos = v2(4000.0f, 0.0f);

    w.npc_ships[0].active = true;
    w.npc_ships[0].role = NPC_ROLE_MINER;
    w.npc_ships[0].ship->hull_class = HULL_CLASS_NPC_MINER;
    w.npc_ships[0].ship->mining_level = 1;
    w.npc_ships[0].home_station = 0;
    w.npc_ships[0].state = NPC_STATE_DOCKED;
    w.npc_ships[0].state_timer = 0.0f;
    w.npc_ships[0].target_asteroid = -1;
    w.npc_ships[0].ship->pos = w.stations[0].pos;
    w.npc_ships[0].ship->vel = v2(0.0f, 0.0f);
    w.npc_ships[0].ship->angle = 0.0f;

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(w.npc_ships[0].target_asteroid, 0);
}

TEST(test_npc_miner_prefers_starved_ore_over_nearest_compatible_rock) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    for (int i = 1; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    station_t *helios = &w.stations[2];
    helios->_inventory_cache[COMMODITY_CUPRITE_ORE] = 0.0f;
    helios->_inventory_cache[COMMODITY_CRYSTAL_ORE] = 0.0f;
    ASSERT(test_set_station_finished_units(helios,
                                           COMMODITY_CUPRITE_INGOT, 12));
    ASSERT(test_set_station_finished_units(helios,
                                           COMMODITY_LASER_MODULE, 0));
    ASSERT(test_set_station_finished_units(helios,
                                           COMMODITY_CRYSTAL_INGOT, 0));
    ASSERT(test_set_station_finished_units(helios,
                                           COMMODITY_TRACTOR_MODULE, 12));

    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_L;
    w.asteroids[0].commodity = COMMODITY_CUPRITE_ORE;
    w.asteroids[0].radius = 50.0f;
    w.asteroids[0].hp = 120.0f;
    w.asteroids[0].max_hp = 120.0f;
    w.asteroids[0].pos = v2_add(helios->pos, v2(350.0f, 0.0f));

    w.asteroids[1].active = true;
    w.asteroids[1].tier = ASTEROID_TIER_L;
    w.asteroids[1].commodity = COMMODITY_CRYSTAL_ORE;
    w.asteroids[1].radius = 50.0f;
    w.asteroids[1].hp = 120.0f;
    w.asteroids[1].max_hp = 120.0f;
    w.asteroids[1].pos = v2_add(helios->pos, v2(1300.0f, 0.0f));

    w.npc_ships[0].active = true;
    w.npc_ships[0].role = NPC_ROLE_MINER;
    w.npc_ships[0].ship->hull_class = HULL_CLASS_NPC_MINER;
    w.npc_ships[0].ship->mining_level = 2;
    w.npc_ships[0].home_station = 2;
    w.npc_ships[0].state = NPC_STATE_DOCKED;
    w.npc_ships[0].state_timer = 0.0f;
    w.npc_ships[0].target_asteroid = -1;
    npc_clear_towed_fragment(&w.npc_ships[0]);
    w.npc_ships[0].ship->pos = helios->pos;
    w.npc_ships[0].ship->vel = v2(0.0f, 0.0f);
    w.npc_ships[0].ship->angle = 0.0f;

    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(w.npc_ships[0].target_asteroid, 1);
}

TEST(test_idle_miner_follows_prospect_relay_after_local_depletion) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.asteroids, 0, sizeof(w.asteroids));
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int i = 1; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;
    station_t *home = &w.stations[0];
    ASSERT(test_set_station_finished_units(home, COMMODITY_FERRITE_INGOT, 13));
    npc_ship_t *npc = &w.npc_ships[0];
    npc->ship->mining_level = 0;
    npc->ship->pos = v2_add(home->pos, v2(0, -220));
    npc->ship->vel = v2(0, 0);
    npc->state = NPC_STATE_IDLE;
    npc->state_timer = 0;
    npc->target_asteroid = -1;
    npc_clear_towed_fragment(npc);

    w.asteroids[0] = (asteroid_t){
        .active = true, .tier = ASTEROID_TIER_L, .commodity = COMMODITY_FERRITE_ORE,
        .pos = v2_add(home->pos, v2(1803, 0)), .hp = 90, .max_hp = 90, .radius = 50,
    };
    w.asteroids[1] = (asteroid_t){
        .active = true, .tier = ASTEROID_TIER_M, .commodity = COMMODITY_FERRITE_ORE,
        .pos = v2_add(home->pos, v2(-2672, 0)), .hp = 33, .max_hp = 33, .radius = 22,
    };
    float range = home->signal_range;
    home->signal_range = 2600;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->target_asteroid, -1);
    home->signal_range = range;
    npc->state_timer = 0;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->target_asteroid, 1);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_ASTEROID);
    ASSERT(npc_towed_fragment_index(npc) < 0);
    for (int i = 0; i < 6000 && npc_towed_fragment_index(npc) < 0; i++)
        world_sim_step(&w, SIM_DT);
    ASSERT(npc_towed_fragment_index(npc) >= 0);
}

TEST(test_npc_miner_idles_when_refined_output_is_full) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    for (int i = 1; i < MAX_NPC_SHIPS; i++) w.npc_ships[i].active = false;

    station_t *prospect = &w.stations[0];
    ASSERT(test_set_station_finished_units(prospect,
                                           COMMODITY_FERRITE_INGOT,
                                           (int)MAX_PRODUCT_STOCK));

    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_L;
    w.asteroids[0].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[0].radius = 50.0f;
    w.asteroids[0].hp = 120.0f;
    w.asteroids[0].max_hp = 120.0f;
    w.asteroids[0].pos = v2_add(prospect->pos, v2(700.0f, 0.0f));

    w.asteroids[1].active = true;
    w.asteroids[1].tier = ASTEROID_TIER_S;
    w.asteroids[1].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[1].radius = 24.0f;
    w.asteroids[1].hp = 1.0f;
    w.asteroids[1].max_hp = 1.0f;
    w.asteroids[1].pos = v2_add(prospect->pos, v2(300.0f, 0.0f));

    w.npc_ships[0].active = true;
    w.npc_ships[0].role = NPC_ROLE_MINER;
    w.npc_ships[0].ship->hull_class = HULL_CLASS_NPC_MINER;
    w.npc_ships[0].home_station = 0;
    w.npc_ships[0].state = NPC_STATE_DOCKED;
    w.npc_ships[0].state_timer = 0.0f;
    w.npc_ships[0].target_asteroid = -1;
    npc_clear_towed_fragment(&w.npc_ships[0]);
    w.npc_ships[0].ship->pos = prospect->pos;
    w.npc_ships[0].ship->vel = v2(0.0f, 0.0f);
    w.npc_ships[0].ship->angle = 0.0f;

    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(w.npc_ships[0].target_asteroid, -1);
    ASSERT_EQ_INT(npc_towed_fragment_index(&w.npc_ships[0]), -1);
    ASSERT_EQ_INT(w.npc_ships[0].state, NPC_STATE_IDLE);
}

TEST(test_field_respawn_starts_beyond_signal_edge) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;

    w.field_spawn_timer = FIELD_ASTEROID_RESPAWN_DELAY;
    world_sim_step(&w, SIM_DT);

    int spawned = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (w.asteroids[i].active) {
            spawned = i;
            break;
        }
    }
    ASSERT(spawned >= 0);

    const asteroid_t *a = &w.asteroids[spawned];
    /* Belt-based spawning: asteroid should be within signal range and at a
     * position with nonzero belt density. Ore type matches belt geography. */
    ASSERT(signal_strength_at(&w, a->pos) >= 0.0f);
    /* Verify it spawned near a station (within signal range) */
    bool near_station = false;
    for (int s = 0; s < MAX_STATIONS; s++) {
        if (!station_provides_signal(&w.stations[s])) continue;
        float d = sqrtf(v2_dist_sq(a->pos, w.stations[s].pos));
        if (d <= w.stations[s].signal_range) { near_station = true; break; }
    }
    ASSERT(near_station);

    /* Chunk-based terrain: asteroids spawn stationary (vel ~0).
     * Gravity/physics will give them velocity over time. */
    ASSERT(v2_len(a->vel) < 50.0f); /* not launched at high speed */

    world_sim_step(&w, SIM_DT);
    ASSERT(w.asteroids[spawned].active);
}

TEST(test_asteroids_drift_toward_lower_signal_band) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    for (int s = 1; s < MAX_STATIONS; s++) w.stations[s].signal_range = 0.0f;
    rebuild_signal_chain(&w);

    asteroid_t *a = &w.asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_XL;
    a->radius = 60.0f;
    a->hp = 150.0f;
    a->max_hp = 150.0f;
    a->pos = v2_add(w.stations[0].pos, v2(7000.0f, 0.0f));
    a->vel = v2(0.0f, 0.0f);

    vec2 start_pos = a->pos;
    float start_signal = signal_strength_at(&w, a->pos);
    for (int i = 0; i < 1200; i++) world_sim_step(&w, SIM_DT);

    ASSERT(a->active);
    ASSERT(v2_dist_sq(a->pos, start_pos) > 1.0f);
    ASSERT(signal_strength_at(&w, a->pos) < start_signal);
}

TEST(test_belt_density_varies) {
    belt_field_t bf;
    belt_field_init(&bf, 2037, 50000.0f);
    /* Sample multiple points — should get both zero and nonzero density */
    int zeros = 0, nonzeros = 0;
    for (int i = 0; i < 100; i++) {
        float x = (float)(i * 1000 - 50000);
        float d = belt_density_at(&bf, x, 0.0f);
        if (d < 0.01f) zeros++;
        else nonzeros++;
    }
    ASSERT(zeros > 10);     /* some empty space */
    ASSERT(nonzeros > 10);  /* some belt regions */
}

TEST(test_belt_ore_distribution) {
    belt_field_t bf;
    belt_field_init(&bf, 2037, 50000.0f);
    int fe = 0, cu = 0, cr = 0;
    for (int i = 0; i < 1000; i++) {
        float x = (float)(i * 100 - 50000);
        float y = (float)((i * 73) % 100000 - 50000);
        commodity_t ore = belt_ore_at(&bf, x, y);
        if (ore == COMMODITY_FERRITE_ORE) fe++;
        else if (ore == COMMODITY_CUPRITE_ORE) cu++;
        else if (ore == COMMODITY_CRYSTAL_ORE) cr++;
    }
    /* Target mix ~60/16/24 (Fe/Cu/Cr). Cuprite >0 is load-bearing:
     * laser modules + tractor coils + repair kits all need cuprite
     * ingots. The bounds are loose to absorb tuning drift; tighten
     * them in a follow-up if a real regression slips past. */
    printf("    belt mix: fe=%d cu=%d cr=%d (target ~60/16/24)\n", fe, cu, cr);
    ASSERT(fe > 500);     /* ferrite still dominant */
    ASSERT(cu > 50);      /* cuprite reliably present */
    ASSERT(cu < 250);     /* but still the rarest of three */
    ASSERT(cr > 100);     /* crystal at least mid-share */
    ASSERT(cr < fe);      /* less than ferrite */
    ASSERT(cu < cr);      /* cuprite rarer than crystal */
}

TEST(test_chunk_determinism) {
    /* Same chunk coordinates + seed must produce identical asteroids */
    belt_field_t bf;
    belt_field_init(&bf, 2037, 50000.0f);
    chunk_asteroid_t a[CHUNK_MAX_ASTEROIDS], b[CHUNK_MAX_ASTEROIDS];
    int na = chunk_generate(&bf, 2037, 5, -3, a, CHUNK_MAX_ASTEROIDS);
    int nb = chunk_generate(&bf, 2037, 5, -3, b, CHUNK_MAX_ASTEROIDS);
    ASSERT_EQ_INT(na, nb);
    for (int i = 0; i < na; i++) {
        ASSERT_EQ_FLOAT(a[i].pos.x, b[i].pos.x, 0.001f);
        ASSERT_EQ_FLOAT(a[i].pos.y, b[i].pos.y, 0.001f);
        ASSERT_EQ_INT((int)a[i].tier, (int)b[i].tier);
        ASSERT_EQ_INT((int)a[i].commodity, (int)b[i].commodity);
        ASSERT_EQ_FLOAT(a[i].radius, b[i].radius, 0.001f);
        ASSERT_EQ_FLOAT(a[i].hp, b[i].hp, 0.001f);
    }
}

static void test_reload_belt_view(world_t *w) {
    memset(w->asteroids, 0, sizeof(w->asteroids));
    memset(w->asteroid_origin, 0, sizeof(w->asteroid_origin));
    server_player_t *sp = &w->players[0];
    player_init_ship(sp, w);
    sp->connected = true;
    sp->session_ready = true;
    sp->ship->pos = v2(1000, -800);
    w->field_spawn_timer = 1e6f;
    maintain_asteroid_field(w, SIM_DT);
}

TEST(test_chunk_revisit_and_restart_use_belt_seed) {
    WORLD_HEAP w = calloc(1, sizeof(*w));
    WORLD_HEAP loaded = calloc(1, sizeof(*loaded));
    ASSERT(w && loaded);
    w->rng = 4242;
    world_reset(w);
    test_reload_belt_view(w);
    enum { SAMPLE = 32 };
    asteroid_t initial[SAMPLE];
    memcpy(initial, w->asteroids, sizeof(initial));
    ASSERT(initial[SAMPLE - 1].active);
    uint32_t before = w->rng;
    ASSERT(spawn_scaffold(w, MODULE_SIGNAL_RELAY, v2(0, 0), -1) >= 0);
    ASSERT(w->rng != before);
    ASSERT(world_save_legacy_v88_for_test(w, TMP("terrain88.sav")));
    world_reset(loaded);
    ASSERT(world_load(loaded, TMP("terrain88.sav")));
    ASSERT(loaded->rng == w->rng);
    ASSERT(loaded->belt_seed == w->belt_seed);
    for (int pass = 0; pass < 2; pass++) {
        world_t *view = pass == 0 ? w : loaded;
        test_reload_belt_view(view);
        for (int i = 0; i < SAMPLE; i++) {
            const asteroid_t *rock = &view->asteroids[i];
            ASSERT(rock->active);
            ASSERT(memcmp(rock->rock_pub, initial[i].rock_pub, 32) == 0);
            ASSERT_EQ_FLOAT(rock->pos.x, initial[i].pos.x, 0.001f);
            ASSERT_EQ_FLOAT(rock->pos.y, initial[i].pos.y, 0.001f);
            ASSERT_EQ_INT(rock->tier, initial[i].tier);
            ASSERT_EQ_INT(rock->commodity, initial[i].commodity);
            ASSERT_EQ_FLOAT(rock->radius, initial[i].radius, 0.001f);
        }
    }
    remove(TMP("terrain88.sav"));
}

TEST(test_chunk_different_coords_differ) {
    belt_field_t bf;
    belt_field_init(&bf, 2037, 50000.0f);
    chunk_asteroid_t a[CHUNK_MAX_ASTEROIDS], b[CHUNK_MAX_ASTEROIDS];
    int na = 0, nb = 0;
    for (int cx = -5; cx < 5 && na == 0; cx++)
        na = chunk_generate(&bf, 2037, cx, 0, a, CHUNK_MAX_ASTEROIDS);
    for (int cx = 10; cx < 20 && nb == 0; cx++)
        nb = chunk_generate(&bf, 2037, cx, 3, b, CHUNK_MAX_ASTEROIDS);
    if (na > 0 && nb > 0) {
        ASSERT(fabsf(a[0].pos.x - b[0].pos.x) > 1.0f ||
               fabsf(a[0].pos.y - b[0].pos.y) > 1.0f);
    }
}

TEST(test_chunk_respects_belt_density) {
    /* Chunks at belt density > 0 should produce asteroids */
    belt_field_t bf;
    belt_field_init(&bf, 2037, 50000.0f);
    /* Station 0 is at (0, -2400). Belt density should be nonzero nearby. */
    chunk_asteroid_t out[CHUNK_MAX_ASTEROIDS];
    int total = 0;
    for (int cx = -10; cx < 10; cx++)
        for (int cy = -16; cy < -4; cy++)
            total += chunk_generate(&bf, 2037, cx, cy, out, CHUNK_MAX_ASTEROIDS);
    ASSERT(total > 0); /* at least some asteroids near the belt */
}

/* #294 slice 2 regression: an NPC in MINING state that is shoved past
 * MINING_RANGE used to keep firing its beam across the map (no exit
 * condition + center-distance entry test). After the unification, the
 * shared sim_mining_beam_step refuses fire at long range, and the NPC
 * MINING state drops back to TRAVEL when out of MINING_RANGE. */
TEST(test_npc_mining_drops_state_when_far_from_target) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w->npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w->asteroids[i].active = false;

    npc_ship_t *npc = &w->npc_ships[0];
    npc->active = true;
    npc->role = NPC_ROLE_MINER;
    npc->state = NPC_STATE_MINING;
    npc->home_station = 0;
    npc->target_asteroid = 0;
    npc->ship->hull_class = HULL_CLASS_MINER;
    npc->ship->hull = 100.0f;
    npc->ship->pos = v2(0.0f, 0.0f);
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = 0.0f;

    asteroid_t *a = &w->asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_M;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->radius = 30.0f;
    a->hp = 40.0f;
    a->max_hp = 40.0f;
    a->pos = v2(800.0f, 0.0f); /* well outside MINING_RANGE (170u) */

    float hp_before = a->hp;
    for (int i = 0; i < 60; i++) world_sim_step(w, 1.0f / 120.0f);

    ASSERT_EQ_FLOAT(a->hp, hp_before, 0.001f);
    ASSERT(npc->state != NPC_STATE_MINING);
}

TEST(test_mining_beam_step_rejects_target_beyond_surface_range) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w->asteroids[i].active = false;

    asteroid_t *a = &w->asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_M;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->radius = 30.0f;
    a->hp = 40.0f;
    a->max_hp = 40.0f;
    a->pos = v2(MINING_RANGE + a->radius + 5.0f, 0.0f);

    mining_beam_t mb = sim_mining_beam_step(w, v2(0.0f, 0.0f), v2(1.0f, 0.0f),
        0, 99, 25.0f, 1.0f, -1, 1.0f / 60.0f);

    ASSERT(!mb.hit);
    ASSERT(!mb.fired);
    ASSERT_EQ_FLOAT(a->hp, 40.0f, 0.001f);
    ASSERT_EQ_FLOAT(mb.beam_end.x, MINING_RANGE, 0.001f);
    ASSERT_EQ_FLOAT(mb.beam_end.y, 0.0f, 0.001f);
}

TEST(test_mining_beam_step_rejects_off_axis_target) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w->asteroids[i].active = false;

    asteroid_t *a = &w->asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_M;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->radius = 25.0f;
    a->hp = 40.0f;
    a->max_hp = 40.0f;
    a->pos = v2(80.0f, 70.0f);

    mining_beam_t mb = sim_mining_beam_step(w, v2(0.0f, 0.0f), v2(1.0f, 0.0f),
        0, 99, 25.0f, 1.0f, -1, 1.0f / 60.0f);

    ASSERT(!mb.hit);
    ASSERT(!mb.fired);
    ASSERT_EQ_FLOAT(a->hp, 40.0f, 0.001f);
}

TEST(test_npc_mining_drops_state_when_target_out_of_cone) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w->npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w->asteroids[i].active = false;

    npc_ship_t *npc = &w->npc_ships[0];
    npc->active = true;
    npc->role = NPC_ROLE_MINER;
    npc->state = NPC_STATE_MINING;
    npc->home_station = 0;
    npc->target_asteroid = 0;
    npc->ship->hull_class = HULL_CLASS_MINER;
    npc->ship->hull = 100.0f;
    npc->ship->pos = v2(0.0f, 0.0f);
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = 0.0f;

    asteroid_t *a = &w->asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_M;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->radius = 25.0f;
    a->hp = 40.0f;
    a->max_hp = 40.0f;
    a->pos = v2(0.0f, 90.0f); /* within center range, outside forward ray */

    float hp_before = a->hp;
    world_sim_step(w, 1.0f / 120.0f);

    ASSERT_EQ_FLOAT(a->hp, hp_before, 0.001f);
    ASSERT_EQ_INT(npc->state, NPC_STATE_TRAVEL_TO_ASTEROID);
}

TEST(test_miner_skips_claimed_rock_and_recovers_usable_shard) {
    WORLD_DECL;
    world_reset(&w);
    for (int n = 1; n < MAX_NPC_SHIPS; n++) w.npc_ships[n].active = false;
    memset(w.asteroids, 0, sizeof(w.asteroids));
    memset(w.contracts, 0, sizeof(w.contracts));
    npc_ship_t *npc = &w.npc_ships[0];
    npc->active = true;
    npc->role = NPC_ROLE_MINER;
    npc->home_station = npc->dest_station = 0;
    npc->ship->hull_class = HULL_CLASS_NPC_MINER;
    npc->ship->hull = 100;
    npc->ship->pos = v2_add(w.stations[0].pos, v2(900, 900));
    npc->ship->vel = v2(0, 0);
    npc->ship->angle = 0;
    npc->state = NPC_STATE_DOCKED;
    npc->state_timer = 0;
    npc->target_asteroid = -1;
    npc_clear_towed_fragment(npc);
    rebuild_characters_from_npcs(&w);
    int far_slot = MAX_ASTEROIDS - 1;
    w.asteroids[0] = (asteroid_t){
        .active = true, .tier = ASTEROID_TIER_M, .commodity = COMMODITY_FERRITE_ORE,
        .radius = 25, .pos = v2_add(npc->ship->pos, v2(140, 0)), .hp = 10, .max_hp = 10,
        .rock_pub = {0x33}
    };
    w.asteroids[far_slot] = w.asteroids[0];
    w.asteroids[far_slot].rock_pub[0] = 0x34;
    w.asteroids[far_slot].pos = v2_add(npc->ship->pos, v2(300, 0));
    server_player_t *pilot = &w.players[0];
    pilot->id = 0;
    player_init_ship(pilot, &w);
    actor_principal_t owner;
    ASSERT(test_make_verified_player_principal(pilot, 0x42, &owner));
    contract_t *job = &w.contracts[0];
    *job = (contract_t){.active = true, .action = CONTRACT_FRACTURE, .claimed_by = -1,
                         .target_index = 0, .target_pub = {0x33}};
    ASSERT(contract_ownership_try_claim_player(job, &w, 0));
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->target_asteroid, far_slot);
    ASSERT(contract_ownership_matches_player(job, &w, 0));

    /* A closer shard is already smelting. The miner should bring home
     * a free one immediately instead of failing its first attachment. */
    npc->state = NPC_STATE_MINING;
    npc->ship->angle = 0;
    w.asteroids[far_slot].pos = v2_add(npc->ship->pos, v2(100, 0));
    w.asteroids[far_slot].hp = 0.001f;
    w.asteroids[1] = (asteroid_t){
        .active = true, .tier = ASTEROID_TIER_S, .commodity = COMMODITY_FERRITE_ORE,
        .radius = 10, .pos = v2_add(npc->ship->pos, v2(-40, 0)), .smelt_progress = 0.5f,
    };
    w.asteroids[2] = w.asteroids[1];
    w.asteroids[2].smelt_progress = 0;
    w.asteroids[2].pos = v2_add(npc->ship->pos, v2(-60, 0));
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(npc->state, NPC_STATE_RETURN_TO_STATION);
    ASSERT(npc_towed_fragment_index(npc) >= 2);
    ASSERT(!asteroid_has_tractor(&w.asteroids[1]));
}

TEST(test_npc_miner_does_not_claim_fragment_outside_tractor_range) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w->npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w->asteroids[i].active = false;

    npc_ship_t *npc = &w->npc_ships[0];
    npc->active = true;
    npc->role = NPC_ROLE_MINER;
    npc->state = NPC_STATE_IDLE;
    npc->home_station = 0;
    npc->dest_station = 0;
    npc->state_timer = 0.0f;
    npc->target_asteroid = -1;
    npc_clear_towed_fragment(npc);
    npc->ship->hull_class = HULL_CLASS_MINER;
    npc->ship->hull = 100.0f;
    npc->ship->pos = v2_add(w->stations[0].pos, v2(900.0f, 900.0f));
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = 0.0f;

    asteroid_t *frag = &w->asteroids[0];
    frag->active = true;
    frag->tier = ASTEROID_TIER_S;
    frag->commodity = COMMODITY_FERRITE_ORE;
    frag->radius = 12.0f;
    frag->ore = 1.0f;
    frag->max_ore = 1.0f;
    frag->pos = v2_add(npc->ship->pos, v2(ship_tractor_range(npc->ship) + 80.0f, 0.0f));
    frag->vel = v2(0.0f, 0.0f);

    rebuild_characters_from_npcs(w);
    world_sim_step(w, SIM_DT);

    ASSERT_EQ_INT(npc_towed_fragment_index(npc), -1);
    ASSERT_EQ_FLOAT(frag->vel.x, 0.0f, 0.001f);
    ASSERT_EQ_FLOAT(frag->vel.y, 0.0f, 0.001f);
}

TEST(test_npc_miner_drops_fragment_when_tow_band_snaps) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w->npc_ships[i].active = false;
    for (int i = 0; i < MAX_ASTEROIDS; i++) w->asteroids[i].active = false;

    npc_ship_t *npc = &w->npc_ships[0];
    npc->active = true;
    npc->role = NPC_ROLE_MINER;
    npc->state = NPC_STATE_RETURN_TO_STATION;
    npc->home_station = 0;
    npc->dest_station = 0;
    npc->target_asteroid = -1;
    npc_set_towed_fragment_index(npc, 0);
    npc->ship->hull_class = HULL_CLASS_MINER;
    npc->ship->hull = 100.0f;
    npc->ship->pos = v2_add(w->stations[0].pos, v2(900.0f, 900.0f));
    npc->ship->vel = v2(0.0f, 0.0f);
    npc->ship->angle = 0.0f;

    asteroid_t *frag = &w->asteroids[0];
    frag->active = true;
    frag->tier = ASTEROID_TIER_S;
    frag->commodity = COMMODITY_FERRITE_ORE;
    frag->radius = 12.0f;
    frag->ore = 1.0f;
    frag->max_ore = 1.0f;
    frag->pos = v2_add(npc->ship->pos, v2(ship_tractor_range(npc->ship) * 1.5f + 40.0f, 0.0f));
    frag->vel = v2(0.0f, 0.0f);

    rebuild_characters_from_npcs(w);
    world_sim_step(w, SIM_DT);

    ASSERT_EQ_INT(npc_towed_fragment_index(npc), -1);
    ASSERT_EQ_FLOAT(frag->vel.x, 0.0f, 0.001f);
    ASSERT_EQ_FLOAT(frag->vel.y, 0.0f, 0.001f);
}

void register_world_sim_basic_tests(void) {
    RUN(test_tractor_feedback_mine_range_and_real_pickup);
    RUN(test_tractor_feedback_loose_and_held_cargo);
    RUN(test_tractor_feedback_module_output_uses_received_origin_summary);
    RUN(test_tractor_feedback_cargo_custody_is_separate_from_live_binding);
    RUN(test_tractor_feedback_survives_prediction_counter_reset);
    RUN(test_tractor_feedback_held_and_usable_priority);
    RUN(test_tractor_feedback_scaffold_uses_smaller_pickup_range);
    TEST_SECTION("\nWorld sim tests:\n");
    RUN(test_world_reset_creates_stations);
    RUN(test_world_reset_spawns_asteroids);
    RUN(test_world_reset_spawns_npcs);
    RUN(test_world_reset_ship_assets_back_active_hulls);
    RUN(test_station_hull_inventory_cache_tracks_asset_registry);
    RUN(test_player_init_claims_station_loaner_asset);
    RUN(test_token_only_session_claims_loaner_without_durable_ownership);
    RUN(test_player_init_bound_asset_preserves_custody_station);
    RUN(test_player_init_ignores_foreign_bound_asset);
    RUN(test_player_init_issues_personal_triangle_without_claiming_foreign_hull);
    RUN(test_player_reconnect_transfer_moves_ship_asset_binding);
    RUN(test_ship_asset_sync_rejects_non_world_player_pointer);
    RUN(test_server_player_clear_transient_input_resets_spawn_motion);
    RUN(test_player_release_returns_provisional_loaner_to_storage);
    RUN(test_player_release_stores_owned_hull_for_reclaim);
    RUN(test_player_init_ship_null_context_safe);
    RUN(test_player_respawn_retires_asset_and_claims_loaner);
    RUN(test_player_respawn_without_loaner_waits_for_shipyard_asset);
    RUN(test_crash_respawn_uses_available_station_loaner);
    RUN(test_waiting_player_can_launch_with_another_station_loaner);
    RUN(test_ship_asset_mint_reclaims_destroyed_unreferenced_slots);
    RUN(test_spawn_npc_bootstrap_does_not_queue_shipyard_build);
    RUN(test_npc_asset_claim_requires_controller_registry_slot);
    RUN(test_shipyard_keeps_completed_build_when_asset_registry_full);
    RUN(test_world_reset_prospect_workers_leave_idle);
    RUN(test_neural_worker_refits_only_from_home_credit_and_modules);
    RUN(test_neural_worker_posts_home_refit_import_contract);
    RUN(test_ship_death_drops_cargo_pods);
    RUN(test_held_pickup_leaves_sold_cargo_until_fresh_press);
    RUN(test_towed_cargo_pod_sells_at_matching_intake);
    RUN(test_kepler_ingot_hopper_auto_trades_and_feeds_frame_press);
    RUN(test_towed_shell_pod_keeps_shell_after_intake_custody_sale);
    RUN(test_player_keeps_source_crate_until_explicit_release);
    RUN(test_docked_yard_keeps_paid_frame_tow_for_presentation);
    RUN(test_buy_station_held_pod_transfers_custody_to_ship);
    RUN(test_buy_selected_station_held_pod_transfers_that_pod);
    RUN(test_tractor_pull_auto_buys_station_market_pod_on_exit);
    RUN(test_docked_towed_cargo_pod_stays_parked_at_ship);
    RUN(test_cargo_pods_collide_and_separate);
    RUN(test_station_dock_tractor_spreads_market_pods);
    RUN(test_station_tractor_hold_slots_do_not_shift_when_pod_leaves);
    RUN(test_station_tractor_pool_slots_do_not_alias_after_sixteen_pods);
    RUN(test_interaction_endpoints_follow_live_rotating_module_surface);
    RUN(test_station_tractor_arrival_requires_relative_velocity_capture);
    RUN(test_cargo_tractor_interaction_evicts_fragment_when_buffer_full);
    RUN(test_station_tractor_uses_rotating_anchor_velocity);
    RUN(test_station_dock_tractor_clears_after_pod_moves_out_of_range);
    RUN(test_station_dock_adopts_finished_output_pod_for_market);
    RUN(test_cargo_pod_high_speed_station_impact_destroys_shell);
    RUN(test_cargo_pod_bounces_off_station_corridor_span);
    RUN(test_cargo_pod_bounces_off_outer_ring_module_at_collision_envelope);
    RUN(test_cargo_pod_collision_inherits_rotating_module_velocity);
    RUN(test_cargo_pod_bounces_off_asteroid);
    RUN(test_towed_cargo_pod_bulk_sell_no_longer_uses_dock_custody);
    RUN(test_towed_cargo_pod_row_sell_no_longer_uses_dock_custody);
    RUN(test_manifest_cargo_pod_sale_preserves_exact_units);
    RUN(test_towed_cargo_pod_row_sell_requires_physical_intake_when_hopper_full);
    RUN(test_towed_cargo_pod_intake_handoff_moves_whole_pod_to_hopper);
    RUN(test_occupied_hopper_accepts_towed_and_loose_cargo_within_range);
    RUN(test_occupied_hopper_selection_prefers_less_loaded_then_nearer);
    RUN(test_towed_cargo_pod_intake_full_ledger_is_inert);
    RUN(test_docking_works_while_towing_cargo_pod);
    RUN(test_tow_tap_survives_late_down_and_up_in_one_tick);
    RUN(test_tow_overlap_limits_rock_speed_in_prediction_and_authority);
    RUN(test_tow_overstretch_snaps_before_force_or_release);
    RUN(test_space_release_slingshots_cargo_pod_like_fragment);
    RUN(test_towed_fragment_loads_raw_contract_at_dock);
    RUN(test_claimed_raw_contract_rejects_other_player_fragment_delivery);
    RUN(test_claimed_manifest_contract_rejects_other_player_before_receipt_append);
    RUN(test_hauler_tractor_collects_loose_cargo_and_fragment);
    RUN(test_tender_picks_up_four_pods_and_leaves_the_fifth);
    RUN(test_tow_capacity_counts_pods_against_fragment_pickup);
    RUN(test_tow_capacity_counts_fragments_against_pod_pickup);
    RUN(test_gas_rich_asteroid_emits_gas_pod);
    RUN(test_npc_embedded_towed_fragment_skips_ambient_asteroid_drag);
    RUN(test_hail_responds_while_docked);
    RUN(test_docking_auto_reports_station_balance);
    RUN(test_hail_does_not_spawn_nearest_rock_contract);
    RUN(test_hail_claims_existing_station_work);
    RUN(test_hail_responds_to_station_signal_outside_ship_comm_range);
    RUN(test_hail_responds_at_helios_dock_even_with_short_ship_comm);
    RUN(test_hail_reports_no_station_in_range);
    RUN(test_fly_purchase_grant_is_durable_and_once_only);
    RUN(test_fly_worker_ledger_token_survives_restart_for_rebuild);
    RUN(test_fly_purchase_reserved_hull_survives_full_inventory);
    RUN(test_fly_worker_credits_follow_worker_ledgers);
    RUN(test_dead_neural_worker_auto_respawns);
    RUN(test_hauler_preserves_cargo_identity_in_transit);
    RUN(test_black_market_contract_accepts_npc_module_delivery);
    RUN(test_hauler_docks_when_reaching_station_lane);
    RUN(test_hauler_does_not_dock_from_outer_station_ring);
    RUN(test_legacy_hauler_cargo_unloads_when_manifest_empty);
    RUN(test_station_roster_uses_shipyard_contract_for_resident_worker_hulls);
    RUN(test_frontier_outpost_roster_respects_virtual_logistics_budget);
    RUN(test_player_init_ship_docked);
    RUN(test_world_sim_step_advances_time);
    RUN(test_world_sim_step_moves_ship_with_thrust);
    RUN(test_ship_brake_opposes_velocity_not_facing);
    RUN(test_ship_brake_stops_without_overshoot);
    RUN(test_ship_reverse_requires_reverse_flag);
    RUN(test_world_sim_step_mining_damages_asteroid);
    RUN(test_mining_laser_size_gate_starts_at_m);
    RUN(test_mining_laser_material_gate_requires_upgrades);
    RUN(test_starter_laser_reserve_has_fixed_trusted_origin);
    RUN(test_fresh_world_kepler_starter_laser_refit_bootstrap);
    RUN(test_starter_refit_partial_contributor_cannot_deadlock_fresh_player);
    RUN(test_starter_refit_ledger_full_failure_is_byte_inert);
    RUN(test_starter_refit_mid_batch_chain_failure_rolls_back_and_retries);
    RUN(test_starter_laser_bootstrap_components_are_seed_independent);
    RUN(test_starter_laser_recovery_is_physical_and_never_free);
    RUN(test_world_sim_step_laser_scans_cargo_pod);
    RUN(test_world_sim_step_docking);
    RUN(test_world_sim_step_refinery_hopper_path_retired);
    RUN(test_mining_class_prefix_round_trip);
    RUN(test_refinery_deposits_named_ingot);
    RUN(test_furnace_stops_at_full_rack_and_asks_for_frames);
    RUN(test_furnace_smelting_accepts_beam_corridor_delivery);
    RUN(test_furnace_takes_player_ore_outside_heat_zone_once);
    RUN(test_furnace_casts_signed_billet_without_frame_shell);
    RUN(test_pilot_can_withdraw_hot_fragment_and_resume_heating);
    RUN(test_furnace_smelting_consumes_loose_frame_shell);
    RUN(test_furnace_reuses_only_intact_prospect_reserve_as_packaging);
    RUN(test_furnace_physical_smelt_append_failure_is_inert);
    RUN(test_crystal_requires_two_distinct_furnace_passes);
    RUN(test_neural_bot_contract_logistics_buys_and_delivers_ingot);
    RUN(test_autopilot_toggle_with_towed_pod_plans_logistics_delivery);
    RUN(test_neural_bot_logistics_buys_on_station_credit);
    RUN(test_neural_autopilot_flight_records_decision_reason);
    RUN(test_autopilot_prioritizes_raw_ore_contract_mining_target);
    RUN(test_station_production_ejects_frame_pod);
    RUN(test_station_production_fills_existing_frame_output_pod);
    RUN(test_station_production_consumes_loose_ingot_pod);
    RUN(test_press_takes_hot_billet_over_shared_edge_only);
    RUN(test_frame_press_self_packages_when_frame_shells_are_exhausted);
    RUN(test_frame_press_reuses_its_self_packaged_frame_pod);
    RUN(test_station_physical_stock_counts_payload_and_frame_shell);
    RUN(test_station_physical_craft_append_failure_is_inert);
    RUN(test_kepler_snap_arms_and_ingot_approach);
    RUN(test_frame_press_accepts_player_towed_ingot_pod_at_press);
    RUN(test_kepler_frame_press_consumes_prospect_ingot_pod_after_intake);
    RUN(test_sponsored_kepler_tug_replaces_lost_carrier_across_restart);
    RUN(test_kepler_tug_carries_verified_pod_across_restart);
    RUN(test_kepler_tug_carries_bare_billet_across_restart);
    RUN(test_corridor_hopper_sale_requires_same_frames_at_crossing_and_payment);
    RUN(test_corridor_hopper_sale_rejects_substituted_frame_for_story_credit);
    RUN(test_helios_tug_delivers_verified_frames_across_relay);
    RUN(test_helios_distress_requires_a_real_blocked_freight_run);
    RUN(test_helios_tug_waits_at_prospect_reserve);
    RUN(test_helios_tug_takes_one_spare_frame);
    RUN(test_helios_tug_takes_two_spare_frames);
    RUN(test_helios_tug_flies_both_legs_without_waypoint_teleports);
    RUN(test_frame_press_recovers_unclaimed_verified_ingots);
    RUN(test_station_hopper_accepts_player_towed_ingot_pod);
    RUN(test_frame_press_consumes_dock_held_ingot_pod);
    RUN(test_frame_press_reclaims_dock_held_frame_pod_as_output_crate);
    RUN(test_kepler_frame_press_accepts_player_repositioned_local_frame_crate);
    RUN(test_furnace_accepts_player_towed_frame_shell_pod);
    RUN(test_furnace_accepts_frame_shell_pod_near_smelt_beam);
    RUN(test_frame_shell_pod_targets_furnace_frame_hopper_lane);
    RUN(test_frame_pod_prefers_shipyard_serving_hopper_over_storage_twin);
    RUN(test_furnace_tractor_holds_frame_pod_outside_module);
    RUN(test_station_production_ejects_laser_pod);
    RUN(test_station_production_fills_existing_laser_output_pod);
    RUN(test_engine_fab_consumes_frame_pod_and_both_ingot_pods);
    RUN(test_station_production_without_manifest_inputs_refuses_to_mint);
    RUN(test_world_sim_step_events_emitted);
    RUN(test_miner_and_tug_spawn_clear_of_compact_modules);
    RUN(test_world_sim_step_npc_miners_work);
    RUN(test_embedded_neural_checkpoint_drives_npc_worker);
    RUN(test_holographic_npc_bootstrap_gate_blocks_forward_thrust);
    RUN(test_npc_mining_drops_state_when_far_from_target);
    RUN(test_mining_beam_step_rejects_target_beyond_surface_range);
    RUN(test_mining_beam_step_rejects_off_axis_target);
    RUN(test_npc_mining_drops_state_when_target_out_of_cone);
    RUN(test_miner_skips_claimed_rock_and_recovers_usable_shard);
    RUN(test_npc_miner_does_not_claim_fragment_outside_tractor_range);
    RUN(test_npc_miner_drops_fragment_when_tow_band_snaps);
    RUN(test_world_network_writes_persist);
}

void register_world_sim_scenarios_tests(void) {
    TEST_SECTION("\nSim integration scenarios:\n");
    RUN(test_scenario_full_mining_cycle);
    RUN(test_manifest_conservation_across_transactions);
    RUN(test_scenario_two_players_mining);
    RUN(test_scenario_npc_economy_30_seconds);
    RUN(test_npc_exits_station_with_blocked_rings);
    RUN(test_hauler_exits_non_home_station_before_return);
    RUN(test_miner_inside_station_nav_envelope_routes_to_outer_gap);
    RUN(test_hauler_near_station_does_not_post_distress_contract);
    RUN(test_hauler_distress_requires_sustained_stall);
    RUN(test_miner_clears_prospect_exit_to_reach_asteroid);
    RUN(test_miner_turns_clear_when_blocked_outside_mining_range);
    RUN(test_miner_enters_station_before_smelt_delivery);
    RUN(test_kepler_frame_hauler_reaches_helios_dock);
    RUN(test_autopilot_routes_towed_fragment_to_smelt_even_near_station);
    RUN(test_autopilot_does_not_mix_ore_fragments_while_returning);
    RUN(test_autopilot_smelt_delivery_preempts_repair_dock);
    RUN(test_fragment_smelt_full_stock_still_emits_pod);
    RUN(test_fragment_smelt_at_full_stock_keeps_station_stock_and_emits_pod);
    RUN(test_neural_npc_assignment_preserves_miner_hull_for_hauler_work);
    RUN(test_neural_npc_assignment_keeps_mining_over_weak_haul_offer);
    RUN(test_neural_npc_assignment_uses_hauler_hull_for_scaffold_tow);
    RUN(test_neural_npc_assignment_switches_worker_to_scout_for_fracture_work);
    RUN(test_neural_npc_assignment_repairs_damaged_worker_from_shared_offer);
    RUN(test_neural_npc_assignment_executes_delivery_proof_offer);
    RUN(test_neural_npc_assignment_uses_market_memory_demand);
    RUN(test_hauler_assignment_weights_route_memory);
    RUN(test_hauler_assignment_explains_selected_route_risk_memory);
    RUN(test_risky_hauler_dispatch_emits_escort_route_reputation);
    RUN(test_route_safety_proof_offsets_route_risk_diagnostic);
    RUN(test_hauler_assignment_weights_delivery_receipt_memory);
    RUN(test_hauler_assignment_weights_route_reputation_memory);
    RUN(test_hauler_assignment_weights_station_trust_memory);
    RUN(test_hauler_assignment_weights_supply_memory);
    RUN(test_hauler_uses_remote_supply_memory_for_pickup);
    RUN(test_remote_supply_route_starts_from_current_ship_position);
    RUN(test_failed_remote_pickup_emits_station_risk_memory);
    RUN(test_hauler_assignment_avoids_station_risk_memory);
    RUN(test_hauler_assignment_avoids_destination_station_risk_memory);
    RUN(test_neural_worker_dock_encodes_market_memory_into_hnn);
    RUN(test_neural_worker_transports_market_hnn_between_stations);
    RUN(test_neural_worker_physically_transports_contract_memory_between_stations);
    RUN(test_idle_neural_worker_runs_gossip_courier_trip);
    RUN(test_idle_neural_worker_runs_baseline_gossip_without_contracts);
    RUN(test_neural_worker_runs_gossip_when_ore_target_unavailable);
    RUN(test_neural_worker_market_hnn_pool_decays_under_new_attention);
    RUN(test_neural_worker_market_hnn_pool_decays_when_idle);
    RUN(test_neural_npc_assignment_preserves_hauler_hull_for_ore_work);
    RUN(test_hauler_damage_emits_route_danger_memory);
    RUN(test_route_reputation_reduces_hauler_damage);
    RUN(test_legacy_hauler_brain_mode_upgrades_before_assignment);
    RUN(test_miner_routes_crystal_to_crystal_smelt_endpoint);
    RUN(test_miner_drops_fragment_without_matching_smelt_endpoint);
    RUN(test_scenario_upgrade_requires_products);
    RUN(test_scenario_emergency_recovery);
    RUN(test_scenario_product_cap_pauses_production);
}

void register_world_sim_signal_tests(void) {
    TEST_SECTION("\nSignal range (#82):\n");
    RUN(test_signal_strength_at_station);
    RUN(test_signal_strength_falls_off);
    RUN(test_signal_overlap_boosts_strength);
    RUN(test_sector_one_broken_helios_corridor);
    RUN(test_freeport_dock_beacon_restores_local_control);
    RUN(test_signal_zero_outside_range);
    RUN(test_signal_max_of_stations);
    RUN(test_ship_thrust_scales_with_signal);
    RUN(test_zero_signal_preserves_ship_momentum_without_boundary_pull);
    RUN(test_player_only_prediction_preserves_authoritative_interactions);
    RUN(test_asteroid_outside_signal_despawns);
    RUN(test_npc_miners_avoid_zero_signal_asteroids);
    RUN(test_npc_miner_prefers_starved_ore_over_nearest_compatible_rock);
    RUN(test_idle_miner_follows_prospect_relay_after_local_depletion);
    RUN(test_npc_miner_idles_when_refined_output_is_full);
    RUN(test_field_respawn_starts_beyond_signal_edge);
    RUN(test_asteroids_drift_toward_lower_signal_band);
}

void register_world_sim_belt_tests(void) {
    TEST_SECTION("\nBelt generation:\n");
    RUN(test_belt_density_varies);
    RUN(test_belt_ore_distribution);
}

/* #285 slice 1: count rocks materialized for a chunk after planting a
 * player at the chunk center and forcing a maintenance sweep. */
static int count_rocks_in_chunk(world_t *w, int32_t cx, int32_t cy) {
    int n = 0;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) continue;
        if (!w->asteroid_origin[i].from_chunk) continue;
        if (w->asteroid_origin[i].chunk_x == cx &&
            w->asteroid_origin[i].chunk_y == cy)
            n++;
    }
    return n;
}

/* Permanent terrain: every materialized terrain rock carries a non-
 * zero rock_pub stamped from (belt_seed, cx, cy, slot). */
TEST(test_rock_pub_assigned_at_first_contact) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    w->players[0].connected = true;
    player_init_ship(&w->players[0], w);
    int32_t cx = 4, cy = -2;
    w->players[0].ship->pos = v2(((float)cx + 0.5f) * CHUNK_SIZE,
                                 ((float)cy + 0.5f) * CHUNK_SIZE);
    w->field_spawn_timer = 1e6f;
    maintain_asteroid_field(w, 0.016f);
    int found_with_pub = 0;
    static const uint8_t zero[32] = {0};
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) continue;
        if (!w->asteroid_origin[i].from_chunk) continue;
        if (memcmp(w->asteroids[i].rock_pub, zero, 32) != 0) found_with_pub++;
    }
    /* At least one terrain rock should be in this chunk and stamped. */
    ASSERT(found_with_pub > 0);
}

/* Mining a rock retires its rock_pub forever; revisits skip that slot. */
TEST(test_destroyed_rock_does_not_respawn) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    w->players[0].connected = true;
    player_init_ship(&w->players[0], w);
    int32_t cx = 7, cy = 11;
    w->players[0].ship->pos = v2(((float)cx + 0.5f) * CHUNK_SIZE,
                                 ((float)cy + 0.5f) * CHUNK_SIZE);
    w->field_spawn_timer = 1e6f;
    maintain_asteroid_field(w, 0.016f);
    int initial = count_rocks_in_chunk(w, cx, cy);
    if (initial == 0) {
        /* Belt density may have left this chunk empty; pick another. */
        cx = 9; cy = -3;
        w->players[0].ship->pos = v2(((float)cx + 0.5f) * CHUNK_SIZE,
                                     ((float)cy + 0.5f) * CHUNK_SIZE);
        w->field_spawn_timer = 1e6f;
        maintain_asteroid_field(w, 0.016f);
        initial = count_rocks_in_chunk(w, cx, cy);
    }
    ASSERT(initial > 0);
    /* Pick a terrain rock from the chunk and fracture it directly. */
    int target = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) continue;
        if (!w->asteroid_origin[i].from_chunk) continue;
        if (w->asteroid_origin[i].chunk_x != cx ||
            w->asteroid_origin[i].chunk_y != cy) continue;
        target = i;
        break;
    }
    ASSERT(target >= 0);
    fracture_asteroid(w, target, v2(1.0f, 0.0f), -1);
    ASSERT_EQ_INT(w->destroyed_rock_count, 1);
    /* Push the chunk far out of viewport, sweep to despawn, then come
     * back and re-materialize. The destroyed rock must not return. */
    w->players[0].ship->pos = v2(50000.0f, 50000.0f);
    w->field_spawn_timer = 1e6f;
    maintain_asteroid_field(w, 0.016f);
    /* Clear any non-disturbed leftovers — also wipes fracture children
     * which would otherwise occupy slots. */
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        memset(&w->asteroids[i], 0, sizeof(w->asteroids[i]));
        memset(&w->asteroid_origin[i], 0, sizeof(w->asteroid_origin[i]));
    }
    w->players[0].ship->pos = v2(((float)cx + 0.5f) * CHUNK_SIZE,
                                 ((float)cy + 0.5f) * CHUNK_SIZE);
    w->field_spawn_timer = 1e6f;
    maintain_asteroid_field(w, 0.016f);
    int after = count_rocks_in_chunk(w, cx, cy);
    /* Strictly fewer rocks than the first visit. */
    ASSERT(after < initial);
}

/* Save/load round-trips the destroyed ledger, belt_seed, and per-entry
 * timestamps; ledger stays sorted across the round-trip. */
TEST(test_save_preserves_destroyed_rocks_ledger) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    /* Fabricate two destroyed pubs in sorted order (CD > AB by byte
     * compare) with distinct timestamps so the round-trip can verify
     * both fields. */
    memset(w->destroyed_rocks[0].rock_pub, 0xAB, 32);
    w->destroyed_rocks[0].destroyed_at_ms = 1234;
    memset(w->destroyed_rocks[1].rock_pub, 0xCD, 32);
    w->destroyed_rocks[1].destroyed_at_ms = 5678;
    w->destroyed_rock_count = 2;
    uint32_t expected_seed = w->belt_seed;
    ASSERT(world_save(w, TMP("test_rockpub.sav")));
    WORLD_HEAP loaded = calloc(1, sizeof(world_t));
    ASSERT(world_load(loaded, TMP("test_rockpub.sav")));
    ASSERT_EQ_INT(loaded->destroyed_rock_count, 2);
    ASSERT_EQ_INT(loaded->belt_seed, expected_seed);
    uint8_t want_ab[32]; memset(want_ab, 0xAB, 32);
    uint8_t want_cd[32]; memset(want_cd, 0xCD, 32);
    /* Sorted order survives. */
    ASSERT(memcmp(loaded->destroyed_rocks[0].rock_pub, want_ab, 32) == 0);
    ASSERT(memcmp(loaded->destroyed_rocks[1].rock_pub, want_cd, 32) == 0);
    ASSERT_EQ_INT((int)loaded->destroyed_rocks[0].destroyed_at_ms, 1234);
    ASSERT_EQ_INT((int)loaded->destroyed_rocks[1].destroyed_at_ms, 5678);
    remove(TMP("test_rockpub.sav"));
}

TEST(test_destroyed_rocks_persists_past_legacy_256_cap) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    WORLD_HEAP loaded = calloc(1, sizeof(world_t));
    ASSERT(w && loaded);
    world_reset(w);

    enum { COUNT = 300 };
    ASSERT((int)COUNT < (int)MAX_DESTROYED_ROCKS);
    for (uint16_t i = 0; i < COUNT; i++) {
        memset(w->destroyed_rocks[i].rock_pub, 0, 32);
        w->destroyed_rocks[i].rock_pub[30] = (uint8_t)(i >> 8);
        w->destroyed_rocks[i].rock_pub[31] = (uint8_t)i;
        w->destroyed_rocks[i].destroyed_at_ms = (uint64_t)(100000 + i);
    }
    w->destroyed_rock_count = COUNT;

    ASSERT(world_save(w, TMP("test_rockpub_300.sav")));
    ASSERT(world_load(loaded, TMP("test_rockpub_300.sav")));
    ASSERT_EQ_INT(loaded->destroyed_rock_count, COUNT);
    ASSERT_EQ_INT((int)loaded->destroyed_rocks[299].destroyed_at_ms, 100299);
    ASSERT_EQ_INT(loaded->destroyed_rocks[299].rock_pub[30], 1);
    ASSERT_EQ_INT(loaded->destroyed_rocks[299].rock_pub[31], 43);
    remove(TMP("test_rockpub_300.sav"));
}

TEST(test_destroyed_rocks_insert_past_legacy_256_cap) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    ASSERT(w);
    world_reset(w);
    w->time = 12.345f;

    for (uint16_t i = 0; i < 256; i++) {
        memset(w->destroyed_rocks[i].rock_pub, 0, 32);
        w->destroyed_rocks[i].rock_pub[30] = (uint8_t)(i >> 8);
        w->destroyed_rocks[i].rock_pub[31] = (uint8_t)i;
        w->destroyed_rocks[i].destroyed_at_ms = (uint64_t)i;
    }
    w->destroyed_rock_count = 256;

    int slot = 0;
    memset(&w->asteroids[slot], 0, sizeof(w->asteroids[slot]));
    memset(&w->asteroid_origin[slot], 0, sizeof(w->asteroid_origin[slot]));
    asteroid_t *a = &w->asteroids[slot];
    a->active = true;
    a->tier = ASTEROID_TIER_M;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->ore = 1.0f;
    a->max_ore = 1.0f;
    a->radius = 16.0f;
    a->pos = w->stations[0].pos;
    memset(a->rock_pub, 0, 32);
    a->rock_pub[30] = 1;
    a->rock_pub[31] = 0;

    fracture_asteroid(w, slot, v2(1.0f, 0.0f), -1);
    ASSERT_EQ_INT(w->destroyed_rock_count, 257);
    ASSERT_EQ_INT(w->destroyed_rocks[256].rock_pub[30], 1);
    ASSERT_EQ_INT(w->destroyed_rocks[256].rock_pub[31], 0);
    ASSERT_EQ_INT((int)w->destroyed_rocks[256].destroyed_at_ms, 12345);
}

/* Slice 2 invariant: destroyed_rocks stays sorted ascending by rock_pub
 * across out-of-order inserts. Without this, bsearch breaks. */
TEST(test_destroyed_rocks_stays_sorted_after_inserts) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    world_reset(w);
    int32_t cx = 5, cy = 9;
    w->players[0].connected = true;
    player_init_ship(&w->players[0], w);
    w->players[0].ship->pos = v2(((float)cx + 0.5f) * CHUNK_SIZE,
                                 ((float)cy + 0.5f) * CHUNK_SIZE);
    w->field_spawn_timer = 1e6f;
    maintain_asteroid_field(w, 0.016f);
    /* Fracture a handful of terrain rocks; their rock_pubs are
     * pseudo-random (SHA-256-derived from coords), so insertion
     * order is essentially shuffled. */
    int fractured = 0;
    for (int i = 0; i < MAX_ASTEROIDS && fractured < 5; i++) {
        if (!w->asteroids[i].active) continue;
        if (!w->asteroid_origin[i].from_chunk) continue;
        fracture_asteroid(w, i, v2(1.0f, 0.0f), -1);
        fractured++;
    }
    if (fractured >= 2) {
        for (uint16_t k = 1; k < w->destroyed_rock_count; k++) {
            int cmp = memcmp(w->destroyed_rocks[k - 1].rock_pub,
                             w->destroyed_rocks[k].rock_pub, 32);
            ASSERT(cmp < 0);  /* strictly ascending */
        }
    }
}

void register_world_sim_chunk_tests(void) {
    TEST_SECTION("\nChunk terrain generation:\n");
    RUN(test_chunk_determinism);
    RUN(test_chunk_revisit_and_restart_use_belt_seed);
    RUN(test_chunk_different_coords_differ);
    RUN(test_chunk_respects_belt_density);
    RUN(test_rock_pub_assigned_at_first_contact);
    RUN(test_destroyed_rock_does_not_respawn);
    RUN(test_save_preserves_destroyed_rocks_ledger);
    RUN(test_destroyed_rocks_persists_past_legacy_256_cap);
    RUN(test_destroyed_rocks_insert_past_legacy_256_cap);
    RUN(test_destroyed_rocks_stays_sorted_after_inserts);
}


TEST(test_furnace_stops_at_full_rack_and_asks_for_frames) {
    WORLD_HEAP w = calloc(1, sizeof(world_t));
    ASSERT(w != NULL);
    world_reset(w);
    ASSERT(test_anchor_station_legacy_cargo(w, 0));
    for (int i = 0; i < MAX_NPC_SHIPS; i++) w->npc_ships[i].active = false;
    player_init_ship(&w->players[0], w);
    actor_principal_t verified_actor = actor_principal_none();
    ASSERT(test_make_verified_player_principal(
        &w->players[0], 0x42, &verified_actor));
    w->players[0].docked = false;
    /* Force a furnace at station 0 — already exists by default in
     * world_reset, but assert. */
    bool has_furnace = false;
    int furnace_idx = -1;
    for (int m = 0; m < w->stations[0].module_count; m++) {
        if (w->stations[0].modules[m].type == MODULE_FURNACE) {
            has_furnace = true;
            furnace_idx = m;
        }
    }
    ASSERT(has_furnace);

    /* Stop ring motion. Then mirror the smelt code's silo pick — the
     * closest module on an adjacent ring to the furnace, with current
     * ring offsets baked in. With Prospect's full hopper ring on
     * ring 2, several hoppers are within range; whichever is closest
     * becomes the silo end of the smelt beam. */
    for (int arm = 0; arm < MAX_ARMS; arm++) {
        w->stations[0].arm_speed[arm] = 0.0f;
        w->stations[0].arm_rotation[arm] = 0.0f;
    }
    vec2 furnace_pos = module_world_pos_ring(&w->stations[0],
        w->stations[0].modules[furnace_idx].ring, w->stations[0].modules[furnace_idx].slot);
    int silo_idx = -1;
    {
        int fr = w->stations[0].modules[furnace_idx].ring;
        float best_d = 1e18f;
        int adj_rings[] = { fr + 1, fr - 1 };
        for (int ri = 0; ri < 2; ri++) {
            int adj = adj_rings[ri];
            if (adj < 1 || adj > STATION_NUM_RINGS) continue;
            for (int m2 = 0; m2 < w->stations[0].module_count; m2++) {
                if (w->stations[0].modules[m2].ring != adj) continue;
                vec2 mp2 = module_world_pos_ring(&w->stations[0], adj,
                                                  w->stations[0].modules[m2].slot);
                float dd = v2_dist_sq(furnace_pos, mp2);
                if (dd < best_d) { best_d = dd; silo_idx = m2; }
            }
        }
    }
    ASSERT(silo_idx >= 0);
    vec2 midpoint = station_smelt_cradle(&w->stations[0], furnace_idx, silo_idx);


    /* Keep casting after shell exhaustion until every rack slot is occupied. */
    int smelted = 0;
    bool refused = false;
    for (int round = 0; round < 40 && !refused; round++) {
    /* Spawn an S-tier ferrite fragment on the smelt midpoint, with an
         * arbitrary fracture_seed. */
        int slot = -1;
        for (int i = 0; i < MAX_ASTEROIDS; i++) {
            if (!w->asteroids[i].active) { slot = i; break; }
        }
        ASSERT(slot >= 0);
        asteroid_t *a = &w->asteroids[slot];
        memset(a, 0, sizeof(*a));
        a->active = true;
        a->tier = ASTEROID_TIER_S;
        a->commodity = COMMODITY_FERRITE_ORE;
        a->ore = 10.0f;
        a->max_ore = 10.0f;
        a->radius = 6.0f;
        a->fracture_child = true;
        /* Seed values intentionally varied so the roll lands somewhere. */
        for (int i = 0; i < 32; i++) a->fracture_seed[i] = (uint8_t)(i * 17 + 3);
        a->grade = (uint8_t)MINING_GRADE_RATI;
        a->pos = midpoint;
        a->vel = v2(0, 0);
        a->last_fractured_by = 0;
        a->last_towed_by = 0;
        memcpy(a->last_towed_token, w->players[0].session_token,
               sizeof(a->last_towed_token));
        memcpy(a->last_fractured_token, w->players[0].session_token,
               sizeof(a->last_fractured_token));
        a->net_dirty = true;
        w->players[0].ship->pos = v2_add(midpoint, v2(100.0f, 0.0f));
        w->players[0].ship->vel = v2(0.0f, 0.0f);
        a->fracture_seed[0] = (uint8_t)round;
        a->fracture_seed[1] = (uint8_t)(round >> 8);
        for (int i = 0; i < 600 && w->asteroids[slot].active; i++)
            world_sim_step(w, 1.0f / 120.0f);
        if (w->asteroids[slot].active) {
            /* No room for another batch. Leave the fragment untouched. */
            ASSERT_EQ_FLOAT(w->asteroids[slot].smelt_progress, 0.0f, 0.0001f);
            refused = true;
        } else {
            smelted++;
        }
    }
    int for_sale = 0;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        int owner, m;
        if (pod->active && pod->commodity == COMMODITY_FERRITE_INGOT &&
            cargo_pod_module_tractor_indices(pod, &owner, &m) && owner == 0 &&
            w->stations[0].modules[m].type == MODULE_DOCK) {
            ASSERT(!cargo_pod_hot_billet(pod, w->time));
            for_sale++;
        }
    }
    ASSERT_EQ_INT(for_sale, 1);
    ASSERT_EQ_INT(smelted - for_sale, (int)module_buffer_capacity(MODULE_FURNACE));
    ASSERT(refused);

    /* Out of frames, the refinery asks for them. */
    bool frame_contract = false;
    for (int i = 0; i < 240 && !frame_contract; i++) {
        world_sim_step(w, 1.0f / 120.0f);
        for (int k = 0; k < MAX_CONTRACTS; k++) {
            const contract_t *c = &w->contracts[k];
            if (c->active && c->action == CONTRACT_TRACTOR &&
                c->station_index == 0 && c->commodity == COMMODITY_FRAME)
                frame_contract = true;
        }
    }
    ASSERT(frame_contract);
}

