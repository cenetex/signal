/*
 * test_pvp_rocks.c — scenario tests for PvP rock-throwing.
 *
 * Covers the launch feature: tow a rock, release with momentum, hit
 * another ship (player or NPC), credit the kill via thrown_by_token.
 *
 * Behaviors locked in:
 *   - Releasing a tow throws the rock with ship.vel + forward * fling.
 *   - The rock retains last_towed_token for smelt credit, while
 *     thrown_by_token becomes the temporary combat attribution.
 *   - Self-damage prevented: your own thrown rock can't hurt you.
 *   - Damage scales with rock radius (size_mult 0.5..2.5).
 *   - Internal events retain killer_token for legacy authority bookkeeping,
 *     while public subject/source IDs come only from verified pubkeys.
 *   - SIM_EVENT_NPC_KILL fires when a player's thrown rock kills an NPC,
 *     with the NPC explicitly unattributed until it has a public birth ID.
 */

#include "test_harness.h"
#include "public_actor_resolver.h"
#include "sim_physics.h"

/* Helpers ---------------------------------------------------------- */

/* Spawn a fragment-tier asteroid at pos, owned by sp's session token,
 * fully towed (in the ship's tow array). Returns the asteroid index.
 *
 * We bypass the normal mining flow (fracture-claim window, mining beam,
 * tractor pull) because none of that is what these tests exercise — we
 * just need a fragment in tow with the player's token stamped on it. */
static int spawn_towed_fragment(world_t *w, server_player_t *sp,
                                 vec2 pos, float radius) {
    int idx = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) { idx = i; break; }
    }
    if (idx < 0) return -1;
    asteroid_t *a = &w->asteroids[idx];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->fracture_child = true;
    a->tier = ASTEROID_TIER_S;
    a->pos = pos;
    a->vel = v2(0.0f, 0.0f);
    a->radius = radius;
    a->hp = 1.0f;
    a->max_hp = 1.0f;
    a->ore = 1.0f;
    a->max_ore = 1.0f;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->last_towed_by = (int8_t)sp->id;
    memcpy(a->last_towed_token, sp->session_token, 8);
    if (!world_asteroid_set_player_tractor(w, idx, (int)sp->id)) {
        a->active = false;
        return -1;
    }
    return idx;
}

/* Find the first SIM_EVENT_DEATH for a given player_id in this tick's
 * event buffer. Returns NULL if not present. */
static const sim_event_t *find_death_event(const world_t *w, int player_id) {
    for (int i = 0; i < w->events.count; i++) {
        const sim_event_t *e = &w->events.events[i];
        if (e->type == SIM_EVENT_DEATH && e->player_id == player_id) return e;
    }
    return NULL;
}

static const sim_event_t *find_npc_kill_event(const world_t *w) {
    for (int i = 0; i < w->events.count; i++) {
        const sim_event_t *e = &w->events.events[i];
        if (e->type == SIM_EVENT_NPC_KILL) return e;
    }
    return NULL;
}

/* Minimal two-player setup. Both connected, proof-finalized, and undocked.
 * Their callsigns deliberately collide: display text must never merge actor
 * identity, while distinct pubkeys must produce distinct public IDs. */
static void setup_two_players(world_t *w) {
    world_reset(w);
    player_init_ship(&w->players[0], w);
    player_init_ship(&w->players[1], w);
    w->players[0].connected = true;
    w->players[1].connected = true;
    /* Session tokens — avoid all-zero so attribution checks see them. */
    memcpy(w->players[0].session_token, "PLAYER_A", 8);
    memcpy(w->players[1].session_token, "PLAYER_B", 8);
    for (int i = 0; i < 2; i++) {
        server_player_t *player = &w->players[i];
        player->id = (uint8_t)i;
        player->session_ready = true;
        memset(player->pubkey, i == 0 ? 0x31 : 0x72,
               sizeof(player->pubkey));
        player->pubkey_set = true;
        player->pubkey_proof_ok = true;
        player->pubkey_challenge_consumed = true;
        player->pubkey_identity_finalized = true;
        memcpy(player->callsign, "TWIN", 5);
    }
    /* Pull both off-dock so collisions actually fire. */
    w->players[0].docked = false;
    w->players[1].docked = false;
    w->players[0].current_station = -1;
    w->players[1].current_station = -1;
    w->players[0].ship->pos = v2(0.0f, 0.0f);
    w->players[1].ship->pos = v2(500.0f, 0.0f);
}

/* Tests ------------------------------------------------------------ */

TEST(test_release_imparts_throw_velocity) {
    /* Slingshot release fires the rock along the BAND AXIS (from
     * rock toward ship, then beyond). Set up the ship moving +X with
     * a rock 100 u behind it (-X) — the band pulls the rock toward
     * the ship, which is +X, so on release the rock fires +X past
     * the ship's current velocity. 100 u of stretch beyond
     * BAND_REST_LEN (80) gives ~20 u of elastic stretch -> ~50 m/s
     * elastic + 40 m/s base = ~90 m/s along +X, on top of ship's
     * +30 m/s velocity. Comfortably > ship.vel + 30. */
    WORLD_DECL;
    setup_two_players(&w);
    server_player_t *sp = &w.players[0];
    sp->ship->pos   = v2(0.0f, 0.0f);
    sp->ship->angle = 0.0f;            /* +X facing */
    sp->ship->vel   = v2(30.0f, 0.0f);
    int aidx = spawn_towed_fragment(&w, sp, v2(-100.0f, 0.0f), 12.0f);
    ASSERT(aidx >= 0);

    /* Trigger release via the input intent path. Run one sim tick so
     * the server consumes the intent. */
    sp->input.release_tow = true;
    world_sim_step(&w, 1.0f / 120.0f);

    asteroid_t *a = &w.asteroids[aidx];
    /* Towed array was cleared. */
    ASSERT_EQ_INT(sp->ship->towed_count, 0);
    /* Rock fires along band axis (+X toward and past the ship), at
     * meaningfully more than ship's own velocity. */
    ASSERT(a->vel.x > sp->ship->vel.x + 30.0f);
    /* last_towed_token preserved on release. */
    ASSERT(memcmp(a->last_towed_token, sp->session_token, 8) == 0);
    ASSERT(asteroid_is_ballistic(a));
    ASSERT(memcmp(a->thrown_by_token, sp->session_token, 8) == 0);
    ASSERT_EQ_INT(a->thrown_timer_q, 60);
}

TEST(test_thrown_rock_damages_target_player) {
    WORLD_DECL;
    setup_two_players(&w);
    server_player_t *thrower = &w.players[0];
    server_player_t *target  = &w.players[1];

    /* Place fragment between the two players, owned by thrower, moving
     * fast toward target. Skip the tow + release dance — just simulate
     * the post-release state. */
    int aidx = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { aidx = i; break; }
    }
    ASSERT(aidx >= 0);
    asteroid_t *a = &w.asteroids[aidx];
    memset(a, 0, sizeof(*a));
    a->active = true; a->fracture_child = true;
    a->tier = ASTEROID_TIER_M;
    a->radius = 30.0f;
    a->hp = 1.0f; a->max_hp = 1.0f; a->ore = 1.0f; a->max_ore = 1.0f;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->pos = v2(target->ship->pos.x - 50.0f, target->ship->pos.y);
    a->vel = v2(400.0f, 0.0f);
    memcpy(a->last_towed_token, thrower->session_token, 8);
    a->last_towed_by = (int8_t)thrower->id;
    asteroid_mark_thrown(a, thrower->session_token, ROCK_THROW_BALLISTIC_SECONDS);

    float hull_before = target->ship->hull;
    /* Step a few ticks so the rock crosses the gap and hits target. */
    for (int t = 0; t < 60; t++) world_sim_step(&w, 1.0f / 120.0f);
    ASSERT(target->ship->hull < hull_before);
}

TEST(test_thrown_rock_self_damage_prevented) {
    WORLD_DECL;
    setup_two_players(&w);
    server_player_t *sp = &w.players[0];

    /* Rock owned by sp, flying directly into sp's hull. Should bounce
     * (or pass through geometrically) but apply zero damage. */
    int aidx = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { aidx = i; break; }
    }
    ASSERT(aidx >= 0);
    asteroid_t *a = &w.asteroids[aidx];
    memset(a, 0, sizeof(*a));
    a->active = true; a->fracture_child = true;
    a->tier = ASTEROID_TIER_M;
    a->radius = 30.0f;
    a->hp = 1.0f; a->max_hp = 1.0f; a->ore = 1.0f; a->max_ore = 1.0f;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->pos = v2(sp->ship->pos.x - 50.0f, sp->ship->pos.y);
    a->vel = v2(500.0f, 0.0f);
    memcpy(a->last_towed_token, sp->session_token, 8);
    asteroid_mark_thrown(a, sp->session_token, ROCK_THROW_BALLISTIC_SECONDS);

    float hull_before = sp->ship->hull;
    for (int t = 0; t < 60; t++) world_sim_step(&w, 1.0f / 120.0f);
    ASSERT_EQ_FLOAT(sp->ship->hull, hull_before, 0.01f);
    ASSERT(!asteroid_is_ballistic(a));
}

TEST(test_kill_attribution_via_thrown_by_token) {
    WORLD_DECL;
    setup_two_players(&w);
    server_player_t *thrower = &w.players[0];
    server_player_t *target  = &w.players[1];
    /* Pre-damage target so a single hit kills. */
    target->ship->hull = 1.0f;

    int aidx = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { aidx = i; break; }
    }
    ASSERT(aidx >= 0);
    asteroid_t *a = &w.asteroids[aidx];
    memset(a, 0, sizeof(*a));
    a->active = true; a->fracture_child = true;
    a->tier = ASTEROID_TIER_L;
    a->radius = 50.0f;
    a->hp = 1.0f; a->max_hp = 1.0f; a->ore = 1.0f; a->max_ore = 1.0f;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->pos = v2(target->ship->pos.x - 80.0f, target->ship->pos.y);
    a->vel = v2(500.0f, 0.0f);
    memcpy(a->last_towed_token, "SMELTCRD", 8);
    asteroid_mark_thrown(a, thrower->session_token, ROCK_THROW_BALLISTIC_SECONDS);

    /* Step until the death event fires. */
    const sim_event_t *death = NULL;
    for (int t = 0; t < 120 && !death; t++) {
        world_sim_step(&w, 1.0f / 120.0f);
        death = find_death_event(&w, target->id);
    }
    ASSERT(death != NULL);
    ASSERT_EQ_INT(death->death.cause, DEATH_CAUSE_THROWN_ROCK);
    ASSERT(memcmp(death->death.killer_token, thrower->session_token, 8) == 0);
    public_actor_id_t thrower_actor = public_actor_id_none();
    public_actor_id_t target_actor = public_actor_id_none();
    ASSERT(public_actor_id_from_verified_player(
        thrower, &thrower_actor));
    ASSERT(public_actor_id_from_verified_player(
        target, &target_actor));
    ASSERT(public_actor_id_equal(
        &death->source_actor, &thrower_actor));
    ASSERT(public_actor_id_equal(
        &death->subject_actor, &target_actor));
    ASSERT(!public_actor_id_equal(
        &death->source_actor, &death->subject_actor));
    ASSERT(!asteroid_is_ballistic(a));
}

TEST(test_stale_last_towed_token_does_not_credit_kill) {
    WORLD_DECL;
    setup_two_players(&w);
    server_player_t *thrower = &w.players[0];
    server_player_t *target  = &w.players[1];
    target->ship->hull = 1.0f;

    int aidx = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { aidx = i; break; }
    }
    ASSERT(aidx >= 0);
    asteroid_t *a = &w.asteroids[aidx];
    memset(a, 0, sizeof(*a));
    a->active = true; a->fracture_child = true;
    a->tier = ASTEROID_TIER_L;
    a->radius = 50.0f;
    a->hp = 1.0f; a->max_hp = 1.0f; a->ore = 1.0f; a->max_ore = 1.0f;
    a->commodity = COMMODITY_FERRITE_ORE;
    a->pos = v2(target->ship->pos.x - 80.0f, target->ship->pos.y);
    a->vel = v2(500.0f, 0.0f);
    memcpy(a->last_towed_token, thrower->session_token, 8);

    const sim_event_t *death = NULL;
    for (int t = 0; t < 120 && !death; t++) {
        world_sim_step(&w, 1.0f / 120.0f);
        death = find_death_event(&w, target->id);
    }
    ASSERT(death != NULL);
    ASSERT_EQ_INT(death->death.cause, DEATH_CAUSE_ASTEROID);
    ASSERT(memcmp(death->death.killer_token, "\0\0\0\0\0\0\0\0", 8) == 0);
    ASSERT_EQ_INT(
        death->source_actor.kind, PUBLIC_ACTOR_ID_UNATTRIBUTED);
    public_actor_id_t target_actor = public_actor_id_none();
    ASSERT(public_actor_id_from_verified_player(
        target, &target_actor));
    ASSERT(public_actor_id_equal(
        &death->subject_actor, &target_actor));
}

TEST(test_thrown_timer_expiry_clears_ballistic_state) {
    WORLD_DECL;
    world_reset(&w);
    asteroid_t *a = &w.asteroids[0];
    memset(a, 0, sizeof(*a));
    a->active = true;
    memcpy(a->last_towed_token, "SMELTCRD", 8);
    asteroid_mark_thrown(a, (const uint8_t *)"THROWER1", 0.1f);
    ASSERT(asteroid_is_ballistic(a));

    w.tick = ASTEROID_THROW_TIMER_TICKS - 1u;
    asteroid_step_thrown_state(&w);
    ASSERT(asteroid_is_ballistic(a));

    w.tick = ASTEROID_THROW_TIMER_TICKS;
    asteroid_step_thrown_state(&w);
    ASSERT(!asteroid_is_ballistic(a));
    ASSERT(memcmp(a->last_towed_token, "SMELTCRD", 8) == 0);
}

/* Keep the two hulls on a horizontal line. The seeded belt can deflect
 * either ship in the environment pass before the ship-pair solver runs. */
static void setup_ram_lane(world_t *w) {
    setup_two_players(w);
    vec2 center = w->players[1].ship->pos;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        asteroid_t *a = &w->asteroids[i];
        float reach = a->radius + 250.0f;
        if (a->active && v2_dist_sq(center, a->pos) < reach * reach)
            a->active = false;
    }
}

TEST(test_light_ram_bumps_both_pilots_once_without_damage) {
    WORLD_DECL;
    setup_ram_lane(&w);
    ship_t *a = w.players[0].ship, *b = w.players[1].ship;
    float spacing = ship_hull_def(a)->ship_radius + ship_hull_def(b)->ship_radius;
    a->pos = v2(b->pos.x - spacing + 1, b->pos.y);
    a->vel = v2(55, 0);
    b->vel = v2(0, 0);
    float before_a = a->hull, before_b = b->hull;
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_FLOAT(a->hull, before_a, 0.001f);
    ASSERT_EQ_FLOAT(b->hull, before_b, 0.001f);
    ASSERT(w.bumps[0].speed > 50 && w.bumps[1].speed > 50);
    ASSERT_EQ_INT(w.bumps[0].cause, DEATH_CAUSE_RAM);
    ASSERT(w.bumps[0].direction.x > 0.99f && w.bumps[1].direction.x < -0.99f);
    world_sim_step(&w, SIM_DT);
    ASSERT_EQ_FLOAT(w.bumps[0].speed, 0, 0.001f);
    ASSERT_EQ_FLOAT(w.bumps[1].speed, 0, 0.001f);
}

TEST(test_ramming_attributes_kill) {
    WORLD_DECL;
    setup_ram_lane(&w);
    server_player_t *rammer = &w.players[0];
    server_player_t *target = &w.players[1];

    /* Put them next to each other, rammer flying into target hard,
     * target pre-damaged so a single hit kills. */
    rammer->ship->pos = v2(target->ship->pos.x - 30.0f, target->ship->pos.y);
    rammer->ship->vel = v2(500.0f, 0.0f);
    target->ship->hull = 1.0f;
    target->ship->vel = v2(0.0f, 0.0f);

    const sim_event_t *death = NULL;
    for (int t = 0; t < 30 && !death; t++) {
        world_sim_step(&w, 1.0f / 120.0f);
        death = find_death_event(&w, target->id);
    }
    ASSERT(death != NULL);
    ASSERT_EQ_INT(death->death.cause, DEATH_CAUSE_RAM);
    const sim_event_t *hit = NULL;
    for (int i = 0; i < w.events.count; i++) {
        const sim_event_t *ev = &w.events.events[i];
        if (ev->type == SIM_EVENT_DAMAGE && ev->player_id == target->id) hit = ev;
    }
    ASSERT(hit && hit->damage.fatal);
    ASSERT_EQ_INT(hit->damage.cause, DEATH_CAUSE_RAM);
    ASSERT(hit->damage.direction.x < -0.99f);
    ASSERT(w.bumps[target->id].speed <= 0);
    ASSERT(memcmp(death->death.killer_token, rammer->session_token, 8) == 0);
    public_actor_id_t rammer_actor = public_actor_id_none();
    public_actor_id_t target_actor = public_actor_id_none();
    ASSERT(public_actor_id_from_verified_player(
        rammer, &rammer_actor));
    ASSERT(public_actor_id_from_verified_player(
        target, &target_actor));
    ASSERT(public_actor_id_equal(
        &death->source_actor, &rammer_actor));
    ASSERT(public_actor_id_equal(
        &death->subject_actor, &target_actor));
}

TEST(test_thrown_rock_kills_npc_emits_event) {
    WORLD_DECL;
    setup_two_players(&w);
    server_player_t *thrower = &w.players[0];

    int seeded_hauler = spawn_npc(&w, 0, NPC_ROLE_HAULER);
    ASSERT(seeded_hauler >= 0);

    /* Find an active hauler — they always run the collision path
     * (vs miners, where it's gated on state). Move it far from any
     * station so the asteroid doesn't bounce off a module mid-flight. */
    int npc_idx = -1;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (w.npc_ships[i].active && w.npc_ships[i].role == NPC_ROLE_HAULER) {
            npc_idx = i; break;
        }
    }
    ASSERT(npc_idx >= 0);
    npc_ship_t *npc = &w.npc_ships[npc_idx];
    /* Pin the NPC's authoritative ship hull. With the slice-3a
     * mass-equal asteroid bounce, the rock loses momentum each impact,
     * so a single 800 u/s hit doesn't escalate to multiple lethal
     * hits — start the ship at hull 1.0 so the very first contact is
     * fatal, regardless of how many bounces follow. */
    npc->ship->hull = 1.0f;
    npc->ship->vel  = v2(0.0f, 0.0f);
    /* Use Prospect's position (station 0) so we're inside signal coverage
     * — the chunk-streaming layer culls asteroids outside materialized
     * (signal-covered) chunks. Slightly offset so the asteroid path
     * doesn't run through station modules. */
    npc->ship->pos  = v2(w.stations[0].pos.x + 600.0f, w.stations[0].pos.y);
    npc->state = NPC_STATE_TRAVEL_TO_DEST; /* force collision pass to run */

    /* Place a flying rock just behind the NPC, owned by thrower. */
    int aidx = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { aidx = i; break; }
    }
    ASSERT(aidx >= 0);
    asteroid_t *a = &w.asteroids[aidx];
    memset(a, 0, sizeof(*a));
    a->active = true; a->fracture_child = true;
    a->tier = ASTEROID_TIER_L;
    a->radius = 50.0f;
    a->hp = 1.0f; a->max_hp = 1.0f; a->ore = 1.0f; a->max_ore = 1.0f;
    a->commodity = COMMODITY_FERRITE_ORE;
    /* Place rock already overlapping the NPC and moving toward it —
     * one tick is enough to register the hit. */
    const hull_def_t *hull = npc_hull_def(npc);
    a->pos = v2(npc->ship->pos.x - (hull->ship_radius + a->radius - 5.0f), npc->ship->pos.y);
    a->vel = v2(800.0f, 0.0f);
    memcpy(a->last_towed_token, thrower->session_token, 8);
    asteroid_mark_thrown(a, thrower->session_token, ROCK_THROW_BALLISTIC_SECONDS);

    const sim_event_t *kill = NULL;
    /* Pin npc.pos and re-pin asteroid each tick so neither hauler nav
     * nor any belt physics drifts them out of the contact window. The
     * test only cares about kill attribution, not nav stability. */
    vec2 npc_pin = npc->ship->pos;
    ship_t *npc_ship = world_npc_ship_for(&w, npc_idx);
    ASSERT(npc_ship != NULL);
    npc_ship->pos  = npc_pin;
    npc_ship->vel  = v2(0.0f, 0.0f);
    npc_ship->hull = 1.0f;
    for (int t = 0; t < 120 && !kill; t++) {
        npc->ship->vel = v2(0.0f, 0.0f);
        npc->ship->pos = npc_pin;
        npc_ship->vel = v2(0.0f, 0.0f);
        npc_ship->pos = npc_pin;
        world_sim_step(&w, 1.0f / 120.0f);
        kill = find_npc_kill_event(&w);
    }
    ASSERT(kill != NULL);
    ASSERT_EQ_INT(kill->npc_kill.cause, DEATH_CAUSE_THROWN_ROCK);
    ASSERT(memcmp(kill->npc_kill.killer_token, thrower->session_token, 8) == 0);
    ASSERT_EQ_INT(
        kill->subject_actor.kind, PUBLIC_ACTOR_ID_UNATTRIBUTED);
    public_actor_id_t thrower_actor = public_actor_id_none();
    ASSERT(public_actor_id_from_verified_player(
        thrower, &thrower_actor));
    ASSERT(public_actor_id_equal(
        &kill->source_actor, &thrower_actor));
    ASSERT_EQ_INT(kill->player_id, 0);
}

/* Small collectible-tier fragments must damage ships too — the previous
 * "ignore collectible asteroids below 40 u/s" gate let parked tow-balls
 * pass straight through hulls. Now the resolver runs for every active
 * asteroid; the closing-velocity + threshold filter handles drifts. */
TEST(test_collectible_fragment_damages_ship) {
    WORLD_DECL;
    setup_two_players(&w);
    server_player_t *thrower = &w.players[0];
    server_player_t *target  = &w.players[1];

    int aidx = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w.asteroids[i].active) { aidx = i; break; }
    }
    ASSERT(aidx >= 0);
    asteroid_t *a = &w.asteroids[aidx];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->fracture_child = true;
    a->tier = ASTEROID_TIER_S;        /* small / collectible */
    a->radius = 8.0f;
    a->hp = 1.0f; a->max_hp = 1.0f; a->ore = 1.0f; a->max_ore = 1.0f;
    a->commodity = COMMODITY_FERRITE_ORE;
    /* Confirm precondition: this fragment IS a collectible (the case
     * the old gate skipped). */
    ASSERT(asteroid_is_collectible(a));
    a->pos = v2(target->ship->pos.x - 40.0f, target->ship->pos.y);
    a->vel = v2(400.0f, 0.0f);
    memcpy(a->last_towed_token, thrower->session_token, 8);
    a->last_towed_by = (int8_t)thrower->id;

    float hull_before = target->ship->hull;
    for (int t = 0; t < 60; t++) world_sim_step(&w, 1.0f / 120.0f);
    ASSERT(target->ship->hull < hull_before);
}

void register_pvp_rocks_tests(void) {
    TEST_SECTION("\n=== PvP rock-throwing ===\n");
    RUN(test_release_imparts_throw_velocity);
    RUN(test_thrown_rock_damages_target_player);
    RUN(test_thrown_rock_self_damage_prevented);
    RUN(test_kill_attribution_via_thrown_by_token);
    RUN(test_stale_last_towed_token_does_not_credit_kill);
    RUN(test_thrown_timer_expiry_clears_ballistic_state);
    RUN(test_light_ram_bumps_both_pilots_once_without_damage);
    RUN(test_ramming_attributes_kill);
    RUN(test_thrown_rock_kills_npc_emits_event);
    RUN(test_collectible_fragment_damages_ship);
}
