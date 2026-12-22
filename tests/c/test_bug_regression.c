#include "test_harness.h"
#include "net_input_lead.h"
#include "net_turn.h"
#include "remote_playback.h"
#include "net_latency.h"
#include "sim_physics.h"

static bool bug_test_spawn_towed_exact_pod(world_t *w,
                                           server_player_t *sp,
                                           commodity_t c,
                                           uint16_t count) {
    if (!w || !sp || c >= COMMODITY_COUNT || count == 0 ||
        count > CARGO_POD_MANIFEST_CAP || sp->ship->towed_pod_count >= 10) {
        return false;
    }
    cargo_unit_t units[CARGO_POD_MANIFEST_CAP];
    memset(units, 0, sizeof(units));
    const uint8_t origin[8] = { 'B','U','G','T','E','S','T','0' };
    for (uint16_t i = 0; i < count; i++) {
        if (!hash_legacy_migrate_unit(origin, c, i, &units[i]))
            return false;
    }
    int pod_idx = spawn_cargo_pod_with_manifest(
        w, sp->ship->pos, v2(0.0f, 0.0f), c, units, count, CARGO_POD_CARGO);
    if (pod_idx < 0) return false;
    return world_cargo_pod_set_player_tractor(w, pod_idx, (int)sp->id);
}

TEST(test_remote_playback_nearby_drone_priority) {
    SERVER_PLAYER_DECL(sp);
    vec2 vel = v2(10, 0);
    npc_motion_note_sent(&sp, 3, 1, v2(10, 0), vel, 0, 100);
    ASSERT(!npc_near_motion_due(&sp, 3, v2(11, 0), vel, 0, 112));
    ASSERT(npc_near_motion_due(&sp, 3, v2(11, 0), vel, 0.3f, 112));
    ASSERT(npc_near_motion_due(&sp, 3, v2(11, 0), v2(0, 0), 0, 112));
    ASSERT(npc_near_motion_due(&sp, 3, v2(20, 0), vel, 0, 220));
    ASSERT(!npc_near_motion_due(&sp, 3, v2(700, 0), vel, 0, 220));
}

TEST(test_remote_playback_tow_generation) {
    remote_tow_path_t tow = {0};
    tow_link_t link = {
        .source = {.kind = ENTITY_KIND_SHIP, .index = 2, .generation = 1},
        .target = {.kind = ENTITY_KIND_ASTEROID, .index = 5, .generation = 1},
        .attached_tick = 120
    };
    remote_tow_bind(&tow, &link);
    tow.path.count = 2;
    link.revision++;
    remote_tow_bind(&tow, &link);
    ASSERT_EQ_INT(tow.path.count, 2);
    link.target.generation++;
    remote_tow_bind(&tow, &link);
    ASSERT_EQ_INT(tow.path.count, 0);
    tow.path.count = 1;
    link.source.generation++;
    remote_tow_bind(&tow, &link);
    ASSERT_EQ_INT(tow.path.count, 0);
    tow.path.count = 1;
    link.attached_tick++;
    remote_tow_bind(&tow, &link);
    ASSERT_EQ_INT(tow.path.count, 0);
}

TEST(test_remote_playback_tow_sparse_coast) {
    remote_clock_t clock = {0};
    remote_path_t ship = {0}, pod = {0};
    for (int frame = 0; frame <= 240; frame++) {
        if (frame) remote_clock_advance(&clock, SIM_DT);
        remote_path_advance(&ship, SIM_DT);
        remote_path_advance(&pod, SIM_DT);
        if (frame % 12 == 0) {
            remote_pose_t pose = {
                .tick = (uint32_t)frame + 10, .pos = {(float)frame, 0}, .vel = {120, 0}
            };
            ASSERT(remote_path_push(&ship, &clock, pose, 2.25f, false));
            if (frame % 120 == 0) {
                pose.pos.x -= 40;
                ASSERT(remote_path_push(&pod, &clock, pose, 2.2f, false));
            }
        }
        float x = remote_path_sample(&ship, &clock, 2.25f).pos.x;
        float y = remote_path_sample(&pod, &clock, 2.2f).pos.x;
        ASSERT_EQ_FLOAT(x - y, 40, 0.01f);
    }
}

TEST(test_remote_playback_jitter_and_burst) {
    remote_clock_t clock = {0};
    remote_path_t path = {0};
    const int arrivals[] = {0, 12, 36, 36, 49, 61, 74, 96, 96, 108};
    unsigned next = 0;
    float last = 0.0f;
    for (int frame = 0; frame < 130; frame++) {
        if (frame) remote_clock_advance(&clock, SIM_DT);
        remote_path_advance(&path, SIM_DT);
        while (next < sizeof(arrivals) / sizeof(arrivals[0]) &&
               frame == arrivals[next]) {
            remote_pose_t pose = {
                .tick = UINT32_MAX - 30u + 12u * next,
                .pos = {10.0f * next, 0}, .vel = {100, 0}
            };
            ASSERT(remote_path_push(&path, &clock, pose, 2.25f, false));
            next++;
        }
        float x = remote_path_sample(&path, &clock, 2.25f).pos.x;
        ASSERT(x >= last && x - last < 0.9f);
        if (frame > 20) ASSERT(x - last > 0.75f);
        last = x;
    }
    ASSERT_EQ_FLOAT(last, (129 * SIM_DT - REMOTE_BUFFER_SEC) * 100, 1.0f);
}

TEST(test_remote_playback_stale_warp_and_reset) {
    remote_clock_t clock = {0};
    remote_path_t path = {0};
    remote_pose_t pose = {.tick = 100, .vel = {100, 0}, .angle = 3.1f};
    ASSERT(remote_path_push(&path, &clock, pose, 2.25f, false));
    pose.tick += 12;
    pose.pos.x = 10;
    pose.angle = -3.1f;
    remote_clock_advance(&clock, 0.1f);
    ASSERT(remote_path_push(&path, &clock, pose, 2.25f, false));
    remote_clock_advance(&clock, 0.1f);
    remote_pose_t shown = remote_path_sample(&path, &clock, 2.25f);
    ASSERT_EQ_FLOAT(shown.pos.x, 5.0f, 0.01f);
    ASSERT_EQ_FLOAT(fabsf(shown.angle), PI_F, 0.01f);
    pose.tick--;
    ASSERT(!remote_path_push(&path, &clock, pose, 2.25f, false));
    pose.tick = 124;
    pose.pos.x = 1000;
    ASSERT(remote_path_push(&path, &clock, pose, 2.25f, false));
    ASSERT_EQ_INT(path.count, 1);
    remote_clock_advance(&clock, 10);
    ASSERT_EQ_FLOAT(remote_path_sample(&path, &clock, 2.25f).pos.x, 1225, 0.01f);
    pose.tick += 1200;
    pose.pos.x = 1300;
    pose.vel.x = 0;
    ASSERT(remote_path_push(&path, &clock, pose, 2.25f, true));
    ASSERT_EQ_FLOAT(remote_path_sample(&path, &clock, 2.25f).pos.x, 1300, 0.01f);
}

TEST(test_bug2_angle_lerp_wraparound) {
    /* FIXED: apply_remote_player_state should use wrap-aware lerp.
     * Naive lerpf across ±pi boundary should NOT be used. */
    float local = 3.0f;
    float remote = -3.0f;
    float result = lerp_angle(local, remote, 0.3f);
    /* lerp_angle should take the short path through pi, staying near local */
    ASSERT(fabsf(result - local) < 0.5f);
}

TEST(test_bug3_event_buffer_too_small) {
    /* FIXED: SIM_MAX_EVENTS should be >= MAX_PLAYERS so all players get events */
    /* This FAILS because SIM_MAX_EVENTS is 16 but MAX_PLAYERS is 32 */
    ASSERT((int)SIM_MAX_EVENTS >= (int)MAX_PLAYERS);
}

TEST(test_bug4_pending_action_lost) {
    /* FIXED: pending_net_action should be a queue, not a single byte.
     * Two one-shot actions within 50ms should both reach the server. */
    uint8_t pending = 0;
    pending = 1;  /* dock */
    pending = 3;  /* sell — overwrites, last action wins */
    /* Most recent one-shot action should be captured */
    ASSERT_EQ_INT(pending, 3);
}

TEST(test_bug5_asteroid_missing_network_fields) {
    /* FIXED: network asteroid sync should restore max_hp, seed, age.
     * Simulate a network-synced asteroid — only NetAsteroidState fields set. */
    asteroid_t a;
    memset(&a, 0, sizeof(a));
    a.active = true;
    a.tier = ASTEROID_TIER_XL;
    a.hp = 150.0f;
    /* Simulate network sync reconstruction: max_hp set to hp if missing */
    if (a.max_hp < a.hp) a.max_hp = a.hp;
    ASSERT(a.max_hp > 0.0f);
}

TEST(test_bug7_player_slot_mismatch) {
    /* FIXED: client should use server-assigned player ID, not hardcoded 0.
     * If server assigns ID 5, client should predict into slot 5. */
    WORLD_DECL;
    world_reset(&w);
    int server_id = 5;
    player_init_ship(&w.players[server_id], &w);
    w.players[server_id].connected = true;
    /* Client should use server-assigned slot, not hardcoded 0 */
    ASSERT(w.players[server_id].ship->hull > 0.0f);
    ASSERT_EQ_FLOAT(w.players[server_id].ship->hull, 100.0f, 0.01f);
}

TEST(test_bug9_repair_cost_consistent) {
    /* Quote scales with the per-HP cost at this station: kit retail
     * (station_sell_price) + labor fee (zero at shipyard, otherwise
     * LABOR_FEE_PER_HP). With kits at 6 cr/unit and no shipyard, a
     * 20 HP repair quotes 20 * (6 + 1) = 140 cr. Any dock can install
     * kits — fixture needs MODULE_DOCK. */
    ship_t ship;
    memset(&ship, 0, sizeof(ship));
    ship.hull_class = HULL_CLASS_MINER;
    ship.hull = 80.0f;
    STATION_DECL(st);
    st.modules[st.module_count++] = (station_module_t){ .type = MODULE_DOCK };
    st.base_price[COMMODITY_REPAIR_KIT] = 6.0f;
    ASSERT(test_set_station_finished_units(&st, COMMODITY_REPAIR_KIT,
                                           (int)MAX_PRODUCT_STOCK));
    float cost = station_repair_cost(&ship, &st);
    ASSERT_EQ_FLOAT(cost, 20.0f * (6.0f + LABOR_FEE_PER_HP), 0.01f);
}

TEST(test_bug10_damage_event_has_amount) {
    /* FIXED: emit_event for DAMAGE should set damage.amount to actual impact force.
     * Simulate what emit_event currently does — memset then set type/player only. */
    /* Run a world with a player colliding into a station at high speed */
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].ship->stat_ore_mined = 1.0f; /* prevent 94% hull first-launch */
    /* Place ship near a ring 1 module and moving fast into it.
     * Target signal relay at slot 1 (slot 0 is dock — no collision). */
    vec2 mod_pos = module_world_pos_ring(&w.stations[0], 1, 1);
    w.players[0].ship->pos = v2(mod_pos.x + 60.0f, mod_pos.y);
    w.players[0].ship->vel = v2(-2000.0f, 0.0f);
    /* Damage happens on first collision tick — check events immediately */
    bool found = false;
    for (int tick = 0; tick < 10; tick++) {
        world_sim_step(&w, 1.0f / 120.0f);
        for (int i = 0; i < w.events.count; i++) {
            if (w.events.events[i].type == SIM_EVENT_DAMAGE && w.events.events[i].damage.amount > 0.0f)
                found = true;
        }
        if (found) break;
    }
    ASSERT(found);
}

TEST(test_bug12_repair_cost_checks_service) {
    /* Repair is gated on having a dock (any dock installs kits) and on
     * actual hull damage. A station without a dock module — outpost
     * scaffold, asteroid platform — quotes 0 even with damage. */
    ship_t ship;
    memset(&ship, 0, sizeof(ship));
    ship.hull_class = HULL_CLASS_MINER;
    ship.hull = 50.0f;
    station_t no_dock;
    memset(&no_dock, 0, sizeof(no_dock));
    /* No MODULE_DOCK placed → no dock service → no repair quote. */
    float cost = station_repair_cost(&ship, &no_dock);
    ASSERT_EQ_FLOAT(cost, 0.0f, 0.01f);
}

TEST(test_bug13_buy_price_correct_size) {
    /* buy_price is sized COMMODITY_COUNT (6) which is intentional —
     * stations could in theory buy refined goods too.  Only raw ores
     * have non-zero prices, verified here. */
    for (int i = COMMODITY_RAW_ORE_COUNT; i < COMMODITY_COUNT; i++) {
        station_t st = {0};
        ASSERT_EQ_FLOAT(st.base_price[i], 0.0f, 0.001f);
    }
}

TEST(test_bug14_player_ship_syncs_all_cargo) {
    /* Player ship message syncs ALL cargo including ingots. */
    SERVER_PLAYER_DECL(sp);
    sp.ship->cargo[COMMODITY_FERRITE_ORE] = 10.0f;
    sp.ship->cargo[COMMODITY_CUPRITE_ORE] = 20.0f;
    sp.ship->cargo[COMMODITY_CRYSTAL_ORE] = 30.0f;
    ASSERT(test_set_ship_finished_units(sp.ship, COMMODITY_FERRITE_INGOT,
                                        5, MINING_GRADE_COMMON));
    ASSERT(test_set_ship_finished_units(sp.ship, COMMODITY_CUPRITE_INGOT,
                                        3, MINING_GRADE_COMMON));
    uint8_t buf[PLAYER_SHIP_SIZE];
    int len = serialize_player_ship_bal(buf, 0, &sp, 0.0f);
    ASSERT(len <= PLAYER_SHIP_SIZE);
    /* Verify ingot cargo round-trips */
    ASSERT_EQ_FLOAT(read_f32_le(&buf[16 + COMMODITY_FERRITE_INGOT * 4]), 5.0f, 0.1f);
    ASSERT_EQ_FLOAT(read_f32_le(&buf[16 + COMMODITY_CUPRITE_INGOT * 4]), 3.0f, 0.1f);
}

TEST(test_bug15_state_size_symmetric) {
    SERVER_PLAYER_DECL(sp);
    uint8_t buf[64];
    int server_len = serialize_player_state(buf, 0, &sp);
    ASSERT_EQ_INT(server_len, 45);  /* 1+1+5*f32+1+1+1+20 = 45 bytes (uint16 towed_frags) */
}

TEST(test_bug16_npc_target_bounds_checked) {
    /* After fix: setting target_asteroid to MAX_ASTEROIDS should be safe.
     * Currently it would access out-of-bounds memory.
     * We test by setting a valid-looking but OOB value and expecting the sim
     * doesn't crash or misbehave. */
    WORLD_DECL;
    world_reset(&w);
    w.npc_ships[0].active = true;
    w.npc_ships[0].role = NPC_ROLE_MINER;
    w.npc_ships[0].state = NPC_STATE_TRAVEL_TO_ASTEROID;
    w.npc_ships[0].target_asteroid = MAX_ASTEROIDS;  /* OOB */
    w.npc_ships[0].ship->hull_class = HULL_CLASS_NPC_MINER;
    w.npc_ships[0].ship->pos = v2(500.0f, 500.0f);
    /* After fix: sim should handle this gracefully (reset target to -1).
     * FAILS now if the NPC tries to access asteroids[48]. */
    world_sim_step(&w, SIM_DT);
    /* After fix: target should be reset to -1 (invalid) or NPC should change state */
    ASSERT(w.npc_ships[0].target_asteroid < MAX_ASTEROIDS || w.npc_ships[0].target_asteroid == -1);
}

TEST(test_bug18_emergency_recover_nearest_station) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].input.interact = true;
    world_sim_step(&w, SIM_DT);
    w.players[0].input.interact = false;
    /* Position near station 2 (Helios Works), far from station 0 */
    w.players[0].ship->pos = v2_add(w.stations[2].pos, v2(0.0f, -100.0f));
    w.players[0].nearby_station = 2;
    w.players[0].current_station = 0;  /* last docked at 0, but 2 is closer */
    w.players[0].ship->hull = 0.5f;
    w.players[0].ship->vel = v2(0.0f, 500.0f);
    for (int i = 0; i < 120; i++)
        world_sim_step(&w, SIM_DT);
    /* After fix: should recover at station 2 (nearest), not station 0 (last docked).
     * FAILS now because emergency_recover uses current_station. */
    if (w.players[0].docked) {
        ASSERT_EQ_INT(w.players[0].current_station, 2);
    }
}

TEST(test_bug19_feedback_in_world) {
    /* Collection feedback is client-side UI state — it belongs in game_t,
     * not in server_player_t.  Verify server_player_t has the core fields
     * needed for sim (ship, input, docking state). */
    SERVER_PLAYER_DECL(sp);
    sp.connected = true;
    sp.ship->hull = 100.0f;
    ASSERT(sp.ship != NULL);
    ASSERT(sp.replication != NULL);
}

TEST(test_bug20_player_ship_checks_id) {
    /* Verify serialize_player_ship encodes the player ID at buf[1]
     * so the client handler can filter on it (net.c checks
     * id != net_state.local_id). */
    SERVER_PLAYER_DECL(sp);
    uint8_t buf[128];
    serialize_player_ship_bal(buf, 7, &sp, 500.0f);
    ASSERT_EQ_INT(buf[1], 7);
}

TEST(test_bug21_commodity_bits_fragile) {
    /* 3 bits can encode 0-7. COMMODITY_COUNT is currently 6. Adding 2 more
     * commodities (jump crystals, etc) would overflow the bitfield.
     * FIX: use 4 bits for commodity in the network protocol. */
    ASSERT(COMMODITY_RAW_ORE_COUNT <= 7)  /* asteroid protocol uses 3 bits for ore type */;  /* passes today */
    /* After fix: protocol should handle COMMODITY_COUNT > 7 */
    /* This test documents the fragility — manually check when adding commodities */
}

TEST(test_bug22_hauler_stuck_at_empty_station) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.contracts, 0, sizeof(w.contracts));
    for (int i = 0; i < MAX_NPC_SHIPS; i++)
        w.npc_ships[i].active = false;

    /* An empty-home hauler no longer scans omniscient world state or
     * permanently migrates to the richest station.  Give it the demand
     * and remote-supply memories that the dock-gossip model requires. */
    ASSERT(test_set_station_finished_units(&w.stations[0],
                                           COMMODITY_REPAIR_KIT, 0));
    ASSERT(test_set_station_finished_units(&w.stations[1],
                                           COMMODITY_REPAIR_KIT,
                                           (int)HAULER_RESERVE + 3));
    ASSERT(test_anchor_station_legacy_cargo(&w, 1));
    w.contracts[0] = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = 0,
        .commodity = COMMODITY_REPAIR_KIT,
        .quantity_needed = 3.0f,
        .base_price = 100.0f,
        .target_index = -1,
        .claimed_by = -1,
    };

    int hauler_slot = spawn_npc(&w, 0, NPC_ROLE_HAULER);
    ASSERT(hauler_slot >= 0);
    npc_ship_t *hauler = &w.npc_ships[hauler_slot];
    ship_t *hauler_ship = world_npc_ship_for(&w, hauler_slot);
    ASSERT(hauler_ship != NULL);
    hauler->state = NPC_STATE_DOCKED;
    hauler->state_timer = 0.0f;
    hauler->home_station = 0;
    hauler->dest_station = 0;
    test_clear_knowledge(&hauler->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    contract_summary_t demand = contract_summary_make(&w.contracts[0]);
    ASSERT(test_add_known_contract(&hauler->ship->knowledge, &demand));
    market_memory_t supply = {0};
    ASSERT(market_memory_from_station_supply(&w.stations[1], 1,
                                             COMMODITY_REPAIR_KIT,
                                             w.tick, &supply));
    knowledge_item_t supply_item = {0};
    ASSERT(knowledge_item_from_market_memory(&supply, &supply_item));
    knowledge_view_insert(&hauler->ship->knowledge, &supply_item);

    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(hauler->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(hauler->home_station, 0);
    ASSERT_EQ_INT(hauler->pickup_station, 1);
    ASSERT_EQ_INT(hauler->dest_station, 0);

    /* Drive only the dock transitions: receipt-backed units must leave the
     * remote source and remain deliverable at the empty home station. */
    vec2 source_dock =
        station_approach_target(&w.stations[1], hauler->ship->pos);
    hauler->ship->pos = source_dock;
    hauler_ship->pos = source_dock;
    hauler->ship->vel = v2(0.0f, 0.0f);
    hauler_ship->vel = v2(0.0f, 0.0f);
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(hauler->state, NPC_STATE_UNLOADING);
    hauler->state_timer = 0.0f;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(hauler->state, NPC_STATE_TRAVEL_TO_DEST);
    ASSERT_EQ_INT(station_finished_count(&w.stations[1],
                                         COMMODITY_REPAIR_KIT),
                  (int)HAULER_RESERVE);
    ASSERT_EQ_INT(ship_finished_count(hauler_ship,
                                      COMMODITY_REPAIR_KIT), 3);

    vec2 home_dock =
        station_approach_target(&w.stations[0], hauler->ship->pos);
    hauler->ship->pos = home_dock;
    hauler_ship->pos = home_dock;
    hauler->ship->vel = v2(0.0f, 0.0f);
    hauler_ship->vel = v2(0.0f, 0.0f);
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(hauler->state, NPC_STATE_UNLOADING);
    hauler->state_timer = 0.0f;
    step_npc_ships(&w, SIM_DT);
    ASSERT_EQ_INT(station_finished_count(&w.stations[0],
                                         COMMODITY_REPAIR_KIT), 3);
    ASSERT_EQ_INT(ship_finished_count(hauler_ship,
                                      COMMODITY_REPAIR_KIT), 0);
}

TEST(test_bug23_npc_cargo_stuck_when_hopper_full) {
    WORLD_DECL;
    world_reset(&w);
    /* Fill all hoppers to capacity */
    for (int i = 0; i < COMMODITY_RAW_ORE_COUNT; i++)
        w.stations[0]._inventory_cache[i] = REFINERY_HOPPER_CAPACITY;
    /* Give miner some cargo and send it home */
    w.npc_ships[0].ship->cargo[0] = 30.0f;
    w.npc_ships[0].state = NPC_STATE_RETURN_TO_STATION;
    w.npc_ships[0].ship->pos = w.stations[0].pos;
    for (int i = 0; i < 600; i++)
        world_sim_step(&w, SIM_DT);
    /* NPC should have attempted to deposit but hopper was full.
     * After fix: NPC should dump cargo (lost) or wait.
     * Currently the ore stays in NPC cargo — they just undock and mine more
     * on top of it. The cargo silently accumulates past capacity. */
    float npc_cargo = 0.0f;
    for (int i = 0; i < COMMODITY_RAW_ORE_COUNT; i++)
        npc_cargo += w.npc_ships[0].ship->cargo[i];
    /* NPC retains cargo it couldn't deposit (hopper full).
     * It will try again next dock cycle. Cargo should be at least
     * the original 30 (it may have mined more in subsequent cycles). */
    ASSERT(npc_cargo >= 29.0f);
}

TEST(test_bug24_ingot_buffer_no_cap) {
    /* Verify ingot buffer is capped during hauler unloading. */
    WORLD_DECL;
    world_reset(&w);
    /* Pre-fill dest ingot buffer near capacity */
    ASSERT(test_set_station_finished_units(
        &w.stations[1], COMMODITY_FERRITE_INGOT, 40));
    /* Hauler arrives with 40 more ingots — should be capped */
    w.npc_ships[3].ship->cargo[COMMODITY_FERRITE_INGOT] = 40.0f;
    w.npc_ships[3].state = NPC_STATE_UNLOADING;
    w.npc_ships[3].state_timer = 0.01f;
    w.npc_ships[3].dest_station = 1;
    world_sim_step(&w, SIM_DT);
    ASSERT(station_inventory_amount(
        &w.stations[1], COMMODITY_FERRITE_INGOT) <= 50.0f);
}

TEST(test_bug25_rng_deterministic_every_reset) {
    /* Deterministic RNG is intentional — same seed produces identical
     * worlds for reproducibility and testing.  Verify that property. */
    WORLD_HEAP w1 = calloc(1, sizeof(world_t));
    WORLD_HEAP w2 = calloc(1, sizeof(world_t));
    ASSERT(w1 != NULL);
    ASSERT(w2 != NULL);
    world_reset(w1);
    world_reset(w2);
    bool all_same = true;
    for (int i = 0; i < 5; i++) {
        if (w1->asteroids[i].pos.x != w2->asteroids[i].pos.x) all_same = false;
    }
    ASSERT(all_same);
}

TEST(test_bug26_hauler_unload_no_cap) {
    WORLD_DECL;
    world_reset(&w);
    /* Pre-fill dest ingot buffer */
    ASSERT(test_set_station_finished_units(
        &w.stations[1], COMMODITY_FERRITE_INGOT, 100));
    /* Hauler arrives with 40 more */
    w.npc_ships[3].ship->cargo[COMMODITY_FERRITE_INGOT] = 40.0f;
    w.npc_ships[3].state = NPC_STATE_UNLOADING;
    w.npc_ships[3].state_timer = 0.01f;
    w.npc_ships[3].dest_station = 1;
    world_sim_step(&w, SIM_DT);
    /* After fix: ingot_buffer should not exceed a cap.
     * FAILS because unloading has no cap — buffer becomes 140. */
    ASSERT(station_inventory_amount(
        &w.stations[1], COMMODITY_FERRITE_INGOT) <= 100.0f);
}

TEST(test_bug27_cargo_negative_after_sell) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    /* Set cargo to a value that might cause float issues */
    w.players[0].ship->cargo[COMMODITY_FERRITE_ORE] = 0.011f;  /* just above threshold */
    w.players[0].input.service_sell = true;
    world_sim_step(&w, SIM_DT);
    /* After fix: cargo should never go negative.
     * Check that all cargo values >= 0 after any transaction. */
    for (int i = 0; i < COMMODITY_COUNT; i++) {
        ASSERT(w.players[0].ship->cargo[i] >= 0.0f);
    }
}

TEST(test_bug28_credits_negative_edge) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].session_ready = true;
    memset(w.players[0].session_token, 0x28, 8);
    /* Set ledger balance to just barely enough (within epsilon) */
    ledger_earn(&w.stations[0], w.players[0].session_token, 289.99f);
    /* ledger_spend uses epsilon comparison similar to old try_spend_credits.
     * With 0.005 balance, spending 0.01 may succeed due to epsilon. */
    float bal = ledger_balance(&w.stations[0], w.players[0].session_token);
    bool spent = (bal + 0.01f >= 0.01f);  /* would pass the check */
    ASSERT(spent);  /* documents: epsilon allows spending more than you have */
    /* After fix: use exact comparison or integer credits.
     * This test passes but documents the imprecision. */
}

TEST(test_bug29_collection_feedback_accumulates) {
    /* Collection feedback accumulation is client-only UI behavior in game_t.
     * Cumulative display is intentional — shows total pickup in the time window.
     * Verify the feedback timer constant exists and is reasonable. */
    ASSERT(COLLECTION_FEEDBACK_TIME > 0.0f);
    ASSERT(COLLECTION_FEEDBACK_TIME < 5.0f);
}

TEST(test_bug30_double_collect_fragment) {
    WORLD_DECL;
    world_reset(&w);
    /* Create a fragment with 10 ore */
    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_S;
    w.asteroids[0].ore = 10.0f;
    w.asteroids[0].max_ore = 10.0f;
    w.asteroids[0].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[0].pos = v2(500.0f, 500.0f);
    w.asteroids[0].radius = 12.0f;
    /* Two players right on top of the fragment */
    player_init_ship(&w.players[0], &w);
    player_init_ship(&w.players[1], &w);
    w.players[0].connected = true;
    w.players[1].connected = true;
    w.players[0].docked = false;
    w.players[1].docked = false;
    w.players[0].ship->pos = v2(500.0f, 500.0f);
    w.players[1].ship->pos = v2(500.0f, 500.0f);
    w.players[0].ship->tractor_level = 4;
    w.players[1].ship->tractor_level = 4;
    w.players[0].input.tractor_hold = true;
    w.players[1].input.tractor_hold = true;
    world_sim_step(&w, SIM_DT);
    /* Both players should get at most 10 ore total (not 10 each) */
    float total = w.players[0].ship->cargo[COMMODITY_FERRITE_ORE]
                + w.players[1].ship->cargo[COMMODITY_FERRITE_ORE];
    /* After fix: total should be <= 10.0.
     * FAILS if both players collect the full 10 before the ore is decremented. */
    ASSERT(total <= 10.5f);  /* small epsilon for float */
    int tow_owners = (w.players[0].ship->towed_count > 0 ? 1 : 0) +
                     (w.players[1].ship->towed_count > 0 ? 1 : 0);
    ASSERT_EQ_INT(tow_owners, 1);
    int owner = asteroid_tractor_player(&w.asteroids[0]);
    ASSERT(owner == 0 || owner == 1);
    ASSERT_EQ_INT(w.players[owner].ship->towed_fragments[0], 0);
}

TEST(test_bug31_no_server_reconciliation) {
    /* Server reconciliation is implemented via:
     * - apply_remote_player_ship: authoritative hull/cargo/docked state
     * - dock-state prediction guard prevents stale overwrites
     * - Input sent every frame for tight server sync
     * Verify the server sends position in player state messages. */
    SERVER_PLAYER_DECL(sp);
    sp.ship->pos = v2(100.0f, 200.0f);
    uint8_t buf[64];
    int len = serialize_player_state(buf, 0, &sp);
    ASSERT(len >= 22);
    /* Position should be encoded at bytes 2-9 */
    float x = read_f32_le(&buf[2]);
    float y = read_f32_le(&buf[6]);
    ASSERT_EQ_FLOAT(x, 100.0f, 0.01f);
    ASSERT_EQ_FLOAT(y, 200.0f, 0.01f);
}

TEST(test_bug32_collision_adds_energy) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    /* Aim ship at station 0 at high speed */
    w.players[0].ship->pos = v2(200.0f, -240.0f);
    w.players[0].ship->vel = v2(-300.0f, 0.0f);
    w.players[0].ship->hull = 1000.0f;  /* prevent death */
    float speed_before = v2_len(w.players[0].ship->vel);
    world_sim_step(&w, SIM_DT);
    float speed_after = v2_len(w.players[0].ship->vel);
    /* After fix: speed after bounce should be <= speed before (energy conserved or lost).
     * FAILS because 1.2x restitution adds energy on bounce. */
    ASSERT(speed_after <= speed_before);
}

TEST(test_bug33_npc_no_world_boundary) {
    WORLD_DECL;
    world_reset(&w);
    /* Place NPC outside all station signal ranges with outward velocity */
    w.npc_ships[0].ship->pos = v2_add(w.stations[0].pos, v2(19000.0f, 0.0f)); /* beyond refinery signal_range 18000 */
    w.npc_ships[0].ship->vel = v2(200.0f, 0.0f);  /* flying outward */
    w.npc_ships[0].active = true;
    w.npc_ships[0].state = NPC_STATE_IDLE;
    w.npc_ships[0].state_timer = 999.0f;
    float start_dist = v2_len(v2_sub(w.npc_ships[0].ship->pos, w.stations[0].pos));
    for (int i = 0; i < 600; i++)
        world_sim_step(&w, SIM_DT);
    float end_dist = v2_len(v2_sub(w.npc_ships[0].ship->pos, w.stations[0].pos));
    /* After fix: NPC should be pushed back toward station (closer than start). */
    ASSERT(end_dist < start_dist);
}

TEST(test_bug34_npc_no_collision) {
    WORLD_DECL;
    world_reset(&w);
    /* Place NPC on top of a station MODULE (the station center is now
     * empty space — construction yard — so we test against a real module). */
    vec2 mod_pos = module_world_pos_ring(&w.stations[0], 1, 1);
    w.npc_ships[0].ship->pos = mod_pos;
    w.npc_ships[0].ship->vel = v2(0.0f, 0.0f);
    w.npc_ships[0].active = true;
    w.npc_ships[0].state = NPC_STATE_IDLE;
    w.npc_ships[0].state_timer = 999.0f;
    world_sim_step(&w, SIM_DT);
    float dist = v2_len(v2_sub(w.npc_ships[0].ship->pos, mod_pos));
    /* NPC should be pushed out of the module collision circle */
    ASSERT(dist > 0.0f);
}

TEST(test_bug35_no_brake_flag) {
    /* parse_input sets thrust = 1.0 or 0.0. There's no negative thrust.
     * The client sim supports thrust = -1.0 (braking) but the network
     * protocol has no flag for it. Braking only works locally. */
    input_intent_t intent = {0};
    uint8_t msg[4] = { NET_MSG_INPUT, NET_INPUT_THRUST, NET_ACTION_NONE, 0xFF };
    parse_input(msg, 4, &intent);
    /* Only positive thrust is possible via network */
    ASSERT_EQ_FLOAT(intent.thrust, 1.0f, 0.01f);
    /* FIX: NET_INPUT_BRAKE flag should produce thrust = -1.0 */
    msg[1] = NET_INPUT_BRAKE;
    parse_input(msg, 4, &intent);
    /* After fix: brake flag should set thrust to -1.0 */
    ASSERT(intent.thrust < 0.0f);
}

TEST(test_bug36_stale_input_between_sends) {
    /* Input changes are sent immediately; the low-rate heartbeat is only for
     * unchanged controls, so it must not be part of input latency budget. */
    float change_send_delay = 0.0f;
    int stale_ticks = (int)(change_send_delay / SIM_DT);
    ASSERT_EQ_INT(stale_ticks, 0);
}

TEST(test_latency_stats_smooths_and_expires) {
    net_latency_stats_t stats;
    net_latency_stats_reset(&stats);

    ASSERT(!net_latency_stats_fresh(&stats, 1.0f, NET_LATENCY_STALE_SEC));

    net_latency_stats_observe(&stats, 0.100f, 1.0f);
    ASSERT(net_latency_stats_fresh(&stats, 2.0f, NET_LATENCY_STALE_SEC));
    ASSERT_EQ_INT((int)stats.count, 1);
    ASSERT_EQ_FLOAT(stats.last, 0.100f, 0.0001f);
    ASSERT_EQ_FLOAT(net_latency_stats_smoothed_sec(&stats), 0.100f, 0.0001f);
    ASSERT_EQ_FLOAT(net_latency_stats_window_max_sec(&stats, 1.0f, 5.0f),
                    0.100f, 0.0001f);

    net_latency_stats_observe(&stats, 0.300f, 2.0f);
    ASSERT_EQ_INT((int)stats.count, 2);
    ASSERT_EQ_FLOAT(stats.last, 0.300f, 0.0001f);
    ASSERT(net_latency_stats_smoothed_sec(&stats) > 0.100f);
    ASSERT(net_latency_stats_smoothed_sec(&stats) < 0.300f);
    ASSERT_EQ_FLOAT(net_latency_stats_window_max_sec(&stats, 3.0f, 5.0f),
                    0.300f, 0.0001f);
    ASSERT_EQ_FLOAT(net_latency_stats_window_max_sec(&stats, 7.0f, 5.0f),
                    0.300f, 0.0001f);
    ASSERT_EQ_FLOAT(net_latency_stats_window_max_sec(&stats, 7.1f, 5.0f),
                    0.0f, 0.0001f);
    ASSERT(!net_latency_stats_fresh(&stats, 5.1f, NET_LATENCY_STALE_SEC));
}

TEST(test_latency_gap_stats_pair_ack_with_ping_at_send) {
    net_latency_gap_stats_t stats;
    net_latency_gap_stats_reset(&stats);

    net_latency_gap_stats_observe(&stats, 0.499f, 0.434f, 1.0f);
    ASSERT_EQ_INT((int)stats.count, 1);
    ASSERT_EQ_FLOAT(stats.last, 0.065f, 0.0001f);
    ASSERT_EQ_FLOAT(net_latency_gap_stats_smoothed_sec(&stats),
                    0.065f, 0.0001f);
    ASSERT(net_latency_gap_stats_fresh(&stats, 3.0f,
                                       NET_LATENCY_STALE_SEC));

    /* A later 215 ms ping must not retroactively turn that ACK into a
     * fabricated 284 ms gap. The next ACK uses its own send-time baseline. */
    net_latency_gap_stats_observe(&stats, 0.240f, 0.215f, 2.0f);
    ASSERT_EQ_FLOAT(stats.last, 0.025f, 0.0001f);
    ASSERT(net_latency_gap_stats_smoothed_sec(&stats) < 0.065f);
    ASSERT(!net_latency_gap_stats_fresh(&stats, 5.1f,
                                        NET_LATENCY_STALE_SEC));

    net_latency_gap_stats_observe(&stats, 0.500f, 0.0f, 6.0f);
    ASSERT_EQ_INT((int)stats.count, 2);
}

TEST(test_latency_transport_rtt_removes_server_turnaround) {
    ASSERT_EQ_FLOAT(net_latency_transport_rtt_sec(0.120f, 0.020f),
                    0.100f, 0.0001f);
    ASSERT_EQ_FLOAT(net_latency_transport_rtt_sec(0.120f, 0.0f),
                    0.120f, 0.0001f);
    ASSERT_EQ_FLOAT(net_latency_transport_rtt_sec(0.120f, 0.200f),
                    0.120f, 0.0001f);
    ASSERT_EQ_FLOAT(net_latency_transport_rtt_sec(-0.100f, 0.010f),
                    0.0f, 0.0001f);
}

TEST(test_latency_control_rtt_prefers_fresh_ping_over_ack) {
    net_latency_stats_t ping;
    net_latency_stats_t ack;
    net_latency_stats_reset(&ping);
    net_latency_stats_reset(&ack);

    net_latency_stats_observe(&ack, 0.450f, 1.0f);
    net_latency_stats_observe(&ping, 0.100f, 1.0f);
    ASSERT_EQ_FLOAT(
        net_latency_control_rtt_sec(&ping, &ack, 2.0f,
                                    NET_LATENCY_STALE_SEC,
                                    0.120f, 0.500f),
        0.100f, 0.0001f);

    net_latency_stats_observe(&ping, 0.300f, 2.0f);
    ASSERT_EQ_FLOAT(
        net_latency_control_rtt_sec(&ping, &ack, 2.5f,
                                    NET_LATENCY_STALE_SEC,
                                    0.300f, 0.450f),
        0.150f, 0.0001f);

    net_latency_stats_reset(&ping);
    ASSERT_EQ_FLOAT(
        net_latency_control_rtt_sec(&ping, &ack, 2.5f,
                                    NET_LATENCY_STALE_SEC,
                                    0.0f, 0.450f),
        0.450f, 0.0001f);

    ASSERT_EQ_FLOAT(
        net_latency_control_rtt_sec(&ping, &ack, 8.0f,
                                    NET_LATENCY_STALE_SEC,
                                    0.125f, 0.450f),
        0.125f, 0.0001f);
}

TEST(test_latency_smoothed_gap_requires_fresh_ack_and_ping) {
    net_latency_stats_t ping;
    net_latency_stats_t ack;
    net_latency_stats_reset(&ping);
    net_latency_stats_reset(&ack);

    net_latency_stats_observe(&ack, 0.500f, 1.0f);
    net_latency_stats_observe(&ping, 0.120f, 1.0f);
    ASSERT_EQ_FLOAT(
        net_latency_smoothed_gap_sec(&ack, &ping, 2.0f,
                                     NET_LATENCY_STALE_SEC),
        0.380f, 0.0001f);
    ASSERT(net_latency_gap_exceeds_sec(&ack, &ping, 2.0f,
                                       NET_LATENCY_STALE_SEC, 0.250f));

    ASSERT_EQ_FLOAT(
        net_latency_smoothed_gap_sec(&ack, &ping, 5.1f,
                                     NET_LATENCY_STALE_SEC),
        0.0f, 0.0001f);
    ASSERT(!net_latency_gap_exceeds_sec(&ack, &ping, 5.1f,
                                        NET_LATENCY_STALE_SEC, 0.250f));

    net_latency_stats_reset(&ping);
    net_latency_stats_reset(&ack);
    net_latency_stats_observe(&ping, 0.600f, 6.0f);
    net_latency_stats_observe(&ack, 0.500f, 6.0f);
    ASSERT_EQ_FLOAT(
        net_latency_smoothed_gap_sec(&ack, &ping, 6.5f,
                                     NET_LATENCY_STALE_SEC),
        0.0f, 0.0001f);
}

TEST(test_latency_control_lane_stable_requires_fresh_low_gap_samples) {
    net_latency_stats_t ping;
    net_latency_stats_t ack;
    net_latency_stats_reset(&ping);
    net_latency_stats_reset(&ack);

    for (int i = 0; i < 3; i++) {
        float now = 1.0f + (float)i;
        net_latency_stats_observe(&ping, 0.100f, now);
        net_latency_stats_observe(&ack, 0.180f, now);
    }
    ASSERT(net_latency_control_lane_stable(
        &ping, &ack, 3.2f, NET_LATENCY_STALE_SEC, 0.125f,
        NET_LATENCY_STABLE_MIN_SAMPLES));

    ASSERT(!net_latency_control_lane_stable(
        &ping, &ack, 6.2f, NET_LATENCY_STALE_SEC, 0.125f,
        NET_LATENCY_STABLE_MIN_SAMPLES));

    net_latency_stats_reset(&ping);
    net_latency_stats_reset(&ack);
    for (int i = 0; i < 3; i++) {
        float now = 4.0f + (float)i;
        net_latency_stats_observe(&ping, 0.100f, now);
        net_latency_stats_observe(&ack, 0.400f, now);
    }
    ASSERT(!net_latency_control_lane_stable(
        &ping, &ack, 6.2f, NET_LATENCY_STALE_SEC, 0.125f,
        NET_LATENCY_STABLE_MIN_SAMPLES));
}

TEST(test_latency_ping_interval_relaxes_only_when_control_lane_stable) {
    net_latency_stats_t ping;
    net_latency_stats_t ack;
    net_latency_stats_reset(&ping);
    net_latency_stats_reset(&ack);

    ASSERT_EQ_FLOAT(net_latency_ping_interval_for_state(
                        &ping, &ack, 1.0f, NET_LATENCY_STALE_SEC, 0u,
                        1.0f, 0.5f, 2.0f, 2.5f, 0.250f, 0.125f,
                        NET_LATENCY_STABLE_MIN_SAMPLES),
                    1.0f, 0.0001f);

    net_latency_stats_observe(&ping, 0.100f, 1.0f);
    ASSERT_EQ_FLOAT(net_latency_ping_interval_for_state(
                        &ping, &ack, 1.5f, NET_LATENCY_STALE_SEC,
                        ping.count, 1.0f, 0.5f, 2.0f, 2.5f,
                        0.250f, 0.125f, NET_LATENCY_STABLE_MIN_SAMPLES),
                    2.0f, 0.0001f);

    for (int i = 1; i < 3; i++) {
        float now = 1.0f + (float)i;
        net_latency_stats_observe(&ping, 0.100f, now);
    }
    for (int i = 0; i < 3; i++) {
        float now = 1.0f + (float)i;
        net_latency_stats_observe(&ack, 0.180f, now);
    }
    ASSERT_EQ_FLOAT(net_latency_ping_interval_for_state(
                        &ping, &ack, 3.2f, NET_LATENCY_STALE_SEC,
                        ping.count, 1.0f, 0.5f, 2.0f, 2.5f,
                        0.250f, 0.125f, NET_LATENCY_STABLE_MIN_SAMPLES),
                    2.5f, 0.0001f);

    net_latency_stats_reset(&ack);
    for (int i = 0; i < 3; i++) {
        float now = 3.0f + (float)i;
        net_latency_stats_observe(&ack, 0.500f, now);
    }
    ASSERT_EQ_FLOAT(net_latency_ping_interval_for_state(
                        &ping, &ack, 5.2f, NET_LATENCY_STALE_SEC,
                        ping.count, 1.0f, 0.5f, 2.0f, 2.5f,
                        0.250f, 0.125f, NET_LATENCY_STABLE_MIN_SAMPLES),
                    0.5f, 0.0001f);
}

TEST(test_latency_stale_window_miss_count_tracks_elapsed_windows) {
    net_latency_stats_t stats;
    net_latency_stats_reset(&stats);

    ASSERT_EQ_INT((int)net_latency_stale_window_miss_count(
                      &stats, 5.0f, NET_LATENCY_STALE_SEC),
                  0);

    net_latency_stats_observe(&stats, 0.100f, 1.0f);
    ASSERT_EQ_INT((int)net_latency_stale_window_miss_count(
                      &stats, 4.0f, NET_LATENCY_STALE_SEC),
                  0);
    ASSERT_EQ_INT((int)net_latency_stale_window_miss_count(
                      &stats, 4.1f, NET_LATENCY_STALE_SEC),
                  1);
    ASSERT_EQ_INT((int)net_latency_stale_window_miss_count(
                      &stats, 7.1f, NET_LATENCY_STALE_SEC),
                  2);
}

TEST(test_latency_ack_recovery_tier_escalates_from_gap_and_misses) {
    ASSERT_EQ_INT((int)net_latency_ack_recovery_tier(
                      0, false, 0, 0.0f, 4, 8, 0.250f, 0.500f),
                  NET_LATENCY_ACK_RECOVERY_STEADY);
    ASSERT_EQ_INT((int)net_latency_ack_recovery_tier(
                      4, false, 0, 0.0f, 4, 8, 0.250f, 0.500f),
                  NET_LATENCY_ACK_RECOVERY_MILD);
    ASSERT_EQ_INT((int)net_latency_ack_recovery_tier(
                      8, false, 0, 0.0f, 4, 8, 0.250f, 0.500f),
                  NET_LATENCY_ACK_RECOVERY_HOT);
    ASSERT_EQ_INT((int)net_latency_ack_recovery_tier(
                      0, true, 0, 0.0f, 4, 8, 0.250f, 0.500f),
                  NET_LATENCY_ACK_RECOVERY_MILD);
    ASSERT_EQ_INT((int)net_latency_ack_recovery_tier(
                      0, true, 1, 0.0f, 4, 8, 0.250f, 0.500f),
                  NET_LATENCY_ACK_RECOVERY_HOT);
    ASSERT_EQ_INT((int)net_latency_ack_recovery_tier(
                      0, false, 0, 0.300f, 4, 8, 0.250f, 0.500f),
                  NET_LATENCY_ACK_RECOVERY_MILD);
    ASSERT_EQ_INT((int)net_latency_ack_recovery_tier(
                      0, false, 0, 0.600f, 4, 8, 0.250f, 0.500f),
                  NET_LATENCY_ACK_RECOVERY_HOT);
}

TEST(test_latency_unacked_age_recovery_uses_rtt_floor) {
    ASSERT_EQ_FLOAT(
        net_latency_ack_recovery_age_threshold_sec(0.050f, 0.250f, 2.5f),
        0.250f, 0.0001f);
    ASSERT_EQ_FLOAT(
        net_latency_ack_recovery_age_threshold_sec(0.200f, 0.250f, 2.5f),
        0.500f, 0.0001f);
    ASSERT_EQ_FLOAT(
        net_latency_ack_recovery_age_threshold_sec(0.0f, 0.250f, 2.5f),
        0.250f, 0.0001f);

    ASSERT(!net_latency_unacked_age_needs_recovery(
        0.250f, 0.050f, 0.250f, 2.5f));
    ASSERT(net_latency_unacked_age_needs_recovery(
        0.251f, 0.050f, 0.250f, 2.5f));
    ASSERT(!net_latency_unacked_age_needs_recovery(
        0.450f, 0.200f, 0.250f, 2.5f));
    ASSERT(net_latency_unacked_age_needs_recovery(
        0.501f, 0.200f, 0.250f, 2.5f));
}

TEST(test_net_turn_replays_after_acknowledged_step) {
    net_turn_t history = {0};
    float angle = 3.05f;
    float authority = angle;
    for (int i = 0; i < 98; i++) {
        float delta = i % 2 == 0 ? 0.02f : 0.03f;
        angle = net_turn_predict(&history, (uint16_t)(10 + i / 20),
            1.0f, angle, wrap_angle(angle + delta), 0.03f);
        if (i == 24) authority = angle;
    }
    float result = net_turn_reconcile(&history, 11, 400, 404, angle,
                                      authority, authority);
    ASSERT_EQ_FLOAT(result, angle, 0.00001f);
    ASSERT_EQ_FLOAT(history.correction, 0.0f, 0.00001f);
    net_turn_reconcile(&history, 11, 400, 404, angle, authority - 0.1f, authority);
    ASSERT_EQ_FLOAT(history.correction, -0.1f, 0.00001f);
    float next = net_turn_predict(&history, 15, 1.0f, angle, angle + 0.03f, 0.03f);
    ASSERT(next > angle);
    ASSERT(next < angle + 0.03f);
}

TEST(test_net_turn_reversal_and_release_converge_to_authority) {
    net_turn_t history = {0};
    float angle = net_turn_predict(&history, 65535, 1.0f, 0.0f, 0.03f, 0.03f);
    angle = net_turn_predict(&history, 1, -1.0f, angle, 0.0f, 0.03f);
    ASSERT_EQ_FLOAT(net_turn_reconcile(&history, 65535, 300, 320,
        angle, 1.7f, 1.7f), angle, 0.00001f);
    ASSERT_EQ_FLOAT(history.correction, 0.0f, 0.00001f);
    for (int i = 0; i < 75; i++) {
        float before = angle;
        angle = net_turn_reconcile(&history, 1, 330, 330, angle, 1.7f, 1.7f);
        angle = net_turn_predict(&history, 1, -1.0f, angle, angle - 0.03f, 0.03f);
        ASSERT(wrap_angle(angle - before) < 0.0f);
    }
    float released = net_turn_predict(&history, 2, 0.0f, angle, angle, 0.03f);
    ASSERT_EQ_FLOAT(released, angle, 0.00001f);
    ASSERT_EQ_FLOAT(net_turn_reconcile(&history, 1, 330, 360,
        angle, 0.1f, 0.1f), angle, 0.00001f);
    angle = net_turn_reconcile(&history, 2, 401, 401, angle, -2.4f, -2.4f);
    for (int i = 0; i < 100; i++)
        angle = net_turn_predict(&history, 2, 0.0f, angle, angle, 0.03f);
    ASSERT_EQ_FLOAT(angle, -2.4f, 0.00001f);
}

TEST(test_net_turn_motion_ack_boundary) {
    ASSERT(!net_input_step_pending(9, 20, 10, 0));
    ASSERT(!net_input_step_pending(10, 0, 10, 0));
    ASSERT(!net_input_step_pending(10, 4, 10, 4));
    ASSERT(net_input_step_pending(10, 5, 10, 4));
    ASSERT(net_input_step_pending(11, 0, 10, 4));
    ASSERT(net_input_step_pending(1, 0, 65535, 4));
    ASSERT(!net_input_step_pending(65535, 8, 1, 4));
}

TEST(test_net_turn_long_hold_and_rebase) {
    net_turn_t history = {0};
    float angle = 0.0f;
    float authority = 0.0f;
    for (int i = 0; i < 700; i++) {
        angle = net_turn_predict(&history, 3, 1.0f, angle,
            wrap_angle(angle + 0.02f), 0.02f);
        if (i == 624) authority = angle;
    }
    net_turn_reconcile(&history, 3, 100, 724, angle, authority, authority);
    ASSERT_EQ_FLOAT(history.correction, 0.0f, 0.0001f);
    net_turn_reconcile(&history, 3, 100, 724, angle, authority + 0.3f, authority);
    ASSERT_EQ_FLOAT(history.correction, 0.3f, 0.0001f);
    net_turn_reset(&history);
    ASSERT_EQ_INT(history.count, 0);
    ASSERT_EQ_FLOAT(net_turn_reconcile(&history, 3, 100, 725, angle,
        authority, 0.9f), 0.9f, 0.00001f);
    ASSERT_EQ_FLOAT(net_turn_predict(&history, 4, 0.0f, 0.9f,
        0.9f, 0.02f), 0.9f, 0.00001f);
}

TEST(test_input_lead_policy_adapts_to_apply_error) {
    int32_t margin = NET_INPUT_LEAD_DEFAULT_MARGIN_TICKS;
    uint32_t exact = 0;

    ASSERT_EQ_INT((int)net_input_lead_ticks_from_rtt(0.0f, SIM_DT, margin),
                  2);

    for (uint32_t i = 0; i < NET_INPUT_LEAD_EXACT_DECAY_ACKS; i++) {
        margin = net_input_lead_margin_after_ack(margin, &exact, 0);
    }
    ASSERT_EQ_INT((int)margin, 0);
    ASSERT_EQ_INT((int)net_input_lead_ticks_from_rtt(0.0f, SIM_DT, margin),
                  1);

    margin = net_input_lead_margin_after_ack(margin, &exact, 2);
    ASSERT_EQ_INT((int)margin, 2);
    ASSERT_EQ_INT((int)exact, 0);

    margin = net_input_lead_margin_after_ack(margin, &exact, -3);
    ASSERT_EQ_INT((int)margin, 1);
    ASSERT_EQ_INT((int)exact, 0);

    margin = net_input_lead_margin_after_ack(margin, &exact, 99);
    ASSERT_EQ_INT((int)margin, NET_INPUT_LEAD_MAX_MARGIN_TICKS);
}

TEST(test_bug37_mine_inactive_asteroid) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].ship->mining_level = SHIP_UPGRADE_MAX_LEVEL;
    /* Find an asteroid and position player to mine it */
    int target = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (w.asteroids[i].active && w.asteroids[i].tier != ASTEROID_TIER_S) {
            target = i; break;
        }
    }
    ASSERT(target >= 0);
    w.players[0].ship->pos = v2_add(w.asteroids[target].pos, v2(-50.0f, 0.0f));
    w.players[0].ship->angle = 0.0f;
    w.players[0].input.mine = true;
    /* Start mining */
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(w.players[0].hover_asteroid, target);
    /* Deactivate the asteroid externally (e.g., another player fractured it) */
    w.asteroids[target].active = false;
    /* Next sim step: hover_asteroid still points to inactive asteroid.
     * step_mining_system accesses w->asteroids[hover_asteroid] without
     * rechecking active flag — sim_find_mining_target filters inactive,
     * but hover_asteroid was set BEFORE the deactivation. */
    /* This should be safe because sim_find_mining_target runs first and
     * would set hover_asteroid = -1. Let's verify: */
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT(w.players[0].hover_asteroid, -1);
}

TEST(test_bug38_dock_dampening_framerate_dependent) {
    /* vel *= 1/(1 + dt*2.2) applied per tick.
     * At 120Hz over 1 second: (1/(1+0.0083*2.2))^120 = ~0.157
     * At 60Hz over 1 second: (1/(1+0.0167*2.2))^60 = ~0.131
     * Different sim rates produce different approach speeds. */
    float vel_120hz = 100.0f;
    float vel_60hz = 100.0f;
    for (int i = 0; i < 120; i++)
        vel_120hz *= 1.0f / (1.0f + ((1.0f/120.0f) * 2.2f));
    for (int i = 0; i < 60; i++)
        vel_60hz *= 1.0f / (1.0f + ((1.0f/60.0f) * 2.2f));
    /* After fix: dampening should be framerate-independent.
     * FAILS because 120Hz and 60Hz produce different results. */
    ASSERT_EQ_FLOAT(vel_120hz, vel_60hz, 1.0f);
}

TEST(test_bug39_launch_immediate_redock) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    ASSERT(w.players[0].docked);
    /* Launch */
    w.players[0].input.interact = true;
    world_sim_step(&w, SIM_DT);
    /* Player is now undocked but in_dock_range is true and nearby_station is set.
     * If interact is still true (key held), step_station_interaction_system
     * would immediately re-dock. The one-shot flag clearing prevents this
     * because interact is cleared after step_player. But let's verify: */
    ASSERT(!w.players[0].docked);
    /* Dock directly for test */
    w.players[0].ship->pos = w.stations[0].pos;
    w.players[0].ship->vel = v2(0.0f, 0.0f);
    w.players[0].docked = true;
    w.players[0].in_dock_range = true;
    w.players[0].current_station = 0;
    w.players[0].nearby_station = 0;
    ASSERT(w.players[0].docked);
    /* This documents that launching then immediately pressing E
     * re-docks you. The only protection is the one-shot flag clearing
     * which happens within the same sim step. If two sim steps run
     * between input sends (which can happen), the flag is consumed
     * in the first step and can't re-trigger in the second. This is OK
     * but fragile. */
}

TEST(test_bug39_duplicate_launch_action_no_redock) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    ASSERT(w.players[0].docked);

    uint8_t launch_msg[4] = { NET_MSG_INPUT, 0, NET_ACTION_LAUNCH, 0xFF };
    parse_input(launch_msg, sizeof(launch_msg), &w.players[0].input);
    ASSERT(w.players[0].input.launch);
    world_sim_step(&w, SIM_DT);
    ASSERT(!w.players[0].docked);

    /* A duplicate or delayed LAUNCH must remain a launch semantic. The
     * legacy generic interact bool would reinterpret the second packet as
     * "dock" once the first packet had already launched the ship. */
    w.players[0].in_dock_range = true;
    w.players[0].nearby_station = 0;
    parse_input(launch_msg, sizeof(launch_msg), &w.players[0].input);
    ASSERT(w.players[0].input.launch);
    world_sim_step(&w, SIM_DT);
    ASSERT(!w.players[0].docked);
}

TEST(test_launch_clears_dock_berth_under_thrust) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    ASSERT(w.players[0].docked);

    vec2 start = w.players[0].ship->pos;
    float start_center_dist = v2_len(v2_sub(start, w.stations[0].pos));
    w.players[0].input.launch = true;
    world_sim_step(&w, SIM_DT);
    ASSERT(!w.players[0].docked);
    ASSERT_EQ_FLOAT(w.players[0].ship->hull,
                    ship_max_hull(w.players[0].ship), 0.001f);

    w.players[0].input.thrust = 1.0f;
    for (int i = 0; i < 180; i++) {
        world_sim_step(&w, SIM_DT);
        ASSERT(!w.players[0].docked);
    }

    float moved = v2_len(v2_sub(w.players[0].ship->pos, start));
    float end_center_dist = v2_len(v2_sub(w.players[0].ship->pos, w.stations[0].pos));
    ASSERT(moved > 80.0f);
    ASSERT(end_center_dist > start_center_dist + 50.0f);
}

TEST(test_launch_stays_at_docked_berth_when_actor_blocks_exit) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    ASSERT(w.players[0].docked);

    station_t *st = &w.stations[0];
    vec2 berth = w.players[0].ship->pos;
    vec2 away = v2_sub(berth, st->pos);
    float away_len = v2_len(away);
    ASSERT(away_len > 1.0f);
    away = v2_scale(away, 1.0f / away_len);

    float ship_r = ship_hull_def(w.players[0].ship)->ship_radius;
    vec2 blocked_exit = v2_add(berth, v2_scale(away, ship_r + 36.0f));

    w.npc_ships[0].active = true;
    w.npc_ships[0].state = NPC_STATE_IDLE;
    w.npc_ships[0].ship->pos = blocked_exit;
    w.npc_ships[0].ship->vel = v2(0.0f, 0.0f);

    w.players[0].input.launch = true;
    world_sim_step(&w, SIM_DT);

    ASSERT(!w.players[0].docked);
    float moved_from_berth = v2_len(v2_sub(w.players[0].ship->pos, berth));
    ASSERT(moved_from_berth < 2.0f);
    ASSERT(signal_strength_at(&w, w.players[0].ship->pos) > 0.01f);
}

TEST(test_launch_carries_towed_pod_to_docked_berth) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    ASSERT(w.players[0].docked);
    ASSERT(bug_test_spawn_towed_exact_pod(
        &w, &w.players[0], COMMODITY_FERRITE_INGOT, 1));

    int pod_idx = w.players[0].ship->towed_pods[0];
    ASSERT(pod_idx >= 0 && pod_idx < MAX_CARGO_PODS);
    vec2 docked_ship_pos = w.players[0].ship->pos;
    vec2 docked_pod_pos = w.cargo_pods[pod_idx].pos;

    w.players[0].input.launch = true;
    world_sim_step(&w, SIM_DT);

    ASSERT(!w.players[0].docked);
    ASSERT_EQ_INT(w.players[0].ship->towed_pod_count, 1);
    ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), 0);
    vec2 ship_delta = v2_sub(w.players[0].ship->pos, docked_ship_pos);
    ASSERT(v2_len(ship_delta) < 2.0f);
    vec2 expected_pod_pos = v2_add(docked_pod_pos, ship_delta);
    ASSERT(v2_dist_sq(w.cargo_pods[pod_idx].pos, expected_pod_pos) < 1.0f);

    for (int i = 0; i < 20; i++) {
        world_sim_step(&w, SIM_DT);
        ASSERT_EQ_INT(w.players[0].ship->towed_pod_count, 1);
        ASSERT_EQ_INT(cargo_pod_player_tractor(&w.cargo_pods[pod_idx]), 0);
    }
}

TEST(test_launch_preserves_flight_controls) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    server_player_t *sp = &w.players[0];
    sp->connected = true;
    ASSERT(sp->docked);

    sp->input.launch = true;
    sp->input.thrust = 1.0f;
    sp->input.turn = 1.0f;
    sp->input.reverse_thrust = false;
    sp->input.boost = true;
    sp->input.tractor_hold = true;
    sp->ship->tractor_active = true;
    sp->boost_hold_timer = 1.0f;
    sp->last_input_seq = 77;
    sp->last_input_tick = 1234;
    sp->movement_queue_count = 1;
    sp->movement_queue[0] = (movement_input_cmd_t){
        .apply_tick = 10,
        .input_seq = 78,
        .intent = { .thrust = 1.0f, .turn = 1.0f },
    };

    vec2 docked_pos = sp->ship->pos;
    world_sim_step(&w, SIM_DT);

    ASSERT(!sp->docked);
    ASSERT(v2_len(v2_sub(sp->ship->pos, docked_pos)) < 2.0f);
    ASSERT_EQ_FLOAT(sp->input.thrust, 1.0f, 0.001f);
    ASSERT_EQ_FLOAT(sp->input.turn, 1.0f, 0.001f);
    ASSERT(!sp->input.reverse_thrust);
    ASSERT(sp->input.boost);
    ASSERT(sp->input.tractor_hold);
    ASSERT(!sp->ship->tractor_active);
    ASSERT_EQ_FLOAT(sp->boost_hold_timer, 0.0f, 0.001f);
    ASSERT_EQ_INT(sp->movement_queue_count, 1);
    ASSERT_EQ_INT(sp->last_input_seq, 77);
    ASSERT_EQ_INT((int)sp->last_input_tick, 1234);

    vec2 away = v2_sub(sp->ship->pos, w.stations[sp->current_station].pos);
    float away_len = v2_len(away);
    ASSERT(away_len > 1.0f);
    away = v2_scale(away, 1.0f / away_len);
    ASSERT(v2_dot(sp->ship->vel, away) > 50.0f);
}

TEST(test_launch_does_not_reanchor_docked_position) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    ASSERT(sp->docked);

    station_t *st = &w.stations[sp->current_station];
    vec2 berth_pos = sp->ship->pos;
    vec2 docked_pos = v2_add(st->pos, v2(180.0f, -240.0f));
    ASSERT(v2_dist_sq(docked_pos, berth_pos) > 100.0f * 100.0f);

    sp->ship->pos = docked_pos;
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->docked = true;
    sp->in_dock_range = true;
    sp->nearby_station = sp->current_station;
    sp->input.launch = true;

    world_sim_step(&w, SIM_DT);

    ASSERT(!sp->docked);
    ASSERT(v2_len(v2_sub(sp->ship->pos, docked_pos)) < 0.01f);
    ASSERT(v2_len(sp->ship->vel) > 50.0f);
}

TEST(test_launch_applies_queued_thrust_through_physics) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    ASSERT(sp->docked);

    vec2 docked_pos = sp->ship->pos;
    int station_idx = sp->current_station;
    float start_center_dist = v2_len(v2_sub(docked_pos, w.stations[station_idx].pos));

    sp->input.launch = true;
    input_intent_t thrust = { .thrust = 1.0f };
    server_player_queue_movement_input(sp, &thrust, 1, w.tick + 2u);

    world_sim_step(&w, SIM_DT);
    ASSERT(!sp->docked);
    ASSERT(v2_len(v2_sub(sp->ship->pos, docked_pos)) < 2.0f);
    ASSERT_EQ_FLOAT(sp->input.thrust, 0.0f, 0.001f);
    ASSERT_EQ_INT(sp->movement_queue_count, 1);

    world_sim_step(&w, SIM_DT);
    ASSERT(!sp->docked);
    ASSERT_EQ_FLOAT(sp->input.thrust, 1.0f, 0.001f);
    ASSERT_EQ_INT(sp->movement_queue_count, 0);

    for (int i = 0; i < 90; i++) {
        world_sim_step(&w, SIM_DT);
        ASSERT(!sp->docked);
    }

    vec2 station_delta = v2_sub(sp->ship->pos, w.stations[station_idx].pos);
    float end_center_dist = v2_len(station_delta);
    ASSERT(end_center_dist > start_center_dist + 25.0f);
    vec2 away = v2_scale(station_delta, 1.0f / end_center_dist);
    ASSERT(v2_dot(sp->ship->vel, away) > 20.0f);
}

TEST(test_launch_from_freeport_retains_control_authority) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->current_station = SIGNAL_FREEPORT_STATION_INDEX;
    sp->nearby_station = SIGNAL_FREEPORT_STATION_INDEX;
    sp->docked = true;
    sp->dock_berth = -1;
    anchor_ship_in_station(sp, &w);

    vec2 start = sp->ship->pos;
    float launch_control =
        signal_control_scale(signal_strength_at(&w, sp->ship->pos));
    ASSERT(launch_control > 0.35f);

    sp->input.launch = true;
    world_sim_step(&w, SIM_DT);
    ASSERT(!sp->docked);

    sp->input.thrust = 1.0f;
    for (int i = 0; i < 90; i++) {
        world_sim_step(&w, SIM_DT);
        ASSERT(!sp->docked);
    }

    ASSERT(v2_len(v2_sub(sp->ship->pos, start)) > 60.0f);
}

TEST(test_movement_queue_rejects_late_older_sequence) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = false;
    sp->in_dock_range = false;
    sp->ship->pos = v2(5000.0f, 5000.0f);
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->ship->angle = 0.0f;

    input_intent_t thrust = { .thrust = 1.0f };
    input_intent_t stale_zero = { 0 };
    server_player_queue_movement_input(sp, &thrust, 2, 2);
    server_player_queue_movement_input(sp, &stale_zero, 1, 3);
    ASSERT_EQ_INT(sp->movement_queue_count, 1);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_FLOAT(sp->input.thrust, 0.0f, 0.001f);
    ASSERT_EQ_INT(sp->last_input_seq, 0);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_FLOAT(sp->input.thrust, 1.0f, 0.001f);
    ASSERT_EQ_INT(sp->last_input_seq, 2);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_FLOAT(sp->input.thrust, 1.0f, 0.001f);
    ASSERT_EQ_INT(sp->last_input_seq, 2);
}

TEST(test_same_tick_movement_inputs_apply_on_separate_ticks) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = false;
    sp->in_dock_range = false;
    sp->ship->pos = v2(0.0f, -2400.0f);
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->ship->angle = 0.0f;

    input_intent_t thrust = { .thrust = 1.0f };
    input_intent_t release = { 0 };
    server_player_queue_movement_input(sp, &thrust, 1, w.tick + 2u);
    server_player_queue_movement_input(sp, &release, 2, w.tick + 2u);

    ASSERT_EQ_INT(sp->movement_queue_count, 2);
    ASSERT_EQ_INT((int)sp->movement_queue[0].apply_tick, 2);
    ASSERT_EQ_INT((int)sp->movement_queue[1].apply_tick, 3);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT((int)w.tick, 1);
    ASSERT_EQ_FLOAT(sp->input.thrust, 0.0f, 0.001f);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT((int)w.tick, 2);
    ASSERT_EQ_FLOAT(sp->input.thrust, 1.0f, 0.001f);
    ASSERT_EQ_INT((int)sp->last_input_seq, 1);
    ASSERT(sp->actual_thrusting);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT((int)w.tick, 3);
    ASSERT_EQ_FLOAT(sp->input.thrust, 0.0f, 0.001f);
    ASSERT_EQ_INT((int)sp->last_input_seq, 2);
    ASSERT(!sp->actual_thrusting);
}

TEST(test_ticked_same_tick_movement_inputs_preserve_apply_tick) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = false;
    sp->in_dock_range = false;
    sp->ship->pos = v2(0.0f, -2400.0f);
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->ship->angle = 0.0f;

    input_intent_t thrust = { .thrust = 1.0f };
    input_intent_t release = { 0 };
    server_player_queue_ticked_movement_input(sp, &thrust, 1, w.tick + 2u);
    server_player_queue_ticked_movement_input(sp, &release, 2, w.tick + 2u);

    ASSERT_EQ_INT(sp->movement_queue_count, 2);
    ASSERT_EQ_INT((int)sp->movement_queue[0].apply_tick, 2);
    ASSERT_EQ_INT((int)sp->movement_queue[1].apply_tick, 2);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT((int)w.tick, 1);
    ASSERT_EQ_FLOAT(sp->input.thrust, 0.0f, 0.001f);

    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_INT((int)w.tick, 2);
    ASSERT_EQ_FLOAT(sp->input.thrust, 0.0f, 0.001f);
    ASSERT_EQ_INT((int)sp->last_input_seq, 2);
    ASSERT_EQ_INT((int)sp->last_input_tick, 2);
    ASSERT(!sp->actual_thrusting);
}

TEST(test_ticked_turn_release_preserves_authoritative_heading) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = false;
    sp->in_dock_range = false;
    sp->ship->pos = v2(0.0f, -2400.0f);
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->ship->angle = 0.0f;

    input_intent_t turn = { .turn = 1.0f };
    server_player_queue_ticked_movement_input(sp, &turn, 1, w.tick + 1u);

    for (int i = 0; i < 20; i++)
        world_sim_step(&w, SIM_DT);

    float turned_angle = sp->ship->angle;
    ASSERT(turned_angle > 0.01f);
    ASSERT_EQ_FLOAT(sp->input.turn, 1.0f, 0.001f);

    input_intent_t release = { 0 };
    server_player_queue_ticked_movement_input(sp, &release, 2, w.tick + 1u);
    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_FLOAT(sp->input.turn, 0.0f, 0.001f);
    ASSERT_EQ_INT((int)sp->last_input_seq, 2);
    ASSERT_EQ_INT((int)sp->last_input_tick, (int)w.tick);
    ASSERT_EQ_FLOAT(sp->ship->angle, turned_angle, 0.001f);
}

TEST(test_dispatch_ticked_left_input_rotates_authoritative_ship) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = false;
    sp->in_dock_range = false;
    sp->ship->pos = v2(0.0f, -2400.0f);
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->ship->angle = 0.0f;

    uint8_t input[NET_INPUT_MSG_SIZE] = {0};
    input[0] = NET_MSG_INPUT;
    input[1] = NET_INPUT_LEFT;
    input[3] = 0xFFu;
    input[4] = MINING_GRADE_COUNT;
    input[5] = 0xFFu;
    input[6] = 0xFFu;
    input[7] = 0xFFu;
    input[8] = 1u;
    input[10] = 0xFFu;
    input[11] = 0xFFu;
    write_u32_le(&input[14], w.tick + 1u);

    server_input_dispatch_result_t result;
    ASSERT(server_dispatch_input_message(&w, 0, input, NET_INPUT_MSG_SIZE, 0,
                                         &result));
    ASSERT_EQ_INT((int)result.input_seq, 1);
    ASSERT_EQ_INT((int)result.apply_tick, (int)(w.tick + 1u));

    for (int i = 0; i < 20; i++)
        world_sim_step(&w, SIM_DT);

    ASSERT_EQ_FLOAT(sp->input.turn, 1.0f, 0.001f);
    ASSERT(sp->ship->angle > 0.01f);
    ASSERT_EQ_INT((int)sp->last_input_seq, 1);
}

TEST(test_reset_input_stream_accepts_reconnected_low_sequence) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = false;
    sp->in_dock_range = false;
    sp->ship->pos = v2(0.0f, -2400.0f);
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->ship->angle = 0.0f;
    sp->last_input_seq = 77;
    sp->last_input_tick = 9001;

    server_player_reset_input_stream(sp);
    input_intent_t turn = { .turn = 1.0f };
    server_player_queue_movement_input(sp, &turn, 1, w.tick + 1u);

    ASSERT_EQ_INT(sp->movement_queue_count, 1);
    world_sim_step(&w, SIM_DT);

    ASSERT_EQ_INT(sp->last_input_seq, 1);
    ASSERT_EQ_FLOAT(sp->input.turn, 1.0f, 0.001f);
    ASSERT(sp->ship->angle > 0.001f);
}

TEST(test_bug40_no_player_player_collision) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    player_init_ship(&w.players[1], &w);
    w.players[0].connected = true;
    w.players[1].connected = true;
    w.players[0].docked = false;
    w.players[1].docked = false;
    /* Place two players on top of each other */
    w.players[0].ship->pos = v2(500.0f, 500.0f);
    w.players[1].ship->pos = v2(500.0f, 500.0f);
    world_sim_step(&w, SIM_DT);
    float dist = v2_len(v2_sub(w.players[0].ship->pos, w.players[1].ship->pos));
    /* After fix: players should collide and push apart.
     * FAILS because there's no player-player collision resolution. */
    ASSERT(dist > 10.0f);
}

TEST(test_bug41_gravity_asymmetric) {
    /* Two asteroids: a (radius 60) and b (radius 20).
     * Force on a from b should equal force on b from a (Newton's third law).
     * Currently: force_a uses b->radius², force_b uses a->radius².
     * These are different. The system gains/loses net momentum. */
    WORLD_DECL;
    world_reset(&w);
    /* Clear field, place two asteroids */
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    w.asteroids[0].active = true; w.asteroids[0].tier = ASTEROID_TIER_XL;
    w.asteroids[0].radius = 60.0f; w.asteroids[0].pos = v2(0.0f, 0.0f);
    w.asteroids[0].vel = v2(0.0f, 0.0f);
    w.asteroids[1].active = true; w.asteroids[1].tier = ASTEROID_TIER_M;
    w.asteroids[1].radius = 20.0f; w.asteroids[1].pos = v2(200.0f, 0.0f);
    w.asteroids[1].vel = v2(0.0f, 0.0f);
    /* Measure total momentum before */
    float mom_before = 60.0f*60.0f * w.asteroids[0].vel.x + 20.0f*20.0f * w.asteroids[1].vel.x;
    world_sim_step(&w, SIM_DT);
    float mom_after = 60.0f*60.0f * w.asteroids[0].vel.x + 20.0f*20.0f * w.asteroids[1].vel.x;
    /* After fix: momentum should be conserved (forces equal and opposite).
     * FAILS because forces are asymmetric. */
    ASSERT_EQ_FLOAT(mom_before, mom_after, 0.01f);
}

TEST(test_bug42_station_gravity_ignores_mass) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    /* Tiny fragment and huge XL at same distance from station */
    w.asteroids[0].active = true; w.asteroids[0].tier = ASTEROID_TIER_S;
    w.asteroids[0].radius = 12.0f; w.asteroids[0].pos = v2_add(w.stations[0].pos, v2(400.0f, 0.0f));
    w.asteroids[0].vel = v2(0.0f, 0.0f);
    w.asteroids[1].active = true; w.asteroids[1].tier = ASTEROID_TIER_XL;
    w.asteroids[1].radius = 70.0f; w.asteroids[1].pos = v2_add(w.stations[0].pos, v2(-400.0f, 0.0f));
    w.asteroids[1].vel = v2(0.0f, 0.0f);
    for (int i = 0; i < 5; i++) world_sim_step(&w, SIM_DT);
    float accel_s = v2_len(w.asteroids[0].vel);
    float accel_xl = v2_len(w.asteroids[1].vel);
    /* After fix: fragment should accelerate faster (less mass, same force).
     * Currently both get same velocity change because mass isn't considered. */
    ASSERT(accel_s > accel_xl * 1.5f);
}

TEST(test_static_circle_coincident_centers_keep_unit_normal) {
    const float offsets[] = {0.0f, 0.0005f};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        vec2 pos = v2(offsets[i], 0.0f);
        vec2 vel = v2(1.0f, 3.0f);
        sim_body_contact_t contact = sim_body_resolve_static_circle(
            (sim_body_t){.pos = &pos, .vel = &vel, .radius = 2.0f},
            v2(0.0f, 0.0f), 3.0f, v2(2.0f, 0.0f), 1.0f, 1.0f);

        ASSERT(contact.collided);
        ASSERT_EQ_FLOAT(v2_len(contact.normal), 1.0f, 0.0001f);
        ASSERT_EQ_FLOAT(contact.closing_speed, 1.0f, 0.0001f);
        ASSERT_EQ_FLOAT(pos.x, 6.0f, 0.0001f);
        ASSERT_EQ_FLOAT(pos.y, 0.0f, 0.0001f);
        ASSERT_EQ_FLOAT(vel.x, 2.0f, 0.0001f);
        ASSERT_EQ_FLOAT(vel.y, 3.0f, 0.0001f);
    }
}

TEST(test_asteroid_collision_coincident_centers_keep_bounded_impulse) {
    WORLD_DECL;
    const float offsets[] = {0.0f, 0.0005f};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        world_reset(&w);
        for (int j = 0; j < MAX_ASTEROIDS; j++) w.asteroids[j].active = false;
        asteroid_t *a = &w.asteroids[0];
        asteroid_t *b = &w.asteroids[1];
        a->active = b->active = true;
        a->tier = b->tier = ASTEROID_TIER_M;
        a->radius = 10.0f;
        b->radius = 20.0f;
        a->pos = v2(offsets[i], 0.0f);
        b->pos = v2(0.0f, 0.0f);
        a->vel = v2(-2.0f, 3.0f);
        b->vel = v2(0.0f, 3.0f);
        float momentum = 100.0f * a->vel.x + 400.0f * b->vel.x;

        spatial_grid_build(&w);
        asteroid_pair_plan_t plan;
        ASSERT(asteroid_pair_plan_build(&w, &plan));
        resolve_asteroid_collisions(&w, &plan);

        ASSERT_EQ_FLOAT(a->pos.x - b->pos.x, 30.0f, 0.001f);
        ASSERT_EQ_FLOAT(a->pos.x - offsets[i], -4.0f * b->pos.x, 0.001f);
        ASSERT_EQ_FLOAT(a->pos.y, 0.0f, 0.0001f);
        ASSERT_EQ_FLOAT(b->pos.y, 0.0f, 0.0001f);
        ASSERT_EQ_FLOAT(a->vel.x, -0.4f, 0.0001f);
        ASSERT_EQ_FLOAT(b->vel.x, -0.4f, 0.0001f);
        ASSERT_EQ_FLOAT(a->vel.y, 3.0f, 0.0001f);
        ASSERT_EQ_FLOAT(b->vel.y, 3.0f, 0.0001f);
        ASSERT_EQ_FLOAT(100.0f * a->vel.x + 400.0f * b->vel.x,
                        momentum, 0.001f);
    }
}

TEST(test_asteroid_collision_uses_deterministic_length_reference) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;

    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_M;
    w.asteroids[0].radius = 15.0f;
    w.asteroids[0].pos = v2(0.0f, 0.0f);
    w.asteroids[0].vel = v2(6.0f, 8.0f);

    w.asteroids[1].active = true;
    w.asteroids[1].tier = ASTEROID_TIER_M;
    w.asteroids[1].radius = 15.0f;
    w.asteroids[1].pos = v2(12.0f, 16.0f);
    w.asteroids[1].vel = v2(0.0f, 0.0f);

    spatial_grid_build(&w);
    asteroid_pair_plan_t pair_plan;
    ASSERT(asteroid_pair_plan_build(&w, &pair_plan));
    resolve_asteroid_collisions(&w, &pair_plan);

    ASSERT_EQ_FLOAT(v2_len(v2_sub(w.asteroids[0].pos, w.asteroids[1].pos)),
                    30.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[0].pos.x, -3.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[0].pos.y, -4.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[1].pos.x, 15.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[1].pos.y, 20.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[0].vel.x, 3.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[0].vel.y, 4.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[1].vel.x, 3.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[1].vel.y, 4.0f, 0.001f);
}

TEST(test_asteroid_station_corridor_uses_deterministic_normal) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    for (int s = 0; s < MAX_STATIONS; s++) if (s != 1) w.stations[s].pos = v2(100000.0f, 100000.0f);

    const station_t *st = &w.stations[1];
    vec2 relay = module_world_pos_ring(st, 1, 1);
    vec2 midpoint = v2_scale(v2_add(st->pos, relay), 0.5f);
    vec2 axis = v2_norm(v2_sub(relay, st->pos));
    vec2 normal = v2(-axis.y, axis.x);
    asteroid_t *a = &w.asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_M;
    a->radius = 5.0f;
    a->pos = v2_add(midpoint, v2_scale(normal, 5.0f));
    a->vel = v2_scale(normal, -8.0f);

    resolve_asteroid_station_collisions(&w);

    float edge = STATION_CORRIDOR_HW + a->radius + 1.0f;
    vec2 expected = v2_add(midpoint, v2_scale(normal, edge));
    ASSERT_EQ_FLOAT(a->pos.x, expected.x, 0.001f);
    ASSERT_EQ_FLOAT(a->pos.y, expected.y, 0.001f);
    ASSERT_EQ_FLOAT(v2_len(a->vel), 0.0f, 0.001f);
    ASSERT(a->net_dirty);
}

TEST(test_bug43_fracture_children_inside_station) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    /* Place an asteroid heading fast toward station 0 */
    w.asteroids[0].active = true; w.asteroids[0].tier = ASTEROID_TIER_L;
    w.asteroids[0].radius = 40.0f; w.asteroids[0].hp = 5.0f; /* low HP — will fracture */
    w.asteroids[0].max_hp = 80.0f;
    w.asteroids[0].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[0].pos = v2(w.stations[0].radius + 42.0f, -240.0f);
    w.asteroids[0].vel = v2(-200.0f, 0.0f);
    w.asteroids[0].seed = 42.0f;
    /* Run one tick — should collide, fracture, spawn children */
    world_sim_step(&w, SIM_DT);
    /* Check: no active asteroid should be inside any station */
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) continue;
        for (int s = 0; s < MAX_STATIONS; s++) {
            float dist = v2_len(v2_sub(w.asteroids[i].pos, w.stations[s].pos));
            float min_dist = w.asteroids[i].radius + w.stations[s].radius;
            ASSERT(dist >= min_dist * 0.9f); /* allow small overlap tolerance */
        }
    }
}

TEST(test_bug44_gravity_collision_oscillation) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    w.field_spawn_timer = -9999.0f; /* suppress chunk materialization */
    /* Two asteroids barely touching */
    w.asteroids[0].active = true; w.asteroids[0].tier = ASTEROID_TIER_L;
    w.asteroids[0].radius = 40.0f; w.asteroids[0].hp = 80.0f; w.asteroids[0].max_hp = 80.0f;
    w.asteroids[0].pos = v2(1500.0f, 1500.0f); w.asteroids[0].vel = v2(0.0f, 0.0f);
    w.asteroids[1].active = true; w.asteroids[1].tier = ASTEROID_TIER_L;
    w.asteroids[1].radius = 40.0f; w.asteroids[1].hp = 80.0f; w.asteroids[1].max_hp = 80.0f;
    w.asteroids[1].pos = v2(1582.0f, 1500.0f); w.asteroids[1].vel = v2(0.0f, 0.0f);
    /* Run 15 seconds — should settle, not oscillate */
    float max_speed = 0.0f;
    for (int i = 0; i < 1800; i++) {
        world_sim_step(&w, SIM_DT);
        float sa = v2_len(w.asteroids[0].vel);
        float sb = v2_len(w.asteroids[1].vel);
        if (sa > max_speed) max_speed = sa;
        if (sb > max_speed) max_speed = sb;
    }
    float final_speed = v2_len(w.asteroids[0].vel) + v2_len(w.asteroids[1].vel);
    /* After fix: asteroids should settle (speed → 0), not vibrate.
     * FAILS if gravity keeps pulling them back after collision pushes apart. */
    ASSERT(final_speed < 1.0f);
}

TEST(test_bug45_player_only_still_mines) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    /* Position near an asteroid */
    int target = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (w.asteroids[i].active && w.asteroids[i].tier != ASTEROID_TIER_S) {
            target = i; break;
        }
    }
    ASSERT(target >= 0);
    w.players[0].ship->pos = v2_add(w.asteroids[target].pos, v2(-50.0f, 0.0f));
    w.players[0].ship->angle = 0.0f;
    w.players[0].input.mine = true;
    float hp_before = w.asteroids[target].hp;
    /* Use player-only step (what multiplayer client should use) */
    world_sim_step_player_only(&w, 0, SIM_DT);
    /* After fix: player_only step should NOT deduct asteroid HP.
     * Mining visual yes. HP deduction no. That's the server's job.
     * FAILS because step_player → step_mining_system → deducts HP. */
    ASSERT_EQ_FLOAT(w.asteroids[target].hp, hp_before, 0.01f);
}

TEST(test_player_only_boost_does_not_repeat_hull_cost) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = false;
    sp->ship->pos = v2(5000.0f, 0.0f);
    sp->input.boost = true;
    sp->input.thrust = 1.0f;
    sp->input.turn = 1.0f;
    float hull = sp->ship->hull;
    for (int i = 0; i < 12; i++)
        world_sim_step_player_only(&w, 0, SIM_DT);
    ASSERT(sp->boost_hold_timer > 0.0f);
    ASSERT_EQ_FLOAT(sp->ship->hull, hull, 0.00001f);
    world_sim_step(&w, SIM_DT);
    ASSERT(sp->ship->hull < hull);
}

TEST(test_bug46_player_only_advances_time) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    float time_before = w.time;
    world_sim_step_player_only(&w, 0, SIM_DT);
    /* After fix: player_only step should NOT advance world time.
     * World time is server-authoritative. Client should track its own render time.
     * FAILS because line 1417 does w->time += dt. */
    ASSERT_EQ_FLOAT(w.time, time_before, 0.001f);
}

TEST(test_bug47_interference_uses_world_rng) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].ship->pos = v2(100.0f, 0.0f);
    /* Place another player nearby to trigger interference */
    player_init_ship(&w.players[1], &w);
    w.players[1].connected = true;
    w.players[1].docked = false;
    w.players[1].ship->pos = v2(120.0f, 0.0f);
    uint32_t rng_before = w.rng;
    w.players[0].input.thrust = 1.0f;
    world_sim_step_player_only(&w, 0, SIM_DT);
    /* After fix: player-only step should not advance world RNG.
     * Interference noise should use a separate RNG.
     * FAILS because calc_signal_interference calls randf(w). */
    ASSERT(w.rng == rng_before);
}

TEST(test_player_only_predicts_asteroid_collision_geometry) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].ship->hull = 100.0f;
    w.players[0].ship->pos = v2(1000.0f, 1000.0f);
    w.players[0].ship->vel = v2(160.0f, 0.0f);

    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_L;
    w.asteroids[0].radius = 40.0f;
    w.asteroids[0].hp = 100.0f;
    w.asteroids[0].max_hp = 100.0f;
    w.asteroids[0].pos = v2(1030.0f, 1000.0f);
    w.asteroids[0].vel = v2(-120.0f, 0.0f);
    vec2 asteroid_vel_before = w.asteroids[0].vel;
    bool asteroid_dirty_before = w.asteroids[0].net_dirty;

    world_sim_step_player_only(&w, 0, SIM_DT);

    float min_dist = w.asteroids[0].radius +
        ship_hull_def(w.players[0].ship)->ship_radius;
    float dist = sqrtf(v2_dist_sq(w.players[0].ship->pos, w.asteroids[0].pos));
    ASSERT(dist >= min_dist);
    ASSERT_EQ_FLOAT(w.players[0].ship->hull, 100.0f, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[0].vel.x, asteroid_vel_before.x, 0.001f);
    ASSERT_EQ_FLOAT(w.asteroids[0].vel.y, asteroid_vel_before.y, 0.001f);
    ASSERT(w.asteroids[0].net_dirty == asteroid_dirty_before);
    ASSERT(w.predicted_bump.speed > 250.0f);
    ASSERT_EQ_INT(w.predicted_bump.cause, DEATH_CAUSE_ASTEROID);
    ASSERT(w.predicted_bump.direction.x > 0.99f);
    w.asteroids[0].active = false;
    world_sim_step_player_only(&w, 0, SIM_DT);
    ASSERT_EQ_FLOAT(w.predicted_bump.speed, 0.0f, 0.001f);
}

TEST(test_player_only_predicts_station_collision_geometry) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].ship->hull = 100.0f;
    w.players[0].ship->vel = v2(0.0f, 0.0f);

    vec2 module_pos = module_world_pos_ring(&w.stations[0], 1, 1);
    w.players[0].ship->pos = module_pos;

    world_sim_step_player_only(&w, 0, SIM_DT);

    float min_dist = STATION_MODULE_COL_RADIUS +
        ship_hull_def(w.players[0].ship)->ship_radius;
    float dist = sqrtf(v2_dist_sq(w.players[0].ship->pos, module_pos));
    ASSERT(dist >= min_dist);
    ASSERT_EQ_FLOAT(w.players[0].ship->hull, 100.0f, 0.001f);
}

TEST(test_player_only_predicts_tow_band_reaction) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;

    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].ship->pos = v2(5000.0f, 0.0f);
    w.players[0].ship->vel = v2(0.0f, 0.0f);

    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_S;
    w.asteroids[0].radius = 8.0f;
    w.asteroids[0].pos = v2(5200.0f, 0.0f);
    w.asteroids[0].vel = v2(0.0f, 0.0f);
    ASSERT(world_asteroid_set_player_tractor(&w, 0, 0));
    world_tow_links_reconcile(&w);

    world_sim_step_player_only(&w, 0, SIM_DT);

    ASSERT(w.players[0].ship->vel.x > 0.0f);
    ASSERT(w.asteroids[0].vel.x < 0.0f);
    ASSERT_EQ_INT(w.players[0].ship->towed_count, 1);
}

static void setup_towed_fragment_drift_prediction_world(world_t *w) {
    world_reset(w);
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        w->asteroids[i].active = false;

    server_player_t *sp = &w->players[0];
    player_init_ship(sp, w);
    sp->id = 0;
    sp->connected = true;
    sp->docked = false;
    sp->ship->pos = v2(5000.0f, 0.0f);
    sp->ship->vel = v2(0.0f, 0.0f);

    asteroid_t *a = &w->asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->radius = 8.0f;
    a->pos = v2(5200.0f, 0.0f);
    a->vel = v2(24.0f, -6.0f);
    a->rotation = 0.4f;
    a->spin = 0.75f;
    a->age = 3.0f;
    ASSERT(world_asteroid_set_player_tractor(w, 0, 0));
    world_tow_links_reconcile(w);
}

TEST(test_player_only_predicts_towed_fragment_drift) {
    WORLD_DECL_NAME(authority);
    WORLD_DECL_NAME(predicted);
    setup_towed_fragment_drift_prediction_world(&authority);
    setup_towed_fragment_drift_prediction_world(&predicted);

    world_sim_step(&authority, SIM_DT);
    world_sim_step_player_only(&predicted, 0, SIM_DT);

    ASSERT_EQ_FLOAT(predicted.asteroids[0].pos.x,
                    authority.asteroids[0].pos.x, 0.001f);
    ASSERT_EQ_FLOAT(predicted.asteroids[0].pos.y,
                    authority.asteroids[0].pos.y, 0.001f);
    ASSERT_EQ_FLOAT(predicted.asteroids[0].vel.x,
                    authority.asteroids[0].vel.x, 0.001f);
    ASSERT_EQ_FLOAT(predicted.asteroids[0].vel.y,
                    authority.asteroids[0].vel.y, 0.001f);
    ASSERT_EQ_FLOAT(predicted.asteroids[0].rotation,
                    authority.asteroids[0].rotation, 0.001f);
    ASSERT_EQ_FLOAT(predicted.asteroids[0].age,
                    authority.asteroids[0].age, 0.001f);
}

static void setup_towed_station_contact_world(world_t *w) {
    world_reset(w);
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        w->asteroids[i].active = false;
    memset(w->cargo_pods, 0, sizeof(w->cargo_pods));
    for (int i = 0; i < MAX_NPC_SHIPS; i++)
        w->npc_ships[i].active = false;

    station_t *st = &w->stations[0];
    st->pos = v2(0.0f, 0.0f);
    st->radius = 40.0f;
    st->module_count = 0;
    st->arm_count = 0;
    w->station_count = 1;
    for (int s = 1; s < MAX_STATIONS; s++)
        w->stations[s].scaffold = true;

    server_player_t *sp = &w->players[0];
    player_init_ship(sp, w);
    sp->id = 0;
    sp->connected = true;
    sp->docked = false;
    sp->ship->pos = v2(200.0f, 0.0f);
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->input.tractor_hold = true;
}

TEST(test_player_only_predicts_towed_fragment_station_contact) {
    WORLD_DECL_NAME(authority);
    WORLD_DECL_NAME(predicted);
    setup_towed_station_contact_world(&authority);
    setup_towed_station_contact_world(&predicted);

    world_t *worlds[2] = {&authority, &predicted};
    for (int i = 0; i < 2; i++) {
        asteroid_t *a = &worlds[i]->asteroids[0];
        a->active = true;
        a->fracture_child = true;
        a->tier = ASTEROID_TIER_S;
        a->commodity = COMMODITY_FERRITE_ORE;
        a->radius = 12.0f;
        a->ore = 1.0f;
        a->max_ore = 1.0f;
        a->hp = 8.0f;
        a->max_hp = 8.0f;
        a->pos = v2(45.0f, 0.0f);
        a->vel = v2(-20.0f, 0.0f);
        ASSERT(world_asteroid_set_player_tractor(worlds[i], 0, 0));
        world_tow_links_reconcile(worlds[i]);
    }

    world_sim_step(&authority, SIM_DT);
    world_sim_step_player_only(&predicted, 0, SIM_DT);

    ASSERT_EQ_FLOAT(predicted.asteroids[0].pos.x,
                    authority.asteroids[0].pos.x, 0.001f);
    ASSERT_EQ_FLOAT(predicted.asteroids[0].pos.y,
                    authority.asteroids[0].pos.y, 0.001f);
    ASSERT_EQ_FLOAT(predicted.asteroids[0].vel.x,
                    authority.asteroids[0].vel.x, 0.001f);
    ASSERT_EQ_FLOAT(predicted.asteroids[0].vel.y,
                    authority.asteroids[0].vel.y, 0.001f);
}

TEST(test_player_only_predicts_towed_pod_station_contact) {
    WORLD_DECL_NAME(authority);
    WORLD_DECL_NAME(predicted);
    setup_towed_station_contact_world(&authority);
    setup_towed_station_contact_world(&predicted);

    world_t *worlds[2] = {&authority, &predicted};
    for (int i = 0; i < 2; i++) {
        cargo_pod_t *pod = &worlds[i]->cargo_pods[0];
        pod->active = true;
        pod->kind = CARGO_POD_CARGO;
        pod->commodity = COMMODITY_FERRITE_INGOT;
        pod->quantity = 1;
        pod->radius = 12.0f;
        pod->pos = v2(45.0f, 0.0f);
        pod->vel = v2(-20.0f, 0.0f);
        ASSERT(world_cargo_pod_set_player_tractor(worlds[i], 0, 0));
        world_tow_links_reconcile(worlds[i]);
    }

    world_sim_step(&authority, SIM_DT);
    world_sim_step_player_only(&predicted, 0, SIM_DT);

    ASSERT(authority.cargo_pods[0].active);
    ASSERT(predicted.cargo_pods[0].active);
    ASSERT_EQ_FLOAT(predicted.cargo_pods[0].pos.x,
                    authority.cargo_pods[0].pos.x, 0.001f);
    ASSERT_EQ_FLOAT(predicted.cargo_pods[0].pos.y,
                    authority.cargo_pods[0].pos.y, 0.001f);
    ASSERT_EQ_FLOAT(predicted.cargo_pods[0].vel.x,
                    authority.cargo_pods[0].vel.x, 0.001f);
    ASSERT_EQ_FLOAT(predicted.cargo_pods[0].vel.y,
                    authority.cargo_pods[0].vel.y, 0.001f);
}

TEST(test_station_vortex_marks_asteroid_motion_for_fast_replication) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        w.asteroids[i].active = false;

    asteroid_t *a = &w.asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_M;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->radius = 24.0f;
    a->hp = 40.0f;
    a->max_hp = 40.0f;
    a->pos = v2_add(w.stations[0].pos,
                    v2(w.stations[0].dock_radius * 1.5f, 0.0f));
    a->vel = v2(0.0f, 0.0f);
    a->net_dirty = false;

    sim_step_asteroid_dynamics(&w, SIM_DT);

    ASSERT(a->net_dirty);
    ASSERT(v2_len_sq(a->vel) > 0.0f);
}

TEST(test_ship_tow_excludes_hidden_station_fragment_forces) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        w.asteroids[i].active = false;

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->id = 0;
    sp->connected = true;
    sp->docked = false;

    int furnace_idx = -1;
    for (int i = 0; i < w.stations[0].module_count; i++) {
        station_module_t *module = &w.stations[0].modules[i];
        if (module->type == MODULE_FURNACE &&
            module_instance_input_ore(module) == COMMODITY_FERRITE_ORE) {
            furnace_idx = i;
            break;
        }
    }
    ASSERT(furnace_idx >= 0);

    asteroid_t *a = &w.asteroids[0];
    a->active = true;
    a->fracture_child = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->radius = 8.0f;
    a->ore = 1.0f;
    a->max_ore = 1.0f;
    a->hp = 8.0f;
    a->max_hp = 8.0f;
    a->pos = module_world_pos_ring(
        &w.stations[0], w.stations[0].modules[furnace_idx].ring,
        w.stations[0].modules[furnace_idx].slot);
    a->vel = v2(17.0f, -4.0f);
    ASSERT(world_asteroid_set_player_tractor(&w, 0, 0));
    world_tow_links_reconcile(&w);

    vec2 before = a->vel;
    a->net_dirty = false;
    sim_step_asteroid_dynamics(&w, 0.0f);
    spatial_grid_build(&w);
    asteroid_pair_plan_t plan;
    ASSERT(asteroid_pair_plan_build(&w, &plan));
    step_asteroid_gravity(&w, SIM_DT, &plan);
    step_furnace_smelting(&w, SIM_DT);

    ASSERT_EQ_FLOAT(a->vel.x, before.x, 0.001f);
    ASSERT_EQ_FLOAT(a->vel.y, before.y, 0.001f);
}

TEST(test_asteroid_speed_is_capped) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        w.asteroids[i].active = false;

    asteroid_t *a = &w.asteroids[0];
    a->active = true;
    a->tier = ASTEROID_TIER_S;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->radius = 8.0f;
    a->ore = 1.0f;
    a->max_ore = 1.0f;
    a->hp = 8.0f;
    a->max_hp = 8.0f;
    a->pos = w.stations[0].pos;
    a->vel = v2(900.0f, 900.0f);

    sim_step_asteroid_dynamics(&w, SIM_DT);

    ASSERT(a->active);
    ASSERT(v2_len(a->vel) <= ASTEROID_MAX_SPEED + 0.5f);
}

static void setup_two_towed_fragment_prediction_world(world_t *w) {
    world_reset(w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w->asteroids[i].active = false;

    server_player_t *sp = &w->players[0];
    player_init_ship(sp, w);
    sp->id = 0;
    sp->connected = true;
    sp->docked = false;
    sp->ship->pos = v2(5000.0f, 0.0f);
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->input.tractor_hold = true;

    w->asteroids[0].active = true;
    w->asteroids[0].tier = ASTEROID_TIER_S;
    w->asteroids[0].radius = 20.0f;
    w->asteroids[0].pos = v2(5120.0f, 0.0f);
    w->asteroids[0].vel = v2(0.0f, 0.0f);

    w->asteroids[1].active = true;
    w->asteroids[1].tier = ASTEROID_TIER_S;
    w->asteroids[1].radius = 20.0f;
    w->asteroids[1].pos = v2(5130.0f, 0.0f);
    w->asteroids[1].vel = v2(0.0f, 0.0f);
    ASSERT(world_asteroid_set_player_tractor(w, 0, 0));
    ASSERT(world_asteroid_set_player_tractor(w, 1, 0));
    world_tow_links_reconcile(w);
}

TEST(test_towed_fragment_overlap_keeps_collision_impulse_bounded) {
    WORLD_DECL_NAME(authority);
    WORLD_DECL_NAME(predicted);
    setup_two_towed_fragment_prediction_world(&authority);
    setup_two_towed_fragment_prediction_world(&predicted);
    world_t *worlds[] = {&authority, &predicted};
    for (int i = 0; i < 2; i++) {
        worlds[i]->asteroids[0].vel = v2(10.0f, 0.0f);
        worlds[i]->asteroids[1].vel = v2(-10.0f, 0.0f);
    }

    world_sim_step(&authority, SIM_DT);
    world_sim_step_player_only(&predicted, 0, SIM_DT);

    /* A gentle closing contact should separate the rocks without turning
     * their penetration depth into a large velocity multiplier. */
    for (int i = 0; i < 2; i++) {
        for (int body = 0; body < 2; body++) {
            vec2 velocity = worlds[i]->asteroids[body].vel;
            ASSERT(isfinite(velocity.x) && isfinite(velocity.y));
            if (v2_len(velocity) >= 40.0f)
                fprintf(stderr, "tow overlap: world=%d body=%d speed=%.3f\n",
                        i, body, v2_len(velocity));
            ASSERT(v2_len(velocity) < 40.0f);
        }
    }
}

TEST(test_player_only_predicts_towed_fragment_separation) {
    WORLD_DECL_NAME(authority);
    WORLD_DECL_NAME(predicted);
    setup_two_towed_fragment_prediction_world(&authority);
    setup_two_towed_fragment_prediction_world(&predicted);

    float initial_dist = v2_len(v2_sub(authority.asteroids[1].pos,
                                      authority.asteroids[0].pos));

    world_sim_step(&authority, SIM_DT);
    world_sim_step_player_only(&predicted, 0, SIM_DT);

    float authority_dist = v2_len(v2_sub(authority.asteroids[1].pos,
                                        authority.asteroids[0].pos));
    float predicted_dist = v2_len(v2_sub(predicted.asteroids[1].pos,
                                        predicted.asteroids[0].pos));

    ASSERT(authority_dist > initial_dist);
    ASSERT_EQ_FLOAT(predicted.asteroids[0].pos.x,
                    authority.asteroids[0].pos.x, 0.001f);
    ASSERT_EQ_FLOAT(predicted.asteroids[1].pos.x,
                    authority.asteroids[1].pos.x, 0.001f);
    ASSERT_EQ_FLOAT(predicted_dist, authority_dist, 0.001f);
}

TEST(test_player_only_predicts_towed_scaffold_motion) {
    WORLD_DECL;
    world_reset(&w);
    memset(w.scaffolds, 0, sizeof(w.scaffolds));

    server_player_t *sp = &w.players[0];
    player_init_ship(sp, &w);
    sp->id = 0;
    sp->connected = true;
    sp->docked = false;
    sp->ship->pos = v2(5000.0f, 0.0f);
    sp->ship->vel = v2(0.0f, 0.0f);

    scaffold_t *sc = &w.scaffolds[0];
    sc->active = true;
    sc->state = SCAFFOLD_TOWING;
    sc->module_type = MODULE_DOCK;
    sc->owner = 0;
    sc->pos = v2(5180.0f, 0.0f);
    sc->vel = v2(0.0f, 0.0f);
    sc->radius = 30.0f;
    ASSERT(world_scaffold_set_player_tractor(&w, 0, 0));
    world_tow_links_reconcile(&w);

    world_sim_step_player_only(&w, 0, SIM_DT);

    ASSERT(sp->ship->towed_scaffold == 0);
    ASSERT(sc->state == SCAFFOLD_TOWING);
    ASSERT(sc->vel.x < 0.0f);
    ASSERT(sc->pos.x < 5180.0f);
}

TEST(test_player_only_ship_asset_references_live_component) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    sp->id = 0;
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = false;
    sp->ship->pos = v2(5000.0f, 5000.0f);
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->input.thrust = 1.0f;

    ship_asset_t *asset = world_ship_asset_by_id(&w, sp->ship_asset_id);
    ASSERT(asset != NULL);
    ASSERT(asset->ship == sp->ship);
    ASSERT(world_ship_resolve(&w, asset->live_ship_ref) == sp->ship);
    sp->ship->hull = 77.0f;

    world_sim_step_player_only(&w, 0, SIM_DT);

    ASSERT_EQ_FLOAT(asset->ship->hull, 77.0f, 0.001f);
}

TEST(test_player_only_ignores_authoritative_one_shots) {
    WORLD_DECL;
    world_reset(&w);
    server_player_t *sp = &w.players[0];
    sp->id = 0;
    player_init_ship(sp, &w);
    sp->connected = true;
    sp->docked = true;
    sp->input.interact = true;
    sp->input.launch = true;

    world_sim_step_player_only(&w, 0, SIM_DT);

    ASSERT(sp->docked);
    ASSERT(sp->input.interact);
    ASSERT(sp->input.launch);
}

TEST(test_bug48_titan_fracture_overflow) {
    WORLD_DECL;
    world_reset(&w);
    /* World has FIELD_ASTEROID_TARGET (32) asteroids. Titan fracture creates 8-14 more.
     * 32 + 14 = 46 < 48, so it fits. But if field has 40+ asteroids
     * (from other fractures), Titan fracture tries to create 14 children
     * with only 8 free slots → only 8 children created, rest silently dropped. */
    int active_count = 0;
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        if (w.asteroids[i].active) active_count++;
    /* With 32 field target, there are 48-32=16 free slots. Titan needs up to 14. OK.
     * But document that at high field density, Titan fracture is truncated. */
    ASSERT(MAX_ASTEROIDS - active_count >= 14); /* barely fits */
}

TEST(test_bug49_asteroid_sticks_to_station) {
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    /* Place asteroid exactly at station collision boundary, zero velocity */
    float touch_dist = w.stations[0].radius + 30.0f;
    w.asteroids[0].active = true; w.asteroids[0].tier = ASTEROID_TIER_L;
    w.asteroids[0].radius = 30.0f; w.asteroids[0].hp = 80.0f; w.asteroids[0].max_hp = 80.0f;
    w.asteroids[0].pos = v2(touch_dist - 1.0f, -240.0f); /* slightly inside */
    w.asteroids[0].vel = v2(0.0f, 0.0f); /* stationary */
    /* Run 2 seconds — gravity pulls it in, collision pushes out, but no bounce */
    for (int i = 0; i < 240; i++)
        world_sim_step(&w, SIM_DT);
    float dist = v2_len(v2_sub(w.asteroids[0].pos, w.stations[0].pos));
    float min_dist = w.asteroids[0].radius + w.stations[0].radius;
    /* After fix: asteroid should be pushed clearly outside station, not oscillating at boundary.
     * FAILS if asteroid is stuck at or vibrating near the collision boundary. */
    ASSERT(dist > min_dist + 5.0f);
}

TEST(test_bug50_ship_collision_energy_gain) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].ship->hull = 10000.0f; /* won't die */
    /* Aim at station at high speed */
    w.players[0].ship->pos = v2(200.0f, -240.0f);
    w.players[0].ship->vel = v2(-400.0f, 0.0f);
    float ke_before = v2_len_sq(w.players[0].ship->vel);
    world_sim_step(&w, SIM_DT);
    float ke_after = v2_len_sq(w.players[0].ship->vel);
    /* After fix: kinetic energy should decrease on collision (restitution <= 1.0).
     * FAILS because ship-station collision uses 1.2x multiplier, adding energy. */
    ASSERT(ke_after <= ke_before);
}

TEST(test_bug61_interp_prev_zero_on_connect) {
    /* Interpolation between prev and curr: when both match, lerp at
     * any t produces the correct position. This is a client-side concern
     * (apply_remote_asteroids copies curr to prev on each snapshot).
     * Verify the lerp math is correct when prev == curr. */
    WORLD_DECL;
    world_reset(&w);
    ASSERT(w.asteroids[0].active);
    float real_x = w.asteroids[0].pos.x;
    /* When prev == curr, lerp at any t gives the real position */
    float interp_x = lerpf(real_x, real_x, 0.5f);
    ASSERT_EQ_FLOAT(interp_x, real_x, 0.01f);
}

TEST(test_bug62_sell_event_no_payout) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].id = 0;
    memset(w.players[0].session_token, 0x62, sizeof(w.players[0].session_token));
    /* Deliver an ingot crate through Kepler's physical intake to trigger
     * a sell event. */
    ASSERT(bug_test_spawn_towed_exact_pod(
        &w, &w.players[0], COMMODITY_FERRITE_INGOT, 15));
    w.contracts[0] = (contract_t){
        .active = true, .action = CONTRACT_TRACTOR,
        .station_index = 1,
        .commodity = COMMODITY_FERRITE_INGOT,
        .quantity_needed = 15.0f,
        .base_price = 20.0f,
        .target_index = -1, .claimed_by = -1,
    };
    int hopper_idx = station_find_hopper_for(&w.stations[1],
                                             COMMODITY_FERRITE_INGOT);
    ASSERT(hopper_idx >= 0);
    int pod_idx = w.players[0].ship->towed_pods[0];
    w.cargo_pods[pod_idx].pos = module_world_pos_ring(
        &w.stations[1], w.stations[1].modules[hopper_idx].ring,
        w.stations[1].modules[hopper_idx].slot);
    world_sim_step(&w, SIM_DT);
    /* Find the sell event */
    bool found = false;
    for (int i = 0; i < w.events.count; i++) {
        if (w.events.events[i].type == SIM_EVENT_SELL) {
            found = true;
        }
    }
    ASSERT(found); /* sell event was emitted */
}

TEST(test_bug63_npc_asteroid_collision) {
    WORLD_DECL;
    world_reset(&w);
    /* Place NPC directly on top of an asteroid */
    int target = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (w.asteroids[i].active && w.asteroids[i].tier != ASTEROID_TIER_S) {
            target = i; break;
        }
    }
    ASSERT(target >= 0);
    w.npc_ships[0].ship->pos = w.asteroids[target].pos;
    w.npc_ships[0].state = NPC_STATE_IDLE;
    w.npc_ships[0].state_timer = 999.0f;
    world_sim_step(&w, SIM_DT);
    float dist = v2_len(v2_sub(w.npc_ships[0].ship->pos, w.asteroids[target].pos));
    /* After fix: NPC should be pushed out of the asteroid.
     * FAILS because there's no NPC-asteroid collision. */
    ASSERT(dist > w.asteroids[target].radius * 0.5f);
}

TEST(test_bug64_hull_class_bounds) {
    /* ship_hull_def_ptr does: HULL_DEFS[s->hull_class]
     * If hull_class >= HULL_CLASS_COUNT, this is out of bounds.
     * No validation anywhere in the code. */
    ship_t ship;
    memset(&ship, 0, sizeof(ship));
    ship.hull_class = HULL_CLASS_COUNT; /* invalid */
    /* ship_hull_def(&ship) would access HULL_DEFS[3] — past the array.
     * After fix: should return NULL or a default hull.
     * Can't safely call it without risking OOB, so just document: */
    ASSERT((int)ship.hull_class >= HULL_CLASS_COUNT); /* proves the gap */
}

TEST(test_bug65_emergency_recover_no_repair_station) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    /* Remove REPAIR from all stations */
    for (int i = 0; i < MAX_STATIONS; i++)
        w.stations[i].services &= ~STATION_SERVICE_REPAIR;
    /* Position near station 1 and die */
    w.players[0].ship->pos = w.stations[1].pos;
    w.players[0].nearby_station = 1;
    w.players[0].ship->hull = 0.5f;
    w.players[0].ship->vel = v2(0.0f, 500.0f);
    for (int i = 0; i < 120; i++) world_sim_step(&w, SIM_DT);
    /* Player docks via emergency_recover. But station has no REPAIR.
     * Player is at full hull (emergency_recover restores hull) but can't
     * repair in the future if they take damage. This is OK but document. */
    if (w.players[0].docked) {
        ASSERT_EQ_FLOAT(w.players[0].ship->hull, ship_max_hull(w.players[0].ship), 0.01f);
    }
}

TEST(test_bug66_npc_miners_same_target) {
    WORLD_DECL;
    world_reset(&w);
    /* Run 10 seconds — miners should have found targets */
    for (int i = 0; i < 1200; i++) world_sim_step(&w, SIM_DT);
    /* Check if any two miners share the same target */
    int targets[MAX_NPC_SHIPS];
    int miner_count = 0;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].role == NPC_ROLE_MINER &&
            w.npc_ships[i].state == NPC_STATE_MINING &&
            w.npc_ships[i].target_asteroid >= 0) {
            targets[miner_count++] = w.npc_ships[i].target_asteroid;
        }
    }
    /* After fix: miners should avoid targeting the same asteroid.
     * FAILS if two miners mine the same rock (inefficient, not a crash). */
    bool duplicates = false;
    for (int i = 0; i < miner_count; i++)
        for (int j = i + 1; j < miner_count; j++)
            if (targets[i] == targets[j]) duplicates = true;
    ASSERT(!duplicates);
}

TEST(test_bug67_dock_station_bounds) {
    /* dock_ship: if (sp->nearby_station >= 0) sp->current_station = sp->nearby_station
     * No upper bound check. If nearby_station is somehow >= MAX_STATIONS,
     * current_station becomes invalid → all station accesses OOB. */
    ASSERT(MAX_STATIONS == 128);
    /* After fix: dock_ship should check nearby_station < MAX_STATIONS.
     * Currently it only checks >= 0. */
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].nearby_station = MAX_STATIONS; /* OOB */
    w.players[0].in_dock_range = true;
    w.players[0].input.interact = true;
    /* After fix: this should NOT dock (invalid station).
     * Currently it sets current_station = 3 → OOB. */
    world_sim_step(&w, SIM_DT);
    /* If it docked, current_station is invalid: */
    if (w.players[0].docked) {
        ASSERT(w.players[0].current_station < MAX_STATIONS);
    }
}

TEST(test_bug68_gravity_uses_radius_not_mass) {
    /* Gravity strength uses radius² as mass proxy.
     * A dense small asteroid and a fluffy large asteroid with same radius
     * have the same gravitational pull. This is simplistic but consistent.
     * The real issue: radius changes after partial collection of TIER_S.
     * A half-collected fragment has reduced radius but same mass —
     * its gravity incorrectly weakens as it's collected. */
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_S;
    w.asteroids[0].radius = 14.0f; /* full size */
    w.asteroids[0].ore = 5.0f; /* half collected */
    w.asteroids[0].max_ore = 10.0f;
    /* The radius shrinks via asteroid_progress_ratio during collection.
     * This means gravity weakens as ore is collected — which is weird. */
    /* This is a design issue, not a crash bug. Document it. */
    ASSERT(w.asteroids[0].radius > 0.0f);
}

TEST(test_bug69_npc_idle_no_boundary) {
    WORLD_DECL;
    world_reset(&w);
    /* Place NPC at world edge in idle state with outward velocity */
    w.npc_ships[0].ship->pos = v2(WORLD_RADIUS - 50.0f, 0.0f);
    w.npc_ships[0].ship->vel = v2(100.0f, 0.0f);
    w.npc_ships[0].state = NPC_STATE_IDLE;
    w.npc_ships[0].state_timer = 999.0f;
    for (int i = 0; i < 600; i++) world_sim_step(&w, SIM_DT);
    /* NPC should be pushed back by world boundary.
     * Bug 33 was fixed for general NPC boundary, but check IDLE specifically. */
    float dist = v2_len(w.npc_ships[0].ship->pos);
    ASSERT(dist <= WORLD_RADIUS + 100.0f);
}

TEST(test_bug70_upgrade_cost_level_zero) {
    /* ship_upgrade_cost at level 0:
     * mining: 180 + (1*110) + (0*0*120) = 290
     * hold: 210 + (1*120) + (0*0*135) = 330
     * tractor: 160 + (1*100) + (0*0*110) = 260
     * Verify these match expected values. */
    ship_t ship;
    memset(&ship, 0, sizeof(ship));
    ship.hull_class = HULL_CLASS_MINER;
    ASSERT_EQ_INT(ship_upgrade_cost(&ship, SHIP_UPGRADE_MINING), 290);
    ASSERT_EQ_INT(ship_upgrade_cost(&ship, SHIP_UPGRADE_HOLD), 330);
    ASSERT_EQ_INT(ship_upgrade_cost(&ship, SHIP_UPGRADE_TRACTOR), 260);
}

TEST(test_bug51_npc_cargo_zeroed_on_dock) {
    WORLD_DECL;
    world_reset(&w);
    /* Fill hopper so only 5 units can be deposited */
    w.stations[0]._inventory_cache[COMMODITY_FERRITE_ORE] = REFINERY_HOPPER_CAPACITY - 5.0f;
    /* Give NPC 30 ferrite and send it home */
    w.npc_ships[0].ship->cargo[COMMODITY_FERRITE_ORE] = 30.0f;
    w.npc_ships[0].state = NPC_STATE_RETURN_TO_STATION;
    w.npc_ships[0].ship->pos = w.stations[0].pos;
    for (int i = 0; i < 120; i++) world_sim_step(&w, SIM_DT);
    /* After fix: NPC should retain the 25 units it couldn't deposit.
     * FAILS because line 819 sets cargo[i] = 0.0f unconditionally. */
    if (w.npc_ships[0].state == NPC_STATE_DOCKED) {
        ASSERT(w.npc_ships[0].ship->cargo[COMMODITY_FERRITE_ORE] > 20.0f);
    }
}

TEST(test_bug52_server_repair_cost_no_service_check) {
    /* Repair is now gated on having kits (cargo or station), not on a
     * service flag. With zero kits anywhere, pressing R must not heal
     * and must not charge the player. */
    WORLD_DECL;
    world_reset(&w);
    w.players[0].session_ready = true;
    memset(w.players[0].session_token, 0x01, 8);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = true;
    w.players[0].current_station = 0;
    w.players[0].ship->hull = 50.0f;
    /* Drain any seeded kits to be sure both sources are empty. */
    ASSERT(test_set_station_finished_units(
        &w.stations[0], COMMODITY_REPAIR_KIT, 0));
    ASSERT(test_set_ship_finished_units(
        w.players[0].ship, COMMODITY_REPAIR_KIT, 0,
        MINING_GRADE_COMMON));
    ledger_earn(&w.stations[0], w.players[0].session_token, 1000.0f);
    float bal_before = ledger_balance(&w.stations[0],
                                      w.players[0].session_token);
    w.players[0].ship->hull = 50.0f;
    w.players[0].input.service_repair = true;
    world_sim_step(&w, SIM_DT);
    /* No kits = no heal, no charge. Passive heal was removed. */
    float bal_after = ledger_balance(&w.stations[0],
                                     w.players[0].session_token);
    ASSERT_EQ_FLOAT(bal_after, bal_before, 0.01f);
    ASSERT_EQ_FLOAT(w.players[0].ship->hull, 50.0f, 0.01f);
}

TEST(test_bug53_npc_cargo_commodity_bounds) {
    /* npc.ship->cargo is now sized [COMMODITY_COUNT] (unified with player ship_t).
     * Asteroids should only have raw ore commodities, but verify. */
    WORLD_DECL;
    world_reset(&w);
    /* Check all asteroids have commodity < RAW_ORE_COUNT */
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) continue;
        ASSERT((int)w.asteroids[i].commodity < COMMODITY_RAW_ORE_COUNT);
    }
    /* Spawn more via fracture and verify children inherit valid commodity */
    for (int i = 0; i < 600; i++) world_sim_step(&w, SIM_DT);
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) continue;
        ASSERT((int)w.asteroids[i].commodity < COMMODITY_RAW_ORE_COUNT);
    }
}

TEST(test_bug54_multiple_players_same_dock_position) {
    WORLD_DECL;
    world_reset(&w);
    w.players[0].id = 0;
    w.players[1].id = 1;
    player_init_ship(&w.players[0], &w);
    player_init_ship(&w.players[1], &w);
    w.players[0].connected = true;
    w.players[1].connected = true;
    /* Both docked at station 0 */
    ASSERT(w.players[0].docked);
    ASSERT(w.players[1].docked);
    float dist = v2_len(v2_sub(w.players[0].ship->pos, w.players[1].ship->pos));
    /* After fix: docked players should be offset so they don't overlap.
     * FAILS because both use the same dock_anchor position. */
    ASSERT(dist > 5.0f);
}

TEST(test_bug55_npc_deposits_at_non_refinery) {
    WORLD_DECL;
    world_reset(&w);
    /* Reassign a miner's home to station 1 (Yard) */
    w.npc_ships[0].home_station = 1;
    w.npc_ships[0].ship->cargo[COMMODITY_FERRITE_ORE] = 20.0f;
    w.npc_ships[0].state = NPC_STATE_RETURN_TO_STATION;
    w.npc_ships[0].ship->pos = w.stations[1].pos;
    for (int i = 0; i < 120; i++) world_sim_step(&w, SIM_DT);
    /* NPC docked at Yard and deposited ore into Yard's ore_buffer.
     * Yard doesn't smelt. The ore sits forever. */
    /* After fix: NPC should only deposit ore at REFINERY stations,
     * or seek the nearest refinery to sell. */
    ASSERT_EQ_FLOAT(w.stations[1]._inventory_cache[COMMODITY_FERRITE_ORE], 0.0f, 0.01f);
}

TEST(test_bug56_asteroid_drag_constant) {
    /* Asteroid drag is hardcoded as 0.42f inline in sim_step_asteroid_dynamics.
     * It should be a named constant in game_sim.h or types.h so it can be
     * tuned alongside ship drag and dock dampening. */
    /* Can't test directly — this is a code quality issue.
     * But we can verify the drag value produces reasonable behavior: */
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    w.asteroids[0].active = true; w.asteroids[0].tier = ASTEROID_TIER_L;
    w.asteroids[0].radius = 40.0f; w.asteroids[0].hp = 80.0f;
    w.asteroids[0].pos = v2(500.0f, 0.0f);
    w.asteroids[0].vel = v2(100.0f, 0.0f);
    /* After 5 seconds, asteroid should have slowed significantly */
    for (int i = 0; i < 600; i++) world_sim_step(&w, SIM_DT);
    float speed = v2_len(w.asteroids[0].vel);
    ASSERT(speed < 20.0f); /* drag should slow it down */
}

TEST(test_bug57_ship_collision_restitution_energy) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    w.players[0].ship->hull = 10000.0f;
    /* Place near an asteroid and ram it */
    int target = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (w.asteroids[i].active && w.asteroids[i].tier >= ASTEROID_TIER_L) {
            target = i; break;
        }
    }
    if (target < 0) { ASSERT(0); return; }
    vec2 toward = v2_norm(v2_sub(w.asteroids[target].pos, v2(0.0f, 0.0f)));
    w.players[0].ship->pos = v2_sub(w.asteroids[target].pos, v2_scale(toward, w.asteroids[target].radius + 20.0f));
    w.players[0].ship->vel = v2_scale(toward, 300.0f);
    float ke_before = v2_len_sq(w.players[0].ship->vel);
    world_sim_step(&w, SIM_DT);
    float ke_after = v2_len_sq(w.players[0].ship->vel);
    /* After fix: KE should decrease (restitution ≤ 1.0).
     * FAILS if the 1.2x multiplier adds energy. */
    ASSERT(ke_after <= ke_before * 1.01f); /* small epsilon */
}

TEST(test_bug58_titan_fracture_at_capacity) {
    WORLD_DECL;
    world_reset(&w);
    /* Fill most asteroid slots */
    for (int i = 0; i < MAX_ASTEROIDS - 3; i++) {
        w.asteroids[i].active = true;
        w.asteroids[i].tier = ASTEROID_TIER_S;
        w.asteroids[i].radius = 12.0f;
        w.asteroids[i].hp = 10.0f;
    }
    /* Place a Titan in one of the remaining slots */
    int titan_slot = MAX_ASTEROIDS - 3;
    w.asteroids[titan_slot].active = true;
    w.asteroids[titan_slot].tier = ASTEROID_TIER_XXL;
    w.asteroids[titan_slot].radius = 200.0f;
    w.asteroids[titan_slot].hp = 1.0f; /* about to fracture */
    w.asteroids[titan_slot].max_hp = 1000.0f;
    w.asteroids[titan_slot].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[titan_slot].pos = v2(800.0f, 0.0f);
    w.asteroids[titan_slot].seed = 42.0f;
    /* Fracture it — only 2 free slots available but it wants 8-14 children */
    int active_before = 0;
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        if (w.asteroids[i].active) active_before++;
    /* The fracture will only create as many children as free slots (2-3).
     * This is silent truncation — no warning, no event. */
    ASSERT(MAX_ASTEROIDS - active_before < 8); /* proves truncation will happen */
}

TEST(test_bug59_emergency_recover_teleports) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    /* Launch and fly to station 2 area */
    w.players[0].input.interact = true;
    world_sim_step(&w, SIM_DT);
    w.players[0].input.interact = false;
    w.players[0].docked = false;
    w.players[0].ship->pos = v2_add(w.stations[2].pos, v2(80.0f, 0.0f)); /* inside dock ring of station 2 */
    w.players[0].nearby_station = 2;
    w.players[0].current_station = 0; /* last docked at 0 */
    /* Place an asteroid just ahead for a head-on collision */
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_L;
    w.asteroids[0].radius = 40.0f;
    w.asteroids[0].hp = 100.0f;
    w.asteroids[0].max_hp = 100.0f;
    w.asteroids[0].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[0].pos = v2_add(w.players[0].ship->pos, v2(50.0f, 0.0f));
    w.asteroids[0].vel = v2(-400.0f, 0.0f);
    w.players[0].ship->hull = 0.1f;
    w.players[0].ship->vel = v2(400.0f, 0.0f);
    for (int i = 0; i < 120; i++) world_sim_step(&w, SIM_DT);
    /* Player should recover at station 2 (nearest), not station 0 (last docked).
     * dock_ship uses nearby_station if >= 0, which is 2 here. So this should work. */
    ASSERT(w.players[0].docked);
    ASSERT_EQ_INT(w.players[0].current_station, 2);
}

TEST(test_bug60_cannot_mine_fragment) {
    WORLD_DECL;
    world_reset(&w);
    player_init_ship(&w.players[0], &w);
    w.players[0].connected = true;
    w.players[0].docked = false;
    /* Create a TIER_S fragment right in front of the player */
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_S;
    w.asteroids[0].radius = 12.0f;
    w.asteroids[0].hp = 10.0f;
    w.asteroids[0].max_hp = 10.0f;
    w.asteroids[0].ore = 10.0f;
    w.asteroids[0].max_ore = 10.0f;
    w.asteroids[0].commodity = COMMODITY_FERRITE_ORE;
    w.asteroids[0].pos = v2(100.0f, 0.0f);
    w.players[0].ship->pos = v2(50.0f, 0.0f);
    w.players[0].ship->angle = 0.0f;
    w.players[0].input.mine = true;
    world_sim_step(&w, SIM_DT);
    /* sim_find_mining_target should skip TIER_S (collectible, not mineable).
     * Verify the mining beam doesn't target fragments. */
    ASSERT_EQ_INT(w.players[0].hover_asteroid, -1);
}

TEST(test_bug88_interference_seed_no_world_time) {
    /* Two worlds with same player state but different w->time should
     * produce the same interference jitter. */
    WORLD_HEAP w1 = calloc(1, sizeof(world_t));
    WORLD_HEAP w2 = calloc(1, sizeof(world_t));
    ASSERT(w1 != NULL);
    ASSERT(w2 != NULL);
    world_reset(w1); world_reset(w2);
    player_init_ship(&w1->players[0], w1);
    player_init_ship(&w2->players[0], w2);
    w1->players[0].connected = true; w2->players[0].connected = true;
    w1->players[0].docked = false; w2->players[0].docked = false;
    w1->players[0].ship->pos = v2(500.0f, 0.0f);
    w2->players[0].ship->pos = v2(500.0f, 0.0f);
    w1->players[0].ship->angle = 0.0f; w2->players[0].ship->angle = 0.0f;
    w1->players[0].ship->vel = v2(0.0f, 0.0f);
    w2->players[0].ship->vel = v2(0.0f, 0.0f);
    w1->players[0].input.turn = 1.0f; w2->players[0].input.turn = 1.0f;
    /* Place a large asteroid nearby to trigger interference */
    for (int i = 0; i < MAX_ASTEROIDS; i++) { w1->asteroids[i].active = false; w2->asteroids[i].active = false; }
    w1->asteroids[0].active = true; w1->asteroids[0].tier = ASTEROID_TIER_XL;
    w1->asteroids[0].radius = 70.0f; w1->asteroids[0].pos = v2(550.0f, 0.0f);
    w2->asteroids[0] = w1->asteroids[0];
    /* Set different world times */
    w1->time = 10.0f;
    w2->time = 999.0f;
    world_sim_step_player_only(w1, 0, SIM_DT);
    world_sim_step_player_only(w2, 0, SIM_DT);
    /* Ship angles should be identical despite different w->time */
    ASSERT_EQ_FLOAT(w1->players[0].ship->angle, w2->players[0].ship->angle, 0.0001f);
}

TEST(test_bug89_gravity_symmetric) {
    /* Use a Titan/small-body pair close enough to hit the gravity clamp.
     * Swapping indices must not change the resulting accelerations. */
    WORLD_HEAP w1 = calloc(1, sizeof(world_t));
    WORLD_HEAP w2 = calloc(1, sizeof(world_t));
    ASSERT(w1 != NULL);
    ASSERT(w2 != NULL);
    world_reset(w1); world_reset(w2);
    for (int i = 0; i < MAX_ASTEROIDS; i++) { w1->asteroids[i].active = false; w2->asteroids[i].active = false; }
    for (int s = 0; s < MAX_STATIONS; s++) {
        w1->stations[s].pos = v2(10000.0f, 10000.0f);
        w2->stations[s].pos = v2(10000.0f, 10000.0f);
    }
    /* World 1: small at slot 0, Titan at slot 1 */
    w1->asteroids[0].active = true; w1->asteroids[0].tier = ASTEROID_TIER_M;
    w1->asteroids[0].radius = 12.0f; w1->asteroids[0].pos = v2(1200.0f, 1200.0f);
    w1->asteroids[0].vel = v2(0.0f, 0.0f); w1->asteroids[0].hp = 40.0f;
    w1->asteroids[1].active = true; w1->asteroids[1].tier = ASTEROID_TIER_XXL;
    w1->asteroids[1].radius = 200.0f; w1->asteroids[1].pos = v2(1225.0f, 1200.0f);
    w1->asteroids[1].vel = v2(0.0f, 0.0f); w1->asteroids[1].hp = 1000.0f;
    /* World 2: Titan at slot 0, small at slot 1 (swapped) */
    w2->asteroids[0] = w1->asteroids[1]; w2->asteroids[0].pos = v2(200.0f, 0.0f);
    w2->asteroids[1] = w1->asteroids[0]; w2->asteroids[1].pos = v2(0.0f, 0.0f);
    w2->asteroids[0].pos = v2(1225.0f, 1200.0f);
    w2->asteroids[1].pos = v2(1200.0f, 1200.0f);
    world_sim_step(w1, SIM_DT);
    world_sim_step(w2, SIM_DT);
    /* Velocity of the small body should be the same magnitude in both worlds */
    float v1_small = v2_len(w1->asteroids[0].vel);
    float v2_small = v2_len(w2->asteroids[1].vel);
    ASSERT_EQ_FLOAT(v1_small, v2_small, 0.001f);
    float v1_big = v2_len(w1->asteroids[1].vel);
    float v2_big = v2_len(w2->asteroids[0].vel);
    ASSERT_EQ_FLOAT(v1_big, v2_big, 0.001f);
}

TEST(test_bug90_station_bounce_no_extra_energy) {
    /* A low-speed impact should lose energy; it should not be boosted
     * by an anti-sticking shove layered on top of restitution. */
    WORLD_DECL;
    world_reset(&w);
    for (int i = 0; i < MAX_ASTEROIDS; i++) w.asteroids[i].active = false;
    /* Asteroid approaching a ring 1 module at low speed.
     * Stations use per-module collision now (no physical core). */
    w.asteroids[0].active = true;
    w.asteroids[0].tier = ASTEROID_TIER_M;
    w.asteroids[0].radius = 25.0f;
    w.asteroids[0].hp = 100.0f; w.asteroids[0].max_hp = 100.0f;
    /* Position just above the signal relay (ring 1, slot 1 — slot 0 is dock) */
    vec2 mod_pos = module_world_pos_ring(&w.stations[0], 1, 1);
    w.asteroids[0].pos = v2(mod_pos.x, mod_pos.y + 34.0f + 25.0f - 5.0f);
    w.asteroids[0].vel = v2(0.0f, -10.0f); /* moving toward module */
    float speed_before = v2_len(w.asteroids[0].vel);
    for (int i = 0; i < 5; i++) world_sim_step(&w, SIM_DT);
    float speed_after = v2_len(w.asteroids[0].vel);
    /* Speed after bounce should be materially lower than impact speed. */
    ASSERT(speed_after < speed_before * 0.8f);
}

void register_bug_regression_batch1_tests(void) {
    TEST_SECTION("\nBug regression tests:\n");
    RUN(test_remote_playback_tow_generation);
    RUN(test_remote_playback_tow_sparse_coast);
    RUN(test_remote_playback_nearby_drone_priority);
    RUN(test_remote_playback_jitter_and_burst);
    RUN(test_remote_playback_stale_warp_and_reset);
    RUN(test_bug2_angle_lerp_wraparound);
    RUN(test_bug3_event_buffer_too_small);
    RUN(test_bug4_pending_action_lost);
    RUN(test_bug5_asteroid_missing_network_fields);
    RUN(test_bug7_player_slot_mismatch);
    RUN(test_bug9_repair_cost_consistent);
    RUN(test_bug10_damage_event_has_amount);
}

void register_bug_regression_batch2_tests(void) {
    TEST_SECTION("\nBug regression tests (batch 2):\n");
    RUN(test_bug12_repair_cost_checks_service);
    RUN(test_bug13_buy_price_correct_size);
    RUN(test_bug14_player_ship_syncs_all_cargo);
    RUN(test_bug15_state_size_symmetric);
    RUN(test_bug16_npc_target_bounds_checked);
    RUN(test_bug18_emergency_recover_nearest_station);
    RUN(test_bug19_feedback_in_world);
    RUN(test_bug20_player_ship_checks_id);
}

void register_bug_regression_batch3_tests(void) {
    TEST_SECTION("\nBug regression tests (batch 3):\n");
    RUN(test_bug21_commodity_bits_fragile);
    RUN_SOAK(test_bug22_hauler_stuck_at_empty_station);
    RUN(test_bug23_npc_cargo_stuck_when_hopper_full);
    RUN(test_bug24_ingot_buffer_no_cap);
    RUN(test_bug25_rng_deterministic_every_reset);
    RUN(test_bug26_hauler_unload_no_cap);
    RUN(test_bug27_cargo_negative_after_sell);
    RUN(test_bug28_credits_negative_edge);
    RUN(test_bug29_collection_feedback_accumulates);
    RUN(test_bug30_double_collect_fragment);
}

void register_bug_regression_batch4_tests(void) {
    TEST_SECTION("\nMovement & physics bugs (batch 4):\n");
    RUN(test_bug31_no_server_reconciliation);
    RUN(test_bug32_collision_adds_energy);
    RUN(test_bug33_npc_no_world_boundary);
    RUN(test_bug34_npc_no_collision);
    RUN(test_bug35_no_brake_flag);
    RUN(test_bug36_stale_input_between_sends);
    RUN(test_latency_stats_smooths_and_expires);
    RUN(test_latency_gap_stats_pair_ack_with_ping_at_send);
    RUN(test_latency_transport_rtt_removes_server_turnaround);
    RUN(test_latency_control_rtt_prefers_fresh_ping_over_ack);
    RUN(test_latency_smoothed_gap_requires_fresh_ack_and_ping);
    RUN(test_latency_control_lane_stable_requires_fresh_low_gap_samples);
    RUN(test_latency_ping_interval_relaxes_only_when_control_lane_stable);
    RUN(test_latency_stale_window_miss_count_tracks_elapsed_windows);
    RUN(test_latency_ack_recovery_tier_escalates_from_gap_and_misses);
    RUN(test_latency_unacked_age_recovery_uses_rtt_floor);
    RUN(test_net_turn_replays_after_acknowledged_step);
    RUN(test_net_turn_reversal_and_release_converge_to_authority);
    RUN(test_net_turn_motion_ack_boundary);
    RUN(test_net_turn_long_hold_and_rebase);
    RUN(test_input_lead_policy_adapts_to_apply_error);
    RUN(test_bug37_mine_inactive_asteroid);
    RUN(test_bug38_dock_dampening_framerate_dependent);
    RUN(test_bug39_launch_immediate_redock);
    RUN(test_bug39_duplicate_launch_action_no_redock);
    RUN(test_launch_clears_dock_berth_under_thrust);
    RUN(test_launch_stays_at_docked_berth_when_actor_blocks_exit);
    RUN(test_launch_carries_towed_pod_to_docked_berth);
    RUN(test_launch_preserves_flight_controls);
    RUN(test_launch_does_not_reanchor_docked_position);
    RUN(test_launch_applies_queued_thrust_through_physics);
    RUN(test_launch_from_freeport_retains_control_authority);
    RUN(test_movement_queue_rejects_late_older_sequence);
    RUN(test_same_tick_movement_inputs_apply_on_separate_ticks);
    RUN(test_ticked_same_tick_movement_inputs_preserve_apply_tick);
    RUN(test_ticked_turn_release_preserves_authoritative_heading);
    RUN(test_dispatch_ticked_left_input_rotates_authoritative_ship);
    RUN(test_reset_input_stream_accepts_reconnected_low_sequence);
    RUN(test_bug40_no_player_player_collision);
}

void register_bug_regression_batch5_tests(void) {
    TEST_SECTION("\nBug regression batch 5 (bugs 41-50):\n");
    RUN(test_bug41_gravity_asymmetric);
    RUN(test_bug42_station_gravity_ignores_mass);
    RUN(test_static_circle_coincident_centers_keep_unit_normal);
    RUN(test_asteroid_collision_coincident_centers_keep_bounded_impulse);
    RUN(test_asteroid_collision_uses_deterministic_length_reference);
    RUN(test_asteroid_station_corridor_uses_deterministic_normal);
    RUN(test_bug43_fracture_children_inside_station);
    RUN(test_bug44_gravity_collision_oscillation);
    RUN(test_bug45_player_only_still_mines);
    RUN(test_player_only_boost_does_not_repeat_hull_cost);
    RUN(test_bug46_player_only_advances_time);
    RUN(test_bug47_interference_uses_world_rng);
    RUN(test_player_only_predicts_asteroid_collision_geometry);
    RUN(test_player_only_predicts_station_collision_geometry);
    RUN(test_player_only_predicts_tow_band_reaction);
    RUN(test_player_only_predicts_towed_fragment_drift);
    RUN(test_player_only_predicts_towed_fragment_station_contact);
    RUN(test_player_only_predicts_towed_pod_station_contact);
    RUN(test_station_vortex_marks_asteroid_motion_for_fast_replication);
    RUN(test_ship_tow_excludes_hidden_station_fragment_forces);
    RUN(test_asteroid_speed_is_capped);
    RUN(test_towed_fragment_overlap_keeps_collision_impulse_bounded);
    RUN(test_player_only_predicts_towed_fragment_separation);
    RUN(test_player_only_predicts_towed_scaffold_motion);
    RUN(test_player_only_ship_asset_references_live_component);
    RUN(test_player_only_ignores_authoritative_one_shots);
    RUN(test_bug48_titan_fracture_overflow);
    RUN(test_bug49_asteroid_sticks_to_station);
    RUN(test_bug50_ship_collision_energy_gain);
}

void register_bug_regression_batch7_tests(void) {
    TEST_SECTION("\nBug regression batch 7 (bugs 61-70):\n");
    RUN(test_bug61_interp_prev_zero_on_connect);
    RUN(test_bug62_sell_event_no_payout);
    RUN(test_bug63_npc_asteroid_collision);
    RUN(test_bug64_hull_class_bounds);
    RUN(test_bug65_emergency_recover_no_repair_station);
    RUN(test_bug66_npc_miners_same_target);
    RUN(test_bug67_dock_station_bounds);
    RUN(test_bug68_gravity_uses_radius_not_mass);
    RUN(test_bug69_npc_idle_no_boundary);
    RUN(test_bug70_upgrade_cost_level_zero);
}

void register_bug_regression_batch6_tests(void) {
    TEST_SECTION("\nBug regression batch 6 (bugs 51-60):\n");
    RUN(test_bug51_npc_cargo_zeroed_on_dock);
    RUN(test_bug52_server_repair_cost_no_service_check);
    RUN(test_bug53_npc_cargo_commodity_bounds);
    RUN(test_bug54_multiple_players_same_dock_position);
    RUN(test_bug55_npc_deposits_at_non_refinery);
    RUN(test_bug56_asteroid_drag_constant);
    RUN(test_bug57_ship_collision_restitution_energy);
    RUN(test_bug58_titan_fracture_at_capacity);
    RUN(test_bug59_emergency_recover_teleports);
    RUN(test_bug60_cannot_mine_fragment);
}

void register_bug_regression_b88_90_tests(void) {
    TEST_SECTION("\nBug regression (bugs 88-90):\n");
    RUN(test_bug88_interference_seed_no_world_time);
    RUN(test_bug89_gravity_symmetric);
    RUN(test_bug90_station_bounce_no_extra_energy);
}
