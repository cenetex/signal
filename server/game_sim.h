/*
 * game_sim.h -- Headless game simulation types and API for the
 * Signal Space Miner authoritative server.
 *
 * Shared types (vec2, ship_t, station_t, etc.) come from shared/types.h.
 * Server-only types (server_player_t, world_t) are defined here.
 */
#ifndef GAME_SIM_H
#define GAME_SIM_H

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "math_util.h"
#include "types.h"
#include "commodity.h"
#include "belt.h"
#include "ship.h"
#include "asteroid.h"
#include "economy.h"
#include "signal_model.h"  /* SIGNAL_BAND_OPERATIONAL for outpost placement gate */
#include "signal_field.h"
#include "cargo_receipt.h"
#include "handoff_ticket.h"
#include "protocol.h"
#include "tractor.h"
#include "ownership_quarantine.h"

/* ------------------------------------------------------------------ */
/* Constants (server-only)                                            */
/* ------------------------------------------------------------------ */

enum {
    MAX_PLAYERS = 32,
    MAX_SHIP_ASSETS = 128,
    MAX_DELIVERY_SHIPMENTS = 24,
    MAX_DELIVERY_BOUND_CARGO = 16,
    MAX_DESTROYED_ROCKS = 4096,
};

/*
 * The quarantine must be able to retain every currently inventoried legacy
 * ownership/attribution row at once. Keep this expression aligned with the
 * pinned source tags in ownership_quarantine.h when adding a source.
 */
_Static_assert(
    OWNERSHIP_QUARANTINE_CAP >=
        3 * MAX_ASTEROIDS +
        MAX_CONTRACTS +
        MAX_DELIVERY_SHIPMENTS +
        MAX_STATIONS * (2 + 4 + 4 + 8) +
        MAX_SHIP_ASSETS +
        MAX_CARGO_PODS +
        MAX_SCAFFOLDS,
    "ownership quarantine must cover the complete legacy-row inventory");

enum {
    SIGNAL_BRAIN_FLIGHT_ACTION_COUNT = 9,
    SIGNAL_BRAIN_FLIGHT_FEATURE_COUNT = 48,
};

static const float WORLD_RADIUS = 50000.0f;  /* safety net; gameplay bounded by station signal_range */
/* Ledger balances are still floats until the #588 fixed-point rewrite, so
 * keep station-local credit values inside the exact integer range where
 * one-credit transactions remain representable and non-finite values cannot
 * poison derived station pools. */
#define LEDGER_FLOAT_LIMIT 16000000.0f
/* Belt noise scale: world units per noise period divisor. Smaller =
 * tighter belt structure (more rivers/lakes per signal bubble), larger =
 * broader continents. At 15000, the ridged-noise period is ~5000u so a
 * starting 18000u signal range spans 3-4 belt features. */
static const float BELT_SCALE = 15000.0f;
static const float OUTPOST_CREDIT_COST = 500.0f;
static const float OUTPOST_RADIUS = 40.0f;
static const float OUTPOST_DOCK_RADIUS = 96.0f;
static const float OUTPOST_SIGNAL_RANGE = 6000.0f;
static const float OUTPOST_MIN_DISTANCE = 1500.0f; /* min distance between stations */
/* Signal quality above which new outposts are rejected: the "core" band
 * (>= 0.80) belongs to the existing station's coverage. Forces new
 * outposts out to the fringe, extending the network instead of stacking. */
#define OUTPOST_MAX_SIGNAL SIGNAL_BAND_OPERATIONAL
static const float SIM_DT = 1.0f / 120.0f;
/* Clock conversion uses double precision, independently of the float physics
 * timestep. The integer tick is authoritative; time is only a derived view. */
static inline double world_time_from_tick(uint32_t tick) {
    return (double)tick / 120.0;
}
/* Fracture save/packet clocks retain their uint32 millisecond format.
 * Widen before scaling, then narrow with defined modulo arithmetic. */
static inline uint32_t world_time_ms_from_tick(uint32_t tick) {
    return (uint32_t)((uint64_t)tick * 1000u / 120u);
}
/* Short deadlines (under half the uint32 range) remain ordered across
 * the millisecond wrap. Fracture windows last only 1500 milliseconds. */
static inline bool world_time_ms_reached(uint32_t now_ms, uint32_t deadline_ms) {
    return (uint32_t)(now_ms - deadline_ms) < UINT32_C(0x80000000);
}
static const float MINING_RANGE = 170.0f;
static const float SHIP_BRAKE = 180.0f;
static const float FRAGMENT_TRACTOR_ACCEL = 380.0f;
static const float FRAGMENT_MAX_SPEED = 210.0f;
static const float FRAGMENT_NEARBY_RANGE = 220.0f;
static const float SCAFFOLD_PICKUP_RANGE = 80.0f;
static const int FIELD_ASTEROID_TARGET = 220;
static const float FIELD_ASTEROID_RESPAWN_DELAY = 0.2f;
static const float FRACTURE_CHILD_CLEANUP_AGE = 30.0f;
static const float FRACTURE_CHILD_CLEANUP_DISTANCE = 4000.0f;
static const float STATION_DOCK_APPROACH_OFFSET = 34.0f;
static const float SHIP_COLLISION_DAMAGE_THRESHOLD = 115.0f;
static const float SHIP_COLLISION_DAMAGE_SCALE = 0.12f;

/* Soft impact -> hull damage. Returns 0 below the (possibly scaled)
 * threshold; otherwise (impact - threshold) * SCALE. Player and NPC
 * collision sites both call this so the formula stays in one place.
 * threshold_mult lets ship-vs-ship ramming cut the bar (0.7×) to make
 * deliberate ramming actually hurt. */
static inline float collision_damage_for(float impact, float threshold_mult) {
    float t = SHIP_COLLISION_DAMAGE_THRESHOLD * threshold_mult;
    return (impact > t) ? (impact - t) * SHIP_COLLISION_DAMAGE_SCALE : 0.0f;
}
static const float NPC_DOCK_TIME = 3.0f;
static const float HAULER_DOCK_TIME = 4.0f;
static const float HAULER_LOAD_TIME = 2.0f;
static const float COLLECTION_FEEDBACK_TIME = 1.1f;


/* ------------------------------------------------------------------ */
/* Sparse spatial hash for O(1) neighbor lookups — no world bounds     */
/* ------------------------------------------------------------------ */

#define SPATIAL_CELL_SIZE 800.0f
#define SPATIAL_INITIAL_PER_CELL 16
#define SPATIAL_MAX_PER_CELL MAX_ASTEROIDS
#define SPATIAL_HASH_INITIAL_CAP 512  /* power of 2 */

typedef struct {
    int16_t *indices;
    uint16_t count;
    uint16_t capacity;
} spatial_cell_t;

typedef struct {
    int32_t key_x, key_y;    /* cell coordinates; key_x == INT32_MIN = empty */
    spatial_cell_t cell;
} sparse_cell_entry_t;

typedef struct {
    sparse_cell_entry_t *entries; /* heap-allocated, power-of-2 capacity */
    uint32_t capacity;            /* always power of 2 */
    uint32_t mask;                /* capacity - 1 */
    uint32_t occupied;            /* number of occupied slots */
    uint32_t overflow_count;      /* active asteroids omitted from the sparse grid */
} spatial_grid_t;

/* Map world position to cell coordinates (unbounded). */
static inline void spatial_grid_cell(const spatial_grid_t *g, vec2 pos, int *cx, int *cy) {
    (void)g;
    *cx = (int)floorf(pos.x / SPATIAL_CELL_SIZE);
    *cy = (int)floorf(pos.y / SPATIAL_CELL_SIZE);
}

/* Look up a cell by coordinates. Returns NULL if empty. */
static inline const spatial_cell_t *spatial_grid_lookup(const spatial_grid_t *g, int cx, int cy) {
    if (!g->entries) return NULL;
    /* Mul in unsigned space — signed * 73856093 overflows for |cx| > 29 (UB). */
    uint32_t h = ((uint32_t)cx * 73856093u) ^ ((uint32_t)cy * 19349663u);
    for (uint32_t probes = 0, i = h & g->mask; probes < g->capacity;
         probes++, i = (i + 1) & g->mask) {
        const sparse_cell_entry_t *e = &g->entries[i];
        if (e->key_x == INT32_MIN) return NULL;      /* empty slot */
        if (e->key_x == cx && e->key_y == cy) return &e->cell;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Cached signal strength grid — O(1) lookups instead of O(N_stations)*/
/* ------------------------------------------------------------------ */

#define SIGNAL_GRID_DIM  256
#define SIGNAL_CELL_SIZE 200.0f  /* covers ±25,600 units from origin */
#define SIGNAL_BEACON_MAX (MAX_STATIONS * MAX_MODULES_PER_STATION)

typedef struct {
    float *strength;           /* heap-allocated SIGNAL_GRID_DIM² floats */
    float offset_x, offset_y;  /* world offset to center grid */
    vec2  beacons[SIGNAL_BEACON_MAX];
    uint16_t beacon_count;
    bool  beacon_valid;
    bool  valid;                /* false = needs rebuild */
} signal_grid_t;

typedef struct {
    bool     active;            /* fracture claim window is open */
    bool     resolved;          /* fragment_pub + grade committed */
    bool     challenge_dirty;   /* transport still needs to broadcast challenge */
    bool     resolved_dirty;    /* transport still needs to broadcast resolution */
    uint32_t fracture_id;       /* monotonic runtime id */
    uint32_t deadline_ms;       /* world tick milliseconds, modulo 2^32 */
    uint16_t burst_cap;         /* client search cap for this fracture */
    uint16_t _pad0;
    uint32_t best_nonce;        /* winning nonce */
    uint8_t  best_grade;        /* mining_grade_t */
    uint8_t  best_player_pub[32];
    uint8_t  seen_claimant_count; /* durable one-claim-per-identity */
    uint8_t  _pad1[3];
    uint8_t  seen_claimant_tokens[MAX_PLAYERS][8];
    /* Rebroadcast throttling (server-only, not persisted). Zero = never
     * broadcast. step_fracture_claims re-arms challenge_dirty whenever
     * now - challenge_last_ms >= FRACTURE_CHALLENGE_REBROADCAST_MS so
     * late joiners in the claim window still receive the challenge. */
    uint32_t challenge_last_ms;
} fracture_claim_state_t;

/* Resolution broadcast queue. fracture_commit_resolution pushes into
 * here so NET_MSG_FRACTURE_RESOLVED reaches clients even if the
 * asteroid is smelted and cleared in the same tick as the resolve —
 * the original resolved_dirty flag lives on the claim state and was
 * wiped by that clear, dropping the message. Queue entries outlive
 * the asteroid and are flushed on later broadcast ticks. */
#define MAX_PENDING_RESOLVES 32
#define FRACTURE_RESOLVE_RETRY_COUNT 3          /* broadcasts before giving up */
#define FRACTURE_RESOLVE_RETRY_PERIOD_MS 100    /* spacing between retries */
#define FRACTURE_CHALLENGE_REBROADCAST_MS 100   /* rebroadcast cadence while active */

typedef struct {
    bool     active;
    uint8_t  tx_count;
    uint8_t  grade;
    uint8_t  _pad;
    uint32_t fracture_id;
    uint32_t last_tx_ms;
    uint8_t  fragment_pub[32];
    uint8_t  winner_pub[32];
} pending_resolve_t;

typedef struct {
    bool active;
    uint8_t _pad0[3];
    int16_t fragment_slots[3];
    float age;
    float start_dist[3];
    vec2 target;
    uint8_t fragment_pubs[3][32];
} ship_birth_assembly_t;

/* ------------------------------------------------------------------ */
/* Server-specific types                                              */
/* ------------------------------------------------------------------ */

enum {
    SERVER_BRAIN_MODE_NONE = 0,
    SERVER_BRAIN_MODE_NEURAL_FLIGHT = 1,
    SERVER_BRAIN_MODE_HEURISTIC_LOGISTICS = 2,
    SERVER_BRAIN_MODE_HOLOGRAPHIC = 3,
    /* Fly connectome: integer leaky-integrate-and-fire kernel over a
     * FlyWire Drosophila subgraph (server/connectome/). The wiring is
     * the program; drives (hunger/lust/fear/pain) modulate injection,
     * and brain-time is rationed by economic stake via flyswarm. */
    SERVER_BRAIN_MODE_CONNECTOME = 4,
};

/* input_intent_t lives in shared/types.h since slice 2 of #294 — both
 * server_player_t and npc_ship_t carry one and feed the same
 * step_player / sim_ship pipeline. */

#define PLAYER_MOVEMENT_QUEUE_CAP 64

typedef struct {
    uint32_t apply_tick;
    uint16_t input_seq;
    uint32_t client_sent_ms;
    uint32_t server_recv_ms;
    input_intent_t intent;
} movement_input_cmd_t;

typedef struct {
    bool valid;
    void *conn;
    uint16_t len;
    uint64_t hash;
} net_payload_cache_t;

/* Runtime transport state is not part of the gameplay controller. Headless
 * controllers deliberately have a bound component whose conn is NULL. */
typedef struct {
    void *conn;
    uint64_t client_addr_key;
    uint64_t resume_deadline_ms;
    bool client_addr_key_valid;
    uint64_t analytics_connected_ms;
    uint64_t analytics_last_activity_ms;
    uint64_t analytics_metrics_last_ms;
    uint32_t analytics_metrics_seq;
    uint32_t analytics_metrics_samples;
    uint16_t analytics_ping_ms;
    uint16_t analytics_ack_ms;
    uint16_t analytics_ack_gap_ms;
    uint16_t analytics_server_turnaround_ms;
    uint16_t analytics_player_interval_ms;
    uint16_t analytics_unacked_inputs;
    uint16_t analytics_replay_depth;
    uint8_t analytics_action_queue_depth;
    uint8_t analytics_recovery_flags;
} server_connection_t;

/* Per-recipient replication baselines and payload suppression caches. This is
 * transport-owned derived state: clearing it may resend data but must never
 * change authoritative gameplay. */
typedef struct {
    bool asteroid_sent[MAX_ASTEROIDS];
    uint32_t asteroid_motion_sent_tick[MAX_ASTEROIDS];
    vec2 asteroid_motion_sent_pos[MAX_ASTEROIDS];
    vec2 asteroid_motion_sent_vel[MAX_ASTEROIDS];
    uint32_t asteroid_identity_sent_sig[MAX_ASTEROIDS];
    uint32_t asteroid_state_sent_tick[MAX_ASTEROIDS];
    uint32_t asteroid_state_sent_sig[MAX_ASTEROIDS];
    uint32_t asteroid_state_sent_semantic_sig[MAX_ASTEROIDS];
    uint32_t fracture_challenge_sent_id[MAX_ASTEROIDS];
    uint32_t fracture_resolved_sent_ids[MAX_PENDING_RESOLVES];
    uint8_t fracture_resolved_sent_cursor;
    net_payload_cache_t player_ship_cache;
    net_payload_cache_t player_manifest_cache;
    net_payload_cache_t inspect_snapshot_cache;
    net_payload_cache_t contracts_cache;
    uint64_t contracts_semantic_hash;
    bool contracts_semantic_valid;
    uint64_t contracts_last_sent_ms;
    net_payload_cache_t known_contracts_cache;
    net_payload_cache_t market_memories_cache;
    net_payload_cache_t known_ledger_cache;
    net_payload_cache_t delivery_ledger_cache;
    net_payload_cache_t station_identity_cache[MAX_STATIONS];
    net_payload_cache_t world_stations_cache;
    net_payload_cache_t world_players_cache;
    net_payload_cache_t world_player_motion_cache;
    net_payload_cache_t world_player_motion_delta_cache;
    net_payload_cache_t world_player_motion_posed_cache;
    net_payload_cache_t world_player_dock_cache;
    bool player_motion_delta_valid[MAX_PLAYERS];
    int16_t player_motion_delta_qx[MAX_PLAYERS];
    int16_t player_motion_delta_qy[MAX_PLAYERS];
    vec2 player_motion_delta_vel[MAX_PLAYERS];
    uint8_t player_motion_delta_angle[MAX_PLAYERS];
    uint32_t player_motion_delta_tick[MAX_PLAYERS];
    uint32_t player_motion_delta_heartbeat_tick;
    uint64_t world_player_motion_last_sent_ms;
    uint64_t world_players_last_sent_ms;
    bool world_time_sent;
    uint32_t world_time_last_sent_tick;
    net_payload_cache_t world_npcs_cache;
    net_payload_cache_t world_npc_motion_cache;
    uint64_t world_npcs_semantic_hash;
    bool world_npcs_semantic_valid;
    uint32_t world_npcs_last_sent_tick;
    uint32_t world_npc_motion_last_sent_tick;
    uint32_t npc_motion_sent_tick[MAX_NPC_SHIPS];
    uint8_t npc_motion_sent_flags[MAX_NPC_SHIPS];
    vec2 npc_motion_sent_pos[MAX_NPC_SHIPS];
    vec2 npc_motion_sent_vel[MAX_NPC_SHIPS];
    float npc_motion_sent_angle[MAX_NPC_SHIPS];
    net_payload_cache_t world_npc_status_cache;
    uint32_t world_npc_status_last_sent_tick;
    net_payload_cache_t world_scaffolds_cache;
    bool scaffold_sent[MAX_SCAFFOLDS];
    uint64_t scaffold_sent_sig[MAX_SCAFFOLDS];
    uint64_t scaffold_motion_sent_sig[MAX_SCAFFOLDS];
    net_payload_cache_t world_cargo_pods_cache;
    net_payload_cache_t world_cargo_pod_motion_cache;
    uint64_t world_cargo_pods_semantic_hash;
    bool world_cargo_pods_semantic_valid;
    uint32_t world_cargo_pods_last_sent_tick;
    uint32_t world_cargo_pod_motion_last_sent_tick;
    bool cargo_pod_sent[MAX_CARGO_PODS];
    uint64_t cargo_pod_sent_sig[MAX_CARGO_PODS];
    uint32_t cargo_pod_motion_sent_tick[MAX_CARGO_PODS];
    vec2 cargo_pod_motion_sent_pos[MAX_CARGO_PODS];
    vec2 cargo_pod_motion_sent_vel[MAX_CARGO_PODS];
    float cargo_pod_motion_sent_rotation[MAX_CARGO_PODS];
    net_payload_cache_t world_interactions_cache;
    net_payload_cache_t world_interaction_drift_cache;
    uint64_t world_interactions_semantic_hash;
    bool world_interactions_semantic_valid;
    uint32_t world_interactions_last_sent_tick;
    uint32_t world_interaction_drift_last_sent_tick;
    uint32_t world_interaction_drift_block_tick;
    bool force_authoritative_resync;
    bool input_ack_state_valid;
    uint32_t input_ack_state_tick;
    vec2 input_ack_state_pos;
    vec2 input_ack_state_vel;
    float input_ack_state_angle;
    uint8_t input_ack_state_flags;
    uint8_t input_ack_state_tractor_level;
    uint8_t input_ack_state_towed_count;
    uint16_t input_ack_state_towed_fragments[10];
    uint8_t input_ack_state_towed_pod_count;
    int16_t input_ack_state_towed_pods[10];
    int16_t input_ack_state_towed_scaffold;
} server_replication_t;

typedef struct {
    bool connected;
    uint8_t id;
    server_connection_t *connection; /* non-owning runtime component */
    server_replication_t *replication; /* non-owning derived component */
    uint8_t session_token[8]; /* stable identity for save persistence */
    bool session_ready;       /* true once client sends SESSION message */
    bool grace_period;        /* true while waiting for reconnect after disconnect */
    float grace_timer;        /* seconds remaining in grace window */
    uint32_t ship_asset_id;   /* SHIP_ASSET_ID_NONE until bound to a hull asset */
    entity_ref_t ship_ref;
    ship_t *ship; /* non-owning view of the authoritative world.ships slot */
    input_intent_t input;
    uint16_t sold_pod_generation[MAX_CARGO_PODS];
    float boost_hold_timer;    /* seconds SHIFT has been held — drives "takeoff" burst */
    int current_station;
    int nearby_station;
    bool docked;
    bool in_dock_range;
    bool docking_approach;  /* tractor pulling ship toward core berth */
    int dock_berth;         /* berth slot (0-3) when docked */
    bool beam_active;
    bool beam_hit;
    bool beam_ineffective; /* hitting a rock too tough for current laser level */
    bool scan_active;      /* laser scanning a non-asteroid target */
    int scan_target_type;  /* 0=none, 1=station_module, 2=npc, 3=player, 4=cargo_pod */
    int scan_target_index; /* index into stations/npc_ships/players array */
    int scan_module_index; /* module index within station (for type=1) */
    int hover_asteroid;
    vec2 beam_start;
    vec2 beam_end;
    float cargo_sale_value;
    int nearby_fragments;
    int tractor_fragments;
    bool was_in_signal;     /* previous frame's signal state, for edge detection */
    char callsign[8];       /* e.g. "KRX-472" */
    /* Autopilot — server-side AI driving the player's ship.
     * 0 = off (manual control)
     * 1 = mining loop: mine → tow → dock → sell → undock → repeat
     * Manual input (turn/thrust/mine) cancels the autopilot. */
    bool actual_thrusting;      /* true if the ship thrusted this tick (survives input restore) */
    uint8_t autopilot_mode;
    int autopilot_target;       /* asteroid idx or -1 */
    int autopilot_station_target; /* logistics destination station or -1 */
    commodity_t autopilot_cargo;  /* logistics commodity, COMMODITY_COUNT when idle */
    int autopilot_state;        /* internal state machine cursor */
    float autopilot_timer;
    vec2 autopilot_last_pos;    /* position snapshot for stuck detection */
    float autopilot_stuck_timer;/* seconds since meaningful movement */
    uint8_t autopilot_teacher_valid;
    uint8_t autopilot_teacher_forward_blocked;
    uint16_t autopilot_teacher_allowed_mask;
    uint32_t autopilot_teacher_tick;
    int8_t autopilot_teacher_action;
    int8_t autopilot_teacher_turn;
    int8_t autopilot_teacher_thrust;
    float autopilot_teacher_features[
        SIGNAL_BRAIN_FLIGHT_ACTION_COUNT * SIGNAL_BRAIN_FLIGHT_FEATURE_COUNT];
    uint8_t autopilot_decision_valid;
    uint8_t autopilot_decision_action;
    uint8_t autopilot_decision_candidate_count;
    uint8_t autopilot_decision_reserved;
    uint32_t autopilot_decision_flags;
    float autopilot_decision_score;
    float autopilot_decision_neural_score;
    float autopilot_decision_route_risk;
    float autopilot_decision_signal_quality;
    uint8_t hail_decision_valid;
    int8_t hail_decision_station;
    uint8_t hail_decision_candidate_count;
    uint8_t hail_decision_reserved;
    uint32_t hail_decision_flags;
    float hail_decision_score;
    float hail_decision_signal_quality;
    uint64_t hail_decision_source_id;
    uint8_t server_brain_mode;  /* SERVER_BRAIN_MODE_* for headless pilots */
    movement_input_cmd_t movement_queue[PLAYER_MOVEMENT_QUEUE_CAP];
    uint8_t movement_queue_count;
    /* Last movement/control input sequence accepted from this client. Private
     * receipts carry freshness; WORLD_PLAYERS mirrors it on semantic heartbeats. */
    uint16_t last_input_seq;
    uint32_t last_input_tick;
    uint32_t last_input_client_sent_ms;
    uint32_t last_input_server_recv_ms;
    /* Last one-shot action id accepted on NET_MSG_INPUT. Retransmitted
     * action frames keep the same id, so the server can ignore duplicates
     * without discarding the packet's current movement flags. */
    uint16_t last_input_action_id;
    bool last_input_action_id_valid;
    bool pending_action_result_valid;
    uint8_t pending_action_result_action;
    uint16_t pending_action_result_id;
    uint16_t pending_action_result_input_seq;
    bool pending_action_before_docked;
    bool pending_action_before_docking_approach;
    int pending_action_before_station;
    uint8_t pending_action_before_autopilot_mode;
    float pending_action_before_hull;
    float pending_action_before_cargo_total;
    uint16_t pending_action_before_manifest_count;
    uint8_t pending_action_before_mining_level;
    uint8_t pending_action_before_hold_level;
    uint8_t pending_action_before_tractor_level;
    int pending_action_before_towed_count;
    int pending_action_before_towed_scaffold;
    int pending_action_before_station_pending_scaffold_count;
    int pending_action_before_station_pending_ship_build_count;
    float pending_action_before_station_balance;
    /* Last damage attribution. Set by apply_ship_damage_attributed and
     * read by emergency_recover_ship when populating SIM_EVENT_DEATH so
     * the death cinematic can name a killer. Cleared when the player
     * docks (a dock = "you survived"). zero token = unattributed. */
    uint8_t last_damage_killer_token[8];
    uint8_t last_damage_cause; /* death_cause_t */
    /* Layer A.2 of #479 — Ed25519 pubkey advertised by the client in
     * NET_MSG_REGISTER_PUBKEY. Zero-filled until the client registers.
     * Persisted with the world save so a returning pubkey can be
     * recognized across server restarts. Identity at the wire level is
     * still the 8-byte session_token; pubkey is additive state. */
    uint8_t pubkey[32];
    bool    pubkey_set;
    bool    pubkey_proof_ok;
    bool    pubkey_identity_finalized;
    /* Runtime-only proof-of-possession challenge. It is issued once per
     * transport, cleared after successful verification or any entropy
     * failure, and deliberately omitted from world/player persistence. */
    uint8_t pubkey_challenge[PUBKEY_PROOF_CHALLENGE_SIZE];
    bool    pubkey_challenge_issued;
    bool    pubkey_challenge_consumed;
    /*
     * Runtime-only digest of the successfully verified proof transcript.
     * Recovery offers bind to this value so the later signed confirmation
     * cannot be transplanted onto a merely-finalized or synthetic identity.
     * It is cleared whenever a transport starts a new proof challenge and is
     * deliberately omitted from world/player persistence and state digests.
     */
    uint8_t pubkey_proof_transcript[32];
    /*
     * Runtime-only persistence gate.  While true, the canonical token save
     * remains the only recoverable durable state and ordinary autosaves must
     * not create a pubkey destination from the temporary fresh ship.
     */
    bool    legacy_recovery_save_pending;
    /* Runtime-only reconnect latch. Session reattach can happen before
     * PROVE_PUBKEY arrives; when it does, skip the pubkey save reload that
     * would otherwise overwrite the live transferred ship state. */
    bool    preserve_live_state_on_pubkey_finalize;
    /* Layer A.3 of #479 — monotonic per-player nonce for NET_MSG_SIGNED_ACTION.
     * Persisted in the player save (PLY6+). Any signed action whose nonce is
     * <= this value is rejected as a replay; on accept, this becomes the
     * new high-water mark. Zero on a fresh slot — the first action may use
     * any non-zero nonce. */
    uint64_t last_signed_nonce;
    /* Local-client story/guide hints share the player save envelope. This
     * metadata has no simulation or network authority. */
    uint32_t client_progress_flags;
} server_player_t;

typedef struct {
    bool active;
    uint16_t shipment_id;
    /* A runtime observation, never a payment authority. A server restart
     * before delivery requires passing the fix again for story credit. */
    bool corridor_crossed;
    uint8_t origin_station;
    uint8_t destination_station;
    uint8_t contract_index;
    /*
     * Runtime compatibility projection only. v81+ persists debtor_principal,
     * never this recyclable player/NPC pool code.
     */
    uint8_t debtor_player;
    actor_principal_t debtor_principal;
    /* Non-zero binds an unproven legacy debtor to ownership_quarantine. */
    uint64_t debtor_quarantine_record_id;
    uint8_t commodity;
    uint16_t quantity_total;
    uint16_t quantity_bound;
    uint16_t quantity_delivered;
    uint16_t quantity_black_market_sold;
    float debt_principal;
    float destination_payout;
    float origin_completion_credit;
    uint32_t due_tick;
    uint8_t status;
    uint8_t cargo_pub[MAX_DELIVERY_BOUND_CARGO][32];
    cargo_unit_t cargo_units[MAX_DELIVERY_BOUND_CARGO];
    cargo_receipt_chain_t cargo_chains[MAX_DELIVERY_BOUND_CARGO];
} delivery_shipment_t;

/* Durable at-most-once settlement receipts (#686).
 *
 * The source identity is folded into payout_id together with the immutable
 * station actor, live signing authority generation, and action kind.  The
 * journal is server-only: clients receive ordinary ledger/event projections,
 * never the recipient identity stored here.  Entries are append-only and are
 * persisted with the world snapshot; capacity is runtime allocation state. */
typedef enum {
    STATION_PAYOUT_NONE = 0,
    STATION_PAYOUT_POD_INTAKE,
    STATION_PAYOUT_CONTRACT_CARGO,
    STATION_PAYOUT_CONTRACT_FRAGMENT,
    STATION_PAYOUT_BOUND_FREIGHT,
    STATION_PAYOUT_BOUND_FREIGHT_ORIGIN,
    STATION_PAYOUT_BLACK_MARKET,
    STATION_PAYOUT_SMELT_TOWER,
    STATION_PAYOUT_SMELT_FRACTURER,
    STATION_PAYOUT_BUILD_DELIVERY,
    STATION_PAYOUT_COUNT,
} station_payout_action_t;

enum { MAX_FLY_PURCHASES = 80 };
typedef struct {
    uint8_t purchase_id[32];
    uint8_t wallet[32];
    uint8_t burn_signature[64];
    uint32_t asset_id;
    uint8_t station;
} fly_purchase_t;

typedef struct {
    uint8_t payout_id[32];
    uint8_t recipient_hash[32]; /* one-way hash; never bearer/session bytes */
    uint32_t station_id;
    uint64_t committed_tick;
    float amount;
    uint8_t action;              /* station_payout_action_t */
    uint8_t authority_generation;
    uint8_t _pad[2];
} station_payout_receipt_t;

typedef struct {
    station_payout_receipt_t *entries;
    uint32_t count;
    uint32_t capacity;
} station_payout_journal_t;

typedef enum {
    STATION_PAYOUT_PREPARE_INVALID = 0,
    STATION_PAYOUT_PREPARE_READY,
    STATION_PAYOUT_PREPARE_DUPLICATE,
    STATION_PAYOUT_PREPARE_NO_MEMORY,
} station_payout_prepare_status_t;

typedef struct {
    station_payout_prepare_status_t status;
    station_payout_receipt_t receipt;
} station_payout_stage_t;

enum {
    STATION_PAYOUT_BATCH_MAX = 128,
    STATION_PAYOUT_JOURNAL_MAX_ENTRIES = 65536,
};

_Static_assert(
    STATION_PAYOUT_JOURNAL_MAX_ENTRIES <=
        SIZE_MAX / sizeof(station_payout_receipt_t),
    "station payout journal cap must fit in size_t");

typedef struct {
    bool ready;
    int ledger_index;
    int ledger_count;
    station_ledger_entry_t ledger_row;
    uint16_t payout_count;
    station_payout_stage_t payout_stages[STATION_PAYOUT_BATCH_MAX];
    float total_amount;
} station_payout_credit_batch_stage_t;

typedef struct {
    bool ready;
    int ledger_index;
    int ledger_count;
    station_ledger_entry_t ledger_row;
    station_payout_stage_t payout_stage;
    float credited_amount;
} station_payout_supply_stage_t;

typedef struct {
    station_t stations[MAX_STATIONS];
    int station_count;              /* highest existing slot + 1 (seeded stations, then outposts) */
    uint32_t next_station_id;      /* monotonic counter for stable station IDs */
    asteroid_t asteroids[MAX_ASTEROIDS];
    fracture_claim_state_t fracture_claims[MAX_ASTEROIDS];
    /* Server-only, not persisted — broadcast retry queue for resolutions. */
    pending_resolve_t pending_resolves[MAX_PENDING_RESOLVES];
    /* Chunk origin tracking — server-only, not serialized */
    struct {
        int32_t chunk_x, chunk_y;
        bool from_chunk;   /* true = terrain, false = fracture child */
    } asteroid_origin[MAX_ASTEROIDS];
    /* Permanent floating-terrain ledger (#285 slice 1): rocks are
     * unique destructible entities, not respawning props. Each
     * terrain rock is born at first-contact materialization with a
     * stable rock_pub derived from (belt_seed, cx, cy, slot);
     * fracturing it retires its pub forever by writing here.
     * Subsequent visits to the same chunk skip slots whose pub is in
     * the destroyed set — mined regions stay mined.
     *
     * Identity-keyed (full 32-byte pub), not coordinate-keyed: keeps
     * records stable under future cosmic events that reassign chunk
     * coordinates (sector gates, megastructure passage), and lets a
     * chain-walk verifier confirm "this hull's frame's ferrite came
     * from a destroyed rock" without re-deriving from coords.
     *
     * Scope of slice 1 — known limits, all addressed in later slices:
     *
     *   - **Server-authoritative.** This ledger lives on the server
     *     and is never replicated to clients. Clients re-derive
     *     expected rock_pubs from belt_seed + chunk coords and trust
     *     the server's "no rock at slot K" answer. Federation /
     *     decentralized verification (#479 follow-up) will need a
     *     Bloom filter projection at minimum; that's its own work.
     *
     *   - **Per-server, not universal.** Operator A and Operator B
     *     running with the same belt_seed materialize the same
     *     rock_pubs (good — provenance lineage matches across
     *     federation), but mining at A doesn't retire the pub at B
     *     until federation-aware reconciliation lands. This struct
     *     is each operator's local view of the destroyed set.
     *
     *   - **Linear scan, 256-entry cap.** Acceptable at this size
     *     (a long session mines ~hundreds of rocks). Slice 2 lifts
     *     both. The architectural target is a four-tier model where
     *     the destroyed set has a different representation at each
     *     tier, optimized for that tier's access pattern:
     *
     *     ┌──────────┬──────────────────────────────┬───────────┬───────────────┐
     *     │ Tier     │ Structure                    │ Size      │ Use           │
     *     ├──────────┼──────────────────────────────┼───────────┼───────────────┤
     *     │ 1 mem    │ Binary Fuse filter           │ 9 b/elt   │ per-tick      │
     *     │          │   (or sorted-array+bsearch   │ (or 32B/  │ membership    │
     *     │          │    if cardinality stays low) │  elt raw) │ lookup        │
     *     │ 2 disk   │ signed append-only chain log │ ~80 B/    │ canonical     │
     *     │          │   (#479-C, hash-chained)     │ event     │ source-of-    │
     *     │          │                              │           │ truth         │
     *     │ 3 anchor │ Merkle Mountain Range root   │ 32 B      │ on-chain      │
     *     │          │                              │           │ commitment    │
     *     │ 4 proof  │ MMR inclusion proof          │ ~600 B    │ contract      │
     *     │          │   (log₂(n) hashes + key)     │           │ calldata      │
     *     └──────────┴──────────────────────────────┴───────────┴───────────────┘
     *
     *     Each tier is a *projection* of the same underlying
     *     destroyed set; the chain log (Tier 2) is canonical and the
     *     others are derived from it. Two operators with the same
     *     log produce bit-identical Fuse filters AND bit-identical
     *     MMR roots — deterministic by construction, no spec
     *     coordination required.
     *
     *     **Why Binary Fuse for Tier 1, not Bloom**: deterministic
     *     construction. `binary_fuse8_populate_seed(keys, n, &f,
     *     epoch_number)` produces bit-identical output for the same
     *     key set on every machine, so the on-chain commitment can
     *     be the filter's hash and any verifier can recompute it.
     *     Bloom can only match this with a standardized hash family
     *     + bit-vector size + insertion order ritual. Bonus: ~3
     *     memory accesses per query vs. ~8 for Bloom at matched FP
     *     (≈0.39% at ~9 bits/element for Fuse). Construction needs
     *     ≥ ~32 distinct keys; tiny epochs roll forward.
     *
     *     **Why Merkle Mountain Range for Tier 3, not the Fuse
     *     hash**: a Solana bounty contract that wants to verify
     *     "rock X was destroyed before epoch N" can't accept the
     *     full filter as calldata (~150KB at 100k destructions);
     *     it needs a tiny inclusion proof. MMR gives O(log n)
     *     proofs (~17 hashes × 32B ≈ 600B for 100k entries) verified
     *     in microseconds. Append-only matches the access pattern
     *     exactly — destructions never get rewritten. SMT/IMT are
     *     better only if non-membership proofs are required, which
     *     bounty contracts don't need (they care about destroyed
     *     rocks, not surviving ones).
     *
     *     **Slice 2** swaps the inline 256-entry array for an in-
     *     memory sorted log of `(rock_pub[32], destroyed_at_ms[8])`
     *     entries plus a per-station append-only `data/destroyed_
     *     rocks.log` (Tier 2). Hot-path lookup uses bsearch on the
     *     sorted log until cardinality justifies the Fuse build.
     *
     *     **Slice 3** introduces the epoch-boundary writer: at
     *     each close, build the Fuse filter (Tier 1 snapshot) and
     *     the MMR root (Tier 3) from the live log, sign the root +
     *     epoch number, post to signal_anchor. Live log resets
     *     between epoch closes; closed-epoch artifacts (filter +
     *     MMR root) become immutable. Bounty contracts (Tier 4)
     *     consume `(rock_pub, mmr_proof, anchor_epoch)` tuples.
     *
     *   - **Interim cap.** The eventual side-file removes the in-memory
     *     ceiling. Until then MAX_DESTROYED_ROCKS is deliberately sized
     *     above the old 256-entry cliff so ordinary long sessions keep
     *     the permanent tombstone needed by chunk rematerialization and
     *     verifier walks.
     *
     *   - **Cohabitation with fragment_pub on asteroid_t.** Terrain
     *     rocks have rock_pub set + fragment_pub zero; fracture
     *     children have the opposite. A later slice will fold
     *     these into one `pub[32]` field discriminated by
     *     `asteroid_origin.from_chunk`, so identity-handling code
     *     can read `&a->pub` regardless of provenance type. */
    /* Slice 2 representation: sorted by rock_pub for O(log n) bsearch
     * lookup. `destroyed_at_ms` is the world-clock timestamp of the
     * fracture (rounded to milliseconds), recorded so that closed-
     * epoch snapshots in slice 3 can bound "destroyed before epoch N"
     * proofs. Sorted on insert via memmove — at the interim cap a
     * worst-case shift is ~160KB, negligible on a terrain fracture. */
    struct destroyed_rock_s {
        uint8_t  rock_pub[32];
        uint64_t destroyed_at_ms;
    } destroyed_rocks[MAX_DESTROYED_ROCKS];
    uint16_t destroyed_rock_count;
    ship_slot_t ships[MAX_PLAYERS + MAX_NPC_SHIPS];
    npc_ship_t npc_ships[MAX_NPC_SHIPS];
    /* Contract-origin hull assets. These are the durable economic
     * records that say a physical hull exists. Assigned actors own live
     * ship state; the asset carries a persistence snapshot refreshed only
     * at explicit claim, release, destruction, and save boundaries. */
    ship_asset_t ship_assets[MAX_SHIP_ASSETS];
    uint32_t next_ship_asset_id;
    /* Runtime-only ship birth choreography. Pending ship builds stay
     * save-stable; this sidecar reclaims three live ore fragments when
     * one is available and drives them to their centroid before mint. */
    ship_birth_assembly_t ship_birth_assemblies[MAX_STATIONS][4];
    /* Controller registry. Ship state stays on the actor record rather
     * than being copied into a second pool. */
    character_t characters[MAX_PLAYERS + MAX_NPC_SHIPS];
    scaffold_t scaffolds[MAX_SCAFFOLDS];
    cargo_pod_t cargo_pods[MAX_CARGO_PODS];
    /* Live tractor ownership. Target bindings and ship tow arrays are
     * compatibility projections rebuilt from this relationship pool. */
    tow_link_t tow_links[MAX_TOW_LINKS];
    uint32_t tow_revision;
    uint32_t tow_revision_tick;
    uint16_t asteroid_generation[MAX_ASTEROIDS];
    /* Transient story observations for ordinary non-contract frame tows.
     * Never consulted by custody, pricing or settlement. */
    struct {
        uint16_t generation;
        uint8_t pilot[32];
        uint8_t manifest[32];
    } corridor_tows[MAX_CARGO_PODS];
    /* GULL-7 is the Helios freight pilot. This log follows the callsign
     * across replacement hulls. Only the server sees the rescuer keys. */
    struct {
        uint16_t flights;
        uint16_t rescues;
        uint8_t count;
        uint8_t pilots[32][32]; /* Most recent distinct rescuers first. */
    } gull;
    uint16_t cargo_pod_generation[MAX_CARGO_PODS];
    uint16_t scaffold_generation[MAX_SCAFFOLDS];
    uint16_t station_module_generation[MAX_STATIONS][MAX_MODULES_PER_STATION];
    bool asteroid_generation_live[MAX_ASTEROIDS];
    bool cargo_pod_generation_live[MAX_CARGO_PODS];
    bool scaffold_generation_live[MAX_SCAFFOLDS];
    bool station_module_generation_live[MAX_STATIONS][MAX_MODULES_PER_STATION];
    server_connection_t connections[MAX_PLAYERS];
    server_replication_t replications[MAX_PLAYERS];
    server_player_t players[MAX_PLAYERS];
    uint32_t rng;
    /* belt_seed: the rng value at world_reset time — the deterministic
     * seed for the entire belt's structure. rng evolves during sim
     * (NPC spawns, fracture children, etc.) but the belt + every
     * rock_pub derived from it are anchored to this fixed value. */
    uint32_t belt_seed;
    /* world_seq: monotonic id for total ordering across worlds. Set to
     * wall-clock time at fresh-world creation; preserved across normal
     * server restarts via the save. Lets the leaderboard prefer
     * newer-world runs over older-world runs deterministically (orphan
     * chain logs without a WORLD_INFO event default to 0, the oldest
     * possible). */
    uint32_t world_seq;
    double time; /* derived from tick, never accumulated or persisted */
    uint32_t tick;
    float field_spawn_timer;
    float gravity_accumulator;  /* runs gravity at reduced rate */
    /* Regression telemetry for the retired refinery-hopper smelt path.
     * Fragment-tow smelts are the only valid smelt source now. These
     * counters should remain zero in normal play and in tests. */
    uint64_t hopper_smelt_events;
    double hopper_smelt_units;
    /* Replenish dead haulers / miners. Decremented in step_npc_ships;
     * when it hits zero, replenish_npc_roster spawns AT MOST one NPC
     * (the most-understaffed station/role pair) and resets the timer.
     * Drip-feed is intentional: a full chain wipe takes time to
     * recover so PvP harassment has weight, but the chain isn't a
     * permanent loss. */
    float npc_respawn_timer;
    /* Runtime-only aggregate pilot pressure for frontier expansion.
     * Physical player/NPC/entity counts stay capped by the v1 protocol;
     * these fields let hundreds or thousands of simulated strategic
     * pilots rank expansion work without occupying network slots. */
    int frontier_virtual_pilots;
    float frontier_plan_timer;
    uint32_t frontier_plans_created;
    uint32_t frontier_scaffold_orders;
    uint32_t frontier_module_plans_created;
    uint32_t frontier_module_scaffold_orders;
    uint32_t frontier_virtual_scaffolds_manufactured;
    uint32_t frontier_virtual_scaffold_deliveries;
    uint32_t frontier_virtual_supply_deliveries;
    uint8_t frontier_decision_valid;
    uint8_t frontier_decision_action;
    uint16_t frontier_decision_plan_limit;
    uint32_t frontier_decision_flags;
    float frontier_decision_score;
    float frontier_decision_pressure;
    uint64_t frontier_decision_source_id;
    /* Monotonic counter for npc_ship_t.session_token. Incremented in
     * spawn_npc; the low/high bytes get stamped into the token so each
     * spawn (including respawns of the same role at the same station)
     * gets a fresh ledger identity. */
    uint16_t next_npc_token;
    sim_events_t events;
    sim_interactions_t interactions;
    contract_t contracts[MAX_CONTRACTS];
    delivery_shipment_t delivery_shipments[MAX_DELIVERY_SHIPMENTS];
    station_payout_journal_t payout_journal;
    uint32_t fly_purchase_count;
    fly_purchase_t fly_purchases[MAX_FLY_PURCHASES];
    /* Server-only, inert diagnostics for legacy owner rows that could not be
     * rebound to a proven stable principal. Never replicated to clients and
     * deliberately incapable of storing bearer/session material. */
    ownership_quarantine_t ownership_quarantine;
    uint16_t next_delivery_shipment_id;
    bool player_only_mode;
    /* Per-step presentation only. Keep cosmetic contacts out of the
     * bounded gameplay event buffer. A negative speed means hull damage
     * already supplies the feedback for this pilot this tick. */
    ship_bump_t bumps[MAX_PLAYERS];
    uint32_t next_fracture_id;
    belt_field_t belt;
    spatial_grid_t asteroid_grid;
    signal_grid_t signal_cache;
    /* Runtime-only local fuzzy memory over world space. Rebuilt from
     * station-local gossip bootstrap after reset/load and reinforced only by
     * physical dock/contact memory exchange; never serialized or authoritative. */
    signal_field_t signal_field;
    uint32_t signal_field_decay_tick;
    signal_channel_t signal_channel;  /* station broadcast log (#316) */
    /* Layer A.2 of #479 — pubkey registry. Maps a client's persisted
     * Ed25519 pubkey to its current session_token so a reconnecting
     * pubkey can be matched to its existing player record across
     * session_token rotations. Linear scan, bounded by MAX_PLAYERS. */
    struct {
        uint8_t pubkey[32];
        uint8_t session_token[8];
        bool    in_use;
    } pubkey_registry[MAX_PLAYERS];
    /* Runtime replay guard for accepted handoff tickets. The ticket itself is
     * source-signed and hash-bound; this cache prevents a valid ticket from
     * hydrating the same destination ship twice in one authority run. */
    uint8_t handoff_consumed_ticket_hashes[128][32];
    uint16_t handoff_consumed_ticket_count;
    uint16_t handoff_consumed_ticket_next;
} world_t;

/* Read-only pickup feedback uses current bodies, including between remote
 * snapshots. READY describes range/eligibility; a tow link confirms pickup. */
typedef enum {
    TRACTOR_FEEDBACK_SEARCH = 0,
    TRACTOR_FEEDBACK_READY,
    TRACTOR_FEEDBACK_CLOSER,
    TRACTOR_FEEDBACK_FULL,
    TRACTOR_FEEDBACK_HELD,
    TRACTOR_FEEDBACK_RESERVED,
    TRACTOR_FEEDBACK_MINE,
} tractor_feedback_kind_t;
typedef struct {
    tractor_feedback_kind_t kind;
    entity_kind_t target_kind;
    float distance;
    float range;
} tractor_feedback_t;
tractor_feedback_t player_tractor_feedback(const world_t *w,
                                            const server_player_t *sp);


enum {
    WORLD_PLAYER_SHIP_BASE = 0,
    WORLD_NPC_SHIP_BASE = MAX_PLAYERS,
    WORLD_SHIP_CAP = MAX_PLAYERS + MAX_NPC_SHIPS,
};

entity_ref_t world_ship_ref_for_slot(const world_t *w, int ship_slot);
ship_t *world_ship_resolve(world_t *w, entity_ref_t ref);
const ship_t *world_ship_resolve_const(const world_t *w, entity_ref_t ref);
entity_ref_t world_entity_ref_for_slot(world_t *w, entity_kind_t kind,
                                       int index, int part);
bool world_entity_ref_is_live(const world_t *w, entity_ref_t ref);
tow_link_t *world_tow_link_for_target(world_t *w, entity_ref_t target);
const tow_link_t *world_tow_link_for_target_const(const world_t *w,
                                                  entity_ref_t target);
bool world_tow_link_canonical_before(const tow_link_t *a,
                                     const tow_link_t *b);
int world_tow_collect_links_canonical(
    const world_t *w, const tow_link_t **out, int cap);
int world_tow_link_count_for_source(const world_t *w, entity_ref_t source,
                                    tow_profile_t profile);
int world_tow_collect_targets(const world_t *w, entity_ref_t source,
                              tow_profile_t profile, entity_ref_t *out,
                              int cap);
bool world_tow_link_set(world_t *w, entity_ref_t source,
                        entity_ref_t target, tow_profile_t profile,
                        int slot, tow_link_state_t state);
bool world_tow_link_clear_target(world_t *w, entity_ref_t target);
void world_tow_links_clear_source(world_t *w, entity_ref_t source);
void world_tow_links_reconcile(world_t *w);
/* Validate liveness and rebuild projections without importing compatibility
 * mirrors back into relationship authority. */
void world_tow_links_refresh(world_t *w);
bool world_asteroid_set_player_tractor(world_t *w, int asteroid_idx,
                                       int player_idx);
bool world_asteroid_set_npc_tractor(world_t *w, int asteroid_idx,
                                    int npc_idx);
void world_asteroid_clear_tractor(world_t *w, int asteroid_idx);
bool world_cargo_pod_set_player_tractor(world_t *w, int pod_idx,
                                        int player_idx);
bool world_cargo_pod_set_module_tractor(world_t *w, int pod_idx,
                                        int station_idx, int module_idx);
void world_cargo_pod_clear_tractor(world_t *w, int pod_idx);
void world_cargo_pod_clear_module_tractor(world_t *w, int pod_idx);
/* Rebuild only verified PLAYER tow projections from durable pod principals.
 * Quarantined and UNATTRIBUTED rows are never auto-bound. */
void world_cargo_pod_refresh_owner_projections(world_t *w);
bool world_scaffold_set_player_tractor(world_t *w, int scaffold_idx,
                                       int player_idx);
bool world_scaffold_set_npc_tractor(world_t *w, int scaffold_idx,
                                    int npc_idx);
void world_scaffold_clear_tractor(world_t *w, int scaffold_idx);
ship_t *world_player_ship_for(world_t *w, int player_slot);
const ship_t *world_player_ship_for_const(const world_t *w, int player_slot);
ship_t *world_npc_ship_for(world_t *w, int npc_slot);
const ship_t *world_npc_ship_for_const(const world_t *w, int npc_slot);
bool world_player_ship_slot_activate(world_t *w, int player_slot);
bool world_npc_ship_slot_activate(world_t *w, int npc_slot);
void world_player_ship_slot_release(world_t *w, int player_slot);
void world_npc_ship_slot_release(world_t *w, int npc_slot);
void world_rebind_ship_controllers(world_t *w);
bool world_ship_cached_views_valid(const world_t *w);
bool world_character_bind_player(world_t *w, int player_slot);
void world_character_unbind_player(world_t *w, int player_slot);
ship_t *world_ship_asset_state(world_t *w, ship_asset_t *asset);
const ship_t *world_ship_asset_state_const(const world_t *w,
                                            const ship_asset_t *asset);

/* ------------------------------------------------------------------ */
/* Hull definitions (declared in shared/types.h, defined in game_sim.c) */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Logging — define GAME_SIM_VERBOSE to enable [sim] printf chatter   */
/* ------------------------------------------------------------------ */

#ifdef GAME_SIM_VERBOSE
#define SIM_LOG(...) printf(__VA_ARGS__)
#else
#define SIM_LOG(...) ((void)0)
#endif

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

float contract_price(const contract_t *c);
void world_reset(world_t *w);
void world_ensure_seeded_freeport(world_t *w);
/*
 * Anchor server-generated RECIPE_LEGACY_MIGRATE cargo at a station before
 * provenance-sensitive gameplay can consume or transfer it. This is an
 * explicit bootstrap/migration boundary, not a gameplay trust exception:
 * each unit receives a durable zero-input CRAFT origin first, and its
 * origin_station byte is stamped only after the append succeeds.
 *
 * Callers must pass cargo created inside a fresh/server-generated bootstrap
 * boundary. A loaded save is not evidence and must never be passed here.
 * Normal gameplay and resumed-world startup must continue to use the receipt
 * trust evaluator and reject missing origins.
 */
bool world_anchor_legacy_cargo_origins(
    world_t *w, int station_idx,
    cargo_unit_t *const *units, size_t unit_count);
/* Anchor one station's legacy manifest plus physical pods already marked as
 * originating there. Safe to call after additional trusted migration stock
 * has been materialized; already-resolved origins are left idempotent. */
bool world_anchor_station_legacy_cargo_origins(world_t *w, int station_idx);
/* World-wide pass for a fresh server-generated initialization boundary only.
 * CRC-valid resumed saves must use the read-only legacy inventory report and
 * must not mint replacement origin attestations. */
bool world_anchor_validated_legacy_cargo_origins(world_t *w);
/* Genesis MOTD/tier chain events for the seeded stations. Caller must
 * invoke this only on a fresh-world boot (no save loaded), AFTER
 * world_reset. This also anchors server-generated legacy starter cargo
 * before emitting presentation events. See seed_station_motd_chain_events
 * in game_sim.c. */
void world_seed_station_chain_genesis(world_t *w);
void world_cleanup(world_t *w);

bool station_payout_identity(const station_t *station,
                             station_payout_action_t action,
                             const uint8_t source_identity[32],
                             uint8_t out[32]);
station_payout_prepare_status_t station_payout_prepare(
    world_t *w, int station_idx, station_payout_action_t action,
    const uint8_t source_identity[32], const uint8_t recipient_pubkey[32],
    float amount, station_payout_stage_t *out);
bool station_payout_commit(world_t *w,
                           const station_payout_stage_t *stage);
const station_payout_receipt_t *station_payout_find(
    const world_t *w, const uint8_t payout_id[32]);
bool station_payout_credit_batch_prepare(
    world_t *w, int station_idx, station_payout_action_t action,
    uint8_t (*source_identities)[32], const float *amounts,
    uint16_t count, const uint8_t recipient_pubkey[32],
    station_payout_credit_batch_stage_t *out);
bool station_payout_credit_batch_commit(
    world_t *w, station_t *station, ship_t *recipient_ship,
    const station_payout_credit_batch_stage_t *stage);
bool station_payout_supply_prepare(
    world_t *w, int station_idx, station_payout_action_t action,
    const uint8_t source_identity[32], const uint8_t recipient_pubkey[32],
    float supply_value, const station_payout_supply_stage_t *prior,
    station_payout_supply_stage_t *out);
bool station_payout_supply_commit(
    world_t *w, station_t *station, ship_t *recipient_ship,
    const station_payout_supply_stage_t *stage);
void world_sim_step(world_t *w, float dt);
void world_sim_step_player_only(world_t *w, int player_idx, float dt);
void server_player_queue_movement_input(server_player_t *sp,
                                        const input_intent_t *intent,
                                        uint16_t input_seq,
                                        uint32_t apply_tick);
void server_player_queue_ticked_movement_input(server_player_t *sp,
                                               const input_intent_t *intent,
                                               uint16_t input_seq,
                                               uint32_t apply_tick);

typedef struct {
    input_intent_t intent;
    uint8_t action;
    uint8_t ack_status;
    uint16_t action_id;
    uint16_t input_seq;
    uint32_t client_tick;
    uint32_t apply_tick;
    bool rejected_unsigned_action;
    bool force_authoritative_resync;
    int station_identity_dirty;
} server_input_dispatch_result_t;

uint32_t server_input_apply_tick_for_world(const world_t *w,
                                           uint32_t client_tick);
void server_merge_one_shot_input(input_intent_t *dst,
                                 const input_intent_t *src);
bool server_dispatch_input_message(world_t *w, int player_idx,
                                   const uint8_t *data, int len,
                                   uint32_t server_recv_ms,
                                   server_input_dispatch_result_t *out);
uint16_t server_signed_action_payload_id(const uint8_t *payload,
                                         uint16_t payload_len,
                                         uint16_t fixed_len);
bool server_parse_signed_input_action_payload(const uint8_t *payload,
                                              uint16_t payload_len,
                                              input_intent_t *out_intent,
                                              uint16_t *out_action_id,
                                              uint8_t *out_action);
bool server_apply_signed_plan_payload(server_player_t *sp,
                                      const uint8_t *payload,
                                      uint16_t payload_len);

typedef void (*server_receipt_chain_sink_fn)(
    void *user,
    const cargo_receipt_chain_t *chain);

typedef enum {
    CARGO_POD_PRESENT_OK = 0,
    CARGO_POD_PRESENT_REJECT_BAD_ARGS,
    CARGO_POD_PRESENT_REJECT_IDENTITY,
    CARGO_POD_PRESENT_REJECT_NOT_DOCKED,
    CARGO_POD_PRESENT_REJECT_STALE,
    CARGO_POD_PRESENT_REJECT_NOT_CARRIED,
    CARGO_POD_PRESENT_REJECT_CUSTODY,
    CARGO_POD_PRESENT_REJECT_WRONG_ORIGIN,
    CARGO_POD_PRESENT_REJECT_TRUST,
    CARGO_POD_PRESENT_REJECT_STORAGE,
    CARGO_POD_PRESENT_REJECT_LOG,
} cargo_pod_present_result_t;

typedef struct {
    int station_identity_dirty;
    bool pod_present_evaluated;
    cargo_pod_present_result_t pod_present_result;
    uint16_t pod_present_moved;
    uint16_t pod_present_action_id;
    bool pod_present_event_valid;
    sim_event_t pod_present_event;
} server_signed_action_dispatch_result_t;

/*
 * Atomically unpack one bounded batch of an authoritatively towed physical
 * pod into the player's durable ship manifest. The source station issues the
 * first receipt for every exact local payload identity. On any staging or
 * chain failure, pod/tow/store/ledger/stat bytes remain unchanged.
 */
cargo_pod_present_result_t server_present_towed_pod(
    world_t *w,
    int player_idx,
    uint8_t pod_idx,
    const uint8_t selection_digest[32],
    server_receipt_chain_sink_fn receipt_sink,
    void *receipt_user,
    uint16_t *out_moved);

/* Opaque selection token advertised with live pod summaries. It binds the
 * content digest to the current recyclable-slot generation. */
bool server_cargo_pod_selection_token(
    world_t *w, int pod_idx, uint8_t out[32]);

/*
 * Deliver exact receipt-backed ship cargo into matching work at the player's
 * current dock. Returns the station-local credit committed; zero is inert.
 */
float server_deliver_trusted_manifest_contract_cargo(
    world_t *w, int player_idx, commodity_t filter,
    int max_units);

typedef struct {
    bool rejected_unsigned_action;
} server_unsigned_dispatch_result_t;

typedef server_unsigned_dispatch_result_t server_legacy_cargo_dispatch_result_t;

bool server_dispatch_legacy_plan_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_unsigned_dispatch_result_t *out);

bool server_dispatch_legacy_buy_ingot_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_receipt_chain_sink_fn receipt_sink,
    void *receipt_user,
    server_legacy_cargo_dispatch_result_t *out);

bool server_dispatch_legacy_deliver_ingot_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_receipt_chain_sink_fn receipt_sink,
    void *receipt_user,
    server_legacy_cargo_dispatch_result_t *out);

typedef struct {
    bool evaluated;
    int result;
} server_receipt_presentation_dispatch_result_t;

bool server_dispatch_receipt_presentation_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_receipt_presentation_dispatch_result_t *out);

bool server_dispatch_fracture_claim_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_unsigned_dispatch_result_t *out);

bool server_dispatch_signed_action_payload(
    world_t *w,
    int player_idx,
    uint8_t action_type,
    const uint8_t *payload,
    uint16_t payload_len,
    server_receipt_chain_sink_fn receipt_sink,
    void *receipt_user,
    server_signed_action_dispatch_result_t *out);

typedef void (*server_handoff_ticket_sink_fn)(
    void *user,
    uint8_t status,
    uint8_t source_station,
    uint8_t dest_station,
    const handoff_ticket_t *ticket);

typedef void (*server_handoff_result_sink_fn)(
    void *user,
    uint8_t status,
    uint8_t reason,
    uint8_t dest_station,
    const uint8_t ticket_hash[32]);

bool server_dispatch_handoff_request(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_handoff_ticket_sink_fn ticket_sink,
    void *ticket_user);

bool server_dispatch_handoff_present(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_handoff_result_sink_fn result_sink,
    void *result_user);
void player_init_ship(server_player_t *sp, world_t *w);
bool player_issue_triangle(world_t *w, server_player_t *sp);
void world_player_runtime_slot_reset(world_t *w, int player_slot);
/*
 * Discard a proof-complete recovery claimant before it is published. The
 * helper succeeds only while the slot has no ship, asset, character, or
 * finalized identity, making the reset byte-neutral for global authority.
 */
bool world_player_abort_provisional_legacy_recovery(
    world_t *w, int player_slot);
bool server_player_has_live_session(const server_player_t *sp);
bool server_player_is_gameplay_ready(const server_player_t *sp);
void server_player_clear_live_session_identity(server_player_t *sp);
/* Revert an unfinalized pubkey assertion without disturbing an already
 * published token session or its live ship state. */
bool server_player_abandon_pending_pubkey_identity(server_player_t *sp);
void server_player_reset_input_stream(server_player_t *sp);
void server_player_clear_transient_input(server_player_t *sp);

/* Layer A.2 of #479 — pubkey registry. */
/* Look up a player_idx (into world.players[]) by pubkey. Returns -1 if not
 * registered. A registry token is only a locator: the live candidate must
 * also have finalized the same verified pubkey on its current transport. */
int registry_lookup_by_pubkey(const world_t *w, const uint8_t pubkey[32]);
/* Register / update a (pubkey, session_token) binding for a connection.
 * Returns true if a registry entry was newly added or updated; false on
 * out-of-space (registry full of distinct pubkeys, which equals MAX_PLAYERS).
 * Idempotent: same (pubkey, token) pair is a no-op.
 * If the pubkey was previously bound to a different session_token, the
 * registry entry is rebound to the new token (token rotation across
 * reconnects). The caller is responsible for any state migration on the
 * server_player_t side. */
bool registry_register_pubkey(world_t *w, const uint8_t pubkey[32],
                              const uint8_t session_token[8]);
/* Find an existing live slot that the incoming player may reattach. Identity
 * classes never bridge: anonymous matches anonymous; verified matches only a
 * finalized source with the exact same pubkey. `out_identity_conflict` is set
 * when the token exists but belongs to an incompatible identity. */
int server_find_session_reattach_slot(
    const world_t *w,
    int player_idx,
    bool *out_identity_conflict);
bool server_player_can_use_pubkey_persistence(const server_player_t *sp);
bool server_finalize_pubkey_identity(world_t *w, int player_idx);

typedef struct {
    uint8_t token[8];
    char callsign[8];
    bool has_callsign;
    uint16_t protocol_version;
    bool has_protocol_version;
} server_session_message_t;

typedef struct {
    bool accepted;
    bool same_pubkey;
    bool conflicting_pubkey;
    uint8_t pubkey[32];
} server_pubkey_register_result_t;

typedef enum {
    SERVER_PUBKEY_PROOF_OK = 0,
    SERVER_PUBKEY_PROOF_MALFORMED,
    SERVER_PUBKEY_PROOF_NO_REGISTRATION,
    SERVER_PUBKEY_PROOF_NO_CHALLENGE,
    SERVER_PUBKEY_PROOF_CHALLENGE_REPLAY,
    SERVER_PUBKEY_PROOF_PUBKEY_MISMATCH,
    SERVER_PUBKEY_PROOF_SESSION_MISMATCH,
    SERVER_PUBKEY_PROOF_LEGACY_VERSION,
    SERVER_PUBKEY_PROOF_BAD_SIGNATURE
} server_pubkey_proof_status_t;

typedef struct {
    server_pubkey_proof_status_t status;
    bool verified;
} server_pubkey_proof_result_t;

typedef enum {
    SERVER_LEGACY_SAVE_CLAIM_MALFORMED = 0,
    SERVER_LEGACY_SAVE_CLAIM_DISABLED,
} server_legacy_save_claim_status_t;

typedef struct {
    server_legacy_save_claim_status_t status;
} server_legacy_save_claim_result_t;

bool server_parse_session_message(const uint8_t *data, int len,
                                  server_session_message_t *out);
bool server_session_protocol_compatible(
    const server_session_message_t *msg);
bool server_apply_session_message(world_t *w, int player_idx,
                                  const server_session_message_t *msg);
/* Create a server-owned session token (used by headless bot players).
 * On entropy failure the token and all live identity state are cleared,
 * `connected` remains false, and the caller must not spawn a ship. */
bool server_player_start_generated_session(server_player_t *sp);
/*
 * Bind a headless server bot to a durable PLAYER principal. Identity is
 * derived from operator-held station secret material plus the logical bot
 * ordinal, never from its transient player slot or home station.
 */
bool server_finalize_generated_bot_identity(
    world_t *w, int player_idx, uint32_t logical_bot_ordinal);
#define SERVER_PUBKEY_PROOF_TIMEOUT_SECONDS 5.0f
bool server_dispatch_register_pubkey_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_pubkey_register_result_t *out);
bool server_issue_player_challenge(
    server_player_t *sp, uint8_t out[PUBKEY_PROOF_CHALLENGE_SIZE]);
bool server_verify_player_proof(
    server_player_t *sp, const uint8_t *data, int len,
    server_pubkey_proof_result_t *out);
bool server_dispatch_pubkey_proof_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_pubkey_proof_result_t *out);
/*
 * Classify the retired arbitrary-basename legacy-save claim wire value.
 * A well-framed packet reports DISABLED and is always rejected. The const
 * world boundary is deliberate: this dispatcher cannot alter authoritative
 * state and performs no filesystem work.
 */
bool server_dispatch_legacy_save_claim_message(
    const world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_legacy_save_claim_result_t *out);
/* Issue one fresh challenge for a connected transport. `out` and the
 * player's challenge state are fully cleared on entropy failure. */
bool server_issue_pubkey_challenge(
    world_t *w,
    int player_idx,
    uint8_t out[PUBKEY_PROOF_CHALLENGE_SIZE]);
/* A pubkey may be used as durable identity only after its transport-bound
 * challenge has been consumed successfully. `out` is cleared on failure. */
bool server_player_copy_verified_pubkey(
    const server_player_t *sp,
    uint8_t out[32]);
/* Advance the shared pre-session/proof deadline. Returns true exactly when
 * an incomplete authentication attempt has expired. Token-only sessions and
 * completed pubkey proofs are not timed by this helper. */
bool server_player_tick_auth_timeout(
    server_player_t *sp,
    float elapsed_seconds);
const char *server_pubkey_proof_status_name(
    server_pubkey_proof_status_t status);
/* Fatal protocol mismatches are closed immediately instead of consuming the
 * proof retry window. */
bool server_pubkey_proof_status_requires_disconnect(
    server_pubkey_proof_status_t status);

/* Layer A.3 of #479 — signed-action verification.
 *
 * Reasons a signed action can be rejected. SIGNED_ACTION_OK means the
 * caller may proceed to dispatch the action and update last_signed_nonce.
 * Anything else: silently drop on the wire path; tests inspect the code
 * to assert the rejection reason. */
typedef enum {
    SIGNED_ACTION_OK = 0,
    SIGNED_ACTION_REJECT_NO_PUBKEY,         /* connection has not registered a pubkey */
    SIGNED_ACTION_REJECT_MALFORMED,         /* short message / bad payload_len */
    SIGNED_ACTION_REJECT_BAD_SIG,           /* Ed25519 verify failed */
    SIGNED_ACTION_REJECT_REPLAY,            /* nonce <= last_signed_nonce */
    SIGNED_ACTION_REJECT_UNKNOWN_TYPE       /* action_type out of range */
} signed_action_result_t;

/* Pure verification: parses (data,len), looks up the pubkey for `player_idx`,
 * verifies the Ed25519 signature, and checks the nonce against the player's
 * last_signed_nonce. On SIGNED_ACTION_OK, fills *out_action_type, *out_nonce,
 * and *out_payload (= pointer into `data`) so the caller can dispatch. Does
 * NOT mutate the world; updating last_signed_nonce is the dispatcher's job
 * after the action lands successfully.
 *
 * Used by both server/main.c (live wire path) and the test harness. */
signed_action_result_t signed_action_verify(const world_t *w, int player_idx,
                                            const uint8_t *data, int len,
                                            uint8_t *out_action_type,
                                            uint64_t *out_nonce,
                                            const uint8_t **out_payload,
                                            uint16_t *out_payload_len);
float signal_strength_at(const world_t *w, vec2 pos);
void spatial_grid_build(world_t *w);
#if defined(SIGNAL_SPATIAL_GRID_TESTING)
/* Fail exactly one spatial-grid allocation after this many successful
 * spatial-grid allocations. Test-only: production builds expose no hook. */
void spatial_grid_test_fail_allocation_after(uint32_t successful_allocations);
void spatial_grid_test_clear_allocation_failure(void);
#endif
void ledger_credit_supply(station_t *st, const uint8_t *token, float ore_value);
float ledger_credit_supply_amount(station_t *st, const uint8_t *token, float ore_value);

/* Nav API — canonical declarations in sim_nav.h.
 * Repeated here because sim_nav.h includes game_sim.h (circular).
 * Client code (client/) includes game_sim.h but not sim_nav.h. */
int nav_get_player_path(int player_id, vec2 *out_waypoints, int max_count, int *out_current);
int nav_compute_path(const world_t *w, vec2 start, vec2 goal, float clearance,
                     vec2 *out_waypoints, int max_count);
bool nav_segment_clear(const world_t *w, vec2 start, vec2 goal, float clearance);
void station_rebuild_all_nav(const world_t *w);
void rebuild_signal_chain(world_t *w);

/* Ring rotation dynamics: each populated ring can carry a small ambient
 * drift bias via arm_speed[], while cross-ring spokes add equal-and-opposite
 * angular spring torque and viscous drag. The station's silhouette is
 * therefore an emergent property of its spoke graph plus seeded drift:
 * adding/removing a producer or hopper visibly retorques the rings. */
void step_station_ring_dynamics(world_t *w, float dt);

/* Pairwise station jostling — when two stations crowd into each
 * other's "personal space" (dock_radius × STATION_PERSONAL_SPACE_FACTOR),
 * a soft repulsion nudges them apart. High drag settles them
 * within a couple seconds, no permanent oscillation. Slow enough
 * to feel like "stations finding their place" rather than physics. */
void step_station_jostle(world_t *w, float dt);
bool can_place_outpost(const world_t *w, vec2 pos);
/* Plans replace the previous shared blueprint. Physical placement does not. */
enum {
    OUTPOST_PLAN_TOO_CLOSE = -1,
    OUTPOST_PLAN_NO_SIGNAL = -2,
    OUTPOST_PLAN_TOO_DEEP = -3,
    OUTPOST_PLAN_FULL = -4,
};
int outpost_plan_slot(const world_t *w, vec2 pos);
void begin_module_construction(world_t *w, station_t *st, int station_idx, module_type_t type);
void begin_module_construction_at(world_t *w, station_t *st, int station_idx, module_type_t type, int ring, int slot);
/* Deliver build material from `ship` (player or NPC) into modules at
 * this station awaiting supply. `filter` restricts which commodity may
 * be consumed; pass COMMODITY_COUNT to allow any. The filter prevents
 * "deliver ingots only" from also draining frames into a half-built
 * module behind the player's back. */
/* Returns the credit owed to the ship for materials it donated to
 * AWAITING_SUPPLY scaffolds. Caller pays via ledger_earn / equivalent.
 * Materials drawn from station inventory (NPC-side restock) are NOT
 * counted — those were already paid for at intake. */
float step_module_delivery(world_t *w, station_t *st, int station_idx,
                           ship_t *ship, commodity_t filter);

/* Backfill every active station's manifest from its seeded float
 * inventory (RECIPE_LEGACY_MIGRATE units, deterministic per-station
 * origin). Idempotent: skips zero-inventory commodities and only adds
 * units the manifest doesn't already represent. world_reset leaves
 * manifests pristine so tests stay clean; this is the seed path that
 * both the dedicated server (after world_load fails) and the singleplayer
 * embedded server (after world_reset) call so the manifest-only TRADE
 * picker surfaces the seed stock. */
void world_seed_station_manifests(world_t *w);
int spawn_scaffold(world_t *w, module_type_t type, vec2 pos, int owner);
typedef struct {
    int units[COMMODITY_COUNT];
} shipyard_bill_t;

bool shipyard_hull_bill(hull_class_t hull_class, shipyard_bill_t *out_bill);
bool shipyard_bill_for_ship(const ship_t *ship, hull_class_t target, shipyard_bill_t *out);
/* Compatibility projection for callers that only display the legacy three
 * materials. New commission code must use shipyard_hull_bill(). */
bool shipyard_hull_cost(hull_class_t hull_class, int *out_frames,
                        int *out_lasers, int *out_tractors);
bool shipyard_can_commission_hull(const station_t *st, hull_class_t hull_class);
bool shipyard_queue_ship_commission(world_t *w, int station_idx, int owner,
                                    hull_class_t hull_class);
/* Rebuild transient birth-fragment slots from persisted stable pubs. */
bool world_ship_birth_rebind_saved_assemblies(world_t *w);
bool world_ship_birth_saved_assemblies_valid(const world_t *w);
/* fragment_pubs_3x32 points to SHIP_BIRTH_PROOF_FRAGMENT_COUNT consecutive
 * 32-byte public keys. Keep the byte matrix opaque at this API boundary:
 * qualifying a pointer-to-array is not ISO C11-compatible before C23. */
bool ship_birth_proof_compute_v1(
    const void *fragment_pubs_3x32,
    const uint8_t fragment_grades[SHIP_BIRTH_PROOF_FRAGMENT_COUNT],
    uint8_t soul_pub_out[32],
    uint8_t material_root_out[32]);
ship_asset_t *world_ship_asset_by_id(world_t *w, uint32_t asset_id);
const ship_asset_t *world_ship_asset_by_id_const(const world_t *w, uint32_t asset_id);
ship_asset_t *world_ship_asset_mint(world_t *w, hull_class_t hull_class,
                                    const actor_principal_t *owner_principal,
                                    int custody_station,
                                    ship_asset_provenance_t provenance,
                                    bool loaner, int build_station);
int world_station_stored_hull_count(const world_t *w, int station_idx,
                                    hull_class_t hull_class);
void world_refresh_station_hull_inventories(world_t *w);
void world_refresh_station_physical_inventories(world_t *w);
bool world_ship_asset_sync_from_player(world_t *w, server_player_t *sp);
bool world_ship_asset_sync_from_npc(world_t *w, int npc_slot);
bool world_player_release_ship_asset(world_t *w, int player_slot);
bool world_rebind_player_slot_refs(world_t *w,
                                   int dst_slot,
                                   int src_slot);
bool world_player_transfer_ship_state(world_t *w, int dst_slot, int src_slot);
bool ship_asset_claim_for_player(world_t *w, int player_slot, int station_idx);
int ship_asset_claim_for_npc(world_t *w, int station_idx, npc_role_t role);
int ship_asset_launch_fly_worker(world_t *w, ship_asset_t *asset, int station);
const fly_purchase_t *world_fly_purchase_reserve(world_t*, const uint8_t id[32],
    const uint8_t wallet[32], int station);
const fly_purchase_t *world_fly_purchase_grant(world_t *w,
    const uint8_t id[32], const uint8_t wallet[32], const uint8_t signature[64], int station);
bool world_fly_purchases_valid(const world_t *w);
bool world_fly_worker_credits(const world_t *w, uint32_t asset_id, double *out);
bool shipyard_queue_station_hull_request(world_t *w, int requester_station,
                                         hull_class_t hull_class);
bool world_ship_assets_ensure_legacy_bindings(world_t *w);
/* Fresh-start integration only: rebuild reset-time genesis hull ownership
 * after a persisted station catalog has established final actor IDs. */
bool world_reseed_genesis_ship_assets(world_t *w);
int spawn_cargo_pod(world_t *w, vec2 pos, vec2 vel, commodity_t commodity,
                    uint16_t quantity, cargo_pod_kind_t kind);
int spawn_cargo_pod_with_manifest(world_t *w, vec2 pos, vec2 vel,
                                  commodity_t commodity,
                                  const cargo_unit_t *units,
                                  uint16_t unit_count,
                                  cargo_pod_kind_t kind);
int spawn_cargo_pod_with_manifest_deterministic(world_t *w, vec2 pos,
                                                vec2 vel,
                                                commodity_t commodity,
                                                const cargo_unit_t *units,
                                                uint16_t unit_count,
                                                cargo_pod_kind_t kind,
                                                float rotation,
                                                float spin);
int world_ensure_starter_frame_pods(world_t *w);
bool world_is_prospect_shell_reserve(const world_t *w, const cargo_pod_t *pod);
int world_ensure_starter_laser_module_reserve(world_t *w);
/* Returns the existing marker slot (active order or consumed tombstone), or
 * seeds the one-time order only while the exact opening reserve is untouched. */
int world_ensure_starter_mining_refit_work_order(world_t *w);
void cargo_pod_set_shell_frame(cargo_pod_t *pod, const cargo_unit_t *frame);
bool cargo_pod_fold_shell_to_frame(cargo_pod_t *pod);
bool cargo_pod_take_manifest_unit(cargo_pod_t *pod, commodity_t commodity,
                                  cargo_unit_t *out_unit);
void step_station_cargo_pod_tractors(world_t *w, float dt);
int ship_towed_pods_manifest_count(const world_t *w, const ship_t *ship,
                                   commodity_t commodity);
bool ship_towed_pods_take_manifest_unit(world_t *w, ship_t *ship,
                                        commodity_t commodity,
                                        cargo_unit_t *out_unit);

/*
 * World-save decode results are stable operator/fuzz-replay vocabulary.
 * Keep the numeric values and names append-only.
 */
typedef enum {
    WORLD_LOAD_RESULT_OK = 0,
    WORLD_LOAD_RESULT_INVALID_ARGUMENT = 1,
    WORLD_LOAD_RESULT_IO = 2,
    WORLD_LOAD_RESULT_TOO_LARGE = 3,
    WORLD_LOAD_RESULT_TRUNCATED = 4,
    WORLD_LOAD_RESULT_CHECKSUM = 5,
    WORLD_LOAD_RESULT_UNSUPPORTED_VERSION = 6,
    WORLD_LOAD_RESULT_MALFORMED = 7,
    WORLD_LOAD_RESULT_TRAILING_DATA = 8,
    WORLD_LOAD_RESULT_OUT_OF_MEMORY = 9,
} world_load_result_t;

/*
 * Accepted world saves have one unbounded-by-runtime station-manifest count
 * per fixed station slot (u16 on disk), plus bounded NPC/asset manifests.
 * A manifest row is largest when all receipt-chain slots are populated.
 * The remaining fixed-width payload is sourced from fixed-capacity world_t
 * members and is conservatively covered by sizeof(world_t); four u32s cover
 * the save header and CRC trailer framing outside that state.
 */
#define WORLD_SAVE_SHIP_MANIFEST_MAX_UNITS 512u
#define WORLD_SAVE_MAX_MANIFEST_ROW_BYTES \
    ((uint64_t)sizeof(cargo_unit_t) + (uint64_t)sizeof(uint8_t) + \
     (uint64_t)CARGO_RECEIPT_CHAIN_MAX_LEN * \
         (uint64_t)sizeof(cargo_receipt_t))
#define WORLD_SAVE_MAX_DYNAMIC_MANIFEST_ROWS \
    ((uint64_t)MAX_STATIONS * (uint64_t)UINT16_MAX + \
     (uint64_t)(MAX_NPC_SHIPS + MAX_SHIP_ASSETS) * \
         (uint64_t)WORLD_SAVE_SHIP_MANIFEST_MAX_UNITS)
#define WORLD_SAVE_FORMAT_MAX_BYTES \
    ((uint64_t)sizeof(world_t) + \
     WORLD_SAVE_MAX_DYNAMIC_MANIFEST_ROWS * \
         WORLD_SAVE_MAX_MANIFEST_ROW_BYTES + \
     4u * (uint64_t)sizeof(uint32_t))
#define WORLD_SAVE_MAX_BYTES \
    (WORLD_SAVE_FORMAT_MAX_BYTES < (uint64_t)LONG_MAX \
         ? WORLD_SAVE_FORMAT_MAX_BYTES \
         : (uint64_t)LONG_MAX)

bool world_save(const world_t *w, const char *path);
/* Deep, allocation-independent copy used by background persistence. */
world_t *world_snapshot_clone_create(const world_t *source);
void world_snapshot_clone_destroy(world_t *snapshot);
/*
 * Both entry points synchronously decode through the same seekable-stream
 * implementation. world_load_bytes borrows `bytes` only for the duration of
 * the call. The bool world_load wrapper remains for existing callers.
 */
const char *world_load_result_name(world_load_result_t result);
world_load_result_t world_load_path(world_t *w, const char *path);
world_load_result_t world_load_bytes(
    world_t *w,
    const uint8_t *bytes,
    size_t size);
bool world_load(world_t *w, const char *path);
#if defined(SIGNAL_SAVE_TESTING)
/* Emits the exact pre-principal v80 contract/delivery ownership layout. */
bool world_save_legacy_v80_for_test(
    const world_t *w,
    const char *path);
/* Emits the exact v81 raw cargo-pod player-slot tow layout. */
bool world_save_legacy_v81_for_test(
    const world_t *w,
    const char *path);
bool world_save_legacy_v89_for_test(const world_t *w, const char *path);
bool world_save_legacy_v88_for_test(const world_t *w, const char *path);
bool world_save_legacy_v84_for_test(const world_t *w, const char *path);
#endif
/* Apply stock migrations that are keyed only by the decoded save version.
 * Kept separate from binary decoding so compatibility policy is directly
 * testable without forging a current payload under an older schema tag. */
void world_apply_starter_stock_migrations(world_t *w, uint32_t version);
/* v51 cargo-in-space schema migration: tag untagged furnaces by
 * station-furnace-count heuristic and auto-spawn missing output
 * hoppers in free outer-ring slots. Run automatically by world_load
 * for v50 saves; exposed so tests can exercise directly. Idempotent. */
void world_apply_cargo_schema_migration(world_t *w);
/* Station catalog — per-station identity persistence (sim_catalog.c).
 * load_all returns -1 on a hard current-format identity failure. */
int  station_catalog_load_all(station_t *stations, int max, const char *dir);
bool station_catalog_save_all(const station_t *stations, int count, const char *dir);
bool player_save(const server_player_t *sp, const char *dir, int slot);
typedef enum {
    PLAYER_SAVE_CREATE_OK = 0,
    PLAYER_SAVE_CREATE_DESTINATION_CONFLICT,
    PLAYER_SAVE_CREATE_IO_FAILURE,
} player_save_create_result_t;
/*
 * Recovery-only publication primitive. The final canonical filename must not
 * exist at the atomic publish point; it is never replaced.
 */
player_save_create_result_t player_save_no_replace(
    const server_player_t *sp, const char *dir, int slot);
bool player_load(server_player_t *sp, world_t *w, const char *dir, int slot);
bool player_load_by_token(server_player_t *sp, world_t *w, const char *dir,
                          const uint8_t token[8]);
/* Layer A.4 of #479 — load a player save keyed by pubkey. Returns true
 * on hit. Searches <dir>/pubkey/<base58(pubkey)>.sav. */
bool player_load_by_pubkey(server_player_t *sp, world_t *w, const char *dir,
                           const uint8_t pubkey[32]);
/* Compute the on-disk save path for this player. See sim_save.c. */
bool player_save_path(char *out, size_t outlen, const char *dir,
                      const server_player_t *sp, int slot);
/* Cross-module sim helpers — defined in game_sim.c, used by sim_*.c. */
void anchor_ship_in_station(server_player_t *sp, world_t *w);
asteroid_tier_t max_mineable_tier(int mining_level);
int mining_required_level_for_commodity(commodity_t commodity);
bool mining_level_can_fracture_asteroid(int mining_level, const asteroid_t *asteroid);
/* Station traffic waypoints:
 *   entry    = outside mouth of the outermost ring's open roadway
 *   approach = inner dock lane nearest the caller
 *   exit     = inner dock lane first when needed, then entry lane out
 */
vec2 station_entry_target(const station_t *st, vec2 from);
vec2 station_approach_target(const station_t *st, vec2 from);
vec2 station_exit_target(const station_t *st, vec2 from);
void player_apply_launch_impulse(server_player_t *sp, const station_t *st,
                                 int player_slot, bool infer_berth);
vec2 player_launch_clear_position(const world_t *w, int player_slot,
                                  const station_t *st, const ship_t *ship,
                                  vec2 away);
void emit_event(world_t *w, sim_event_t ev);
void sim_emit_interaction(world_t *w, sim_interaction_t interaction);
/* Station-local ledger economy */
float ledger_balance(const station_t *st, const uint8_t *token);
/* Resolve the canonical 32-byte ledger key used by token-based callers.
 * This is also the key recorded in durable TRADE payloads. */
void ledger_pubkey_from_token(const uint8_t token[8], uint8_t out[32]);
/* Net currency a station has issued, derived from the ledger as
 * -Σ(balance) over all entries. Replaces the old stored credit_pool
 * field; conservation is now structural. */
float station_credit_pool(const station_t *st);
void ledger_earn(station_t *st, const uint8_t *token, float amount);
void ledger_credit_supply(station_t *st, const uint8_t *token, float ore_value);
/* Like ledger_credit_supply but returns the actual amount credited
 * (post 35% smelt cut). Use when emitting +N popup events so they
 * reflect what the player actually got. */
float ledger_credit_supply_amount(station_t *st, const uint8_t *token, float ore_value);
/* Returns false if the player can't afford `amount` at this station;
 * otherwise debits the ledger and bumps the ship's stat_credits_spent. */
bool ledger_spend(station_t *st, const uint8_t *token, float amount, ship_t *ship);
/* Always-succeeds debit for unrefusable services (spawn, repair).
 * Allows the balance to go negative (debt). */
void ledger_force_debit(station_t *st, const uint8_t *token, float amount, ship_t *ship);
/* Full-price transfer from credit_pool to a ledger entry. Used by
 * NPC haulers (and any future caller) to pay the contract value at
 * delivery time, with no smelt cut applied. */
void ledger_earn_from_pool(station_t *st, const uint8_t *token, float amount);

/* ---- PubKey-based ledger API (#257 #479) ---- */
/* New ledger functions keyed by player pubkey (32B) instead of session
 * token (8B). Relationships survive session-token rotation. */
int ledger_find_or_create_by_pubkey(station_t *st, const uint8_t pubkey[32]);
float ledger_balance_by_pubkey(const station_t *st, const uint8_t pubkey[32]);
void ledger_sanitize_station(station_t *st);
void ledger_earn_by_pubkey(station_t *st, const uint8_t pubkey[32], float amount);
bool world_migrate_legacy_ledger_to_pubkey(
    world_t *w,
    const uint8_t session_token[8],
    const uint8_t pubkey[32]);
bool ledger_spend_by_pubkey(station_t *st, const uint8_t pubkey[32], float amount, ship_t *ship);
void ledger_force_debit_by_pubkey(station_t *st, const uint8_t pubkey[32], float amount, ship_t *ship);
void ledger_credit_supply_by_pubkey(station_t *st, const uint8_t pubkey[32], float ore_value);
/* Same as ledger_credit_supply_by_pubkey but returns the supplier-share
 * actually credited (after the 35% station cut). Use this when callers
 * need to emit accurate +N UI events. */
float ledger_credit_supply_amount_by_pubkey(station_t *st, const uint8_t pubkey[32], float ore_value);
void ledger_record_ore_sold(station_t *st, const uint8_t pubkey[32], uint32_t ore_units, uint8_t commodity);
void ledger_record_dock(station_t *st, const uint8_t pubkey[32], uint64_t tick);

/* Signal channel — station broadcast log (#316). */
uint64_t signal_channel_post(world_t *w, int sender_station, const char *text, const char *audio_url);
const signal_channel_msg_t *signal_channel_at(const world_t *w, int i);
void signal_chain_set_disk_enabled(bool enabled);
#ifdef SIGNAL_SAVE_TESTING
void signal_chain_test_set_write_failure(bool enabled);
#endif

/* Replay the on-disk hash chain into the world's signal_channel ring
 * buffer at server boot. Idempotent — safe to call once after world
 * init. Reads the authenticated bounded tail written by
 * signal_channel_post. */
void signal_chain_load(world_t *w);
/* Maps a producer commodity to the module type that fabricates it.
 * Returns MODULE_COUNT for raw ore / unknown inputs. Test-exposed; the
 * sim only calls it from shipyard_intake_rate. */
module_type_t producer_module_for_commodity(commodity_t c);
void player_seed_credits(server_player_t *sp, world_t *w);
void fracture_asteroid(world_t *w, int idx, vec2 outward_dir, int8_t fractured_by);
/* Scaffold progress in whole frames. Progress is stored as a float
 * fraction for the save and wire formats, but adding 1/48 one frame at a
 * time drifts to 0.99999958 after 48 frames, which left scaffolds one
 * frame short forever. Delivery math counts whole frames through these
 * helpers, and progress is always a whole-frame fraction. */
static inline int scaffold_units_total(void) {
    return (int)lroundf(SCAFFOLD_MATERIAL_NEEDED);
}

static inline int scaffold_units_delivered(const station_t *st) {
    int units = (int)lroundf(st->scaffold_progress * SCAFFOLD_MATERIAL_NEEDED);
    if (units < 0) return 0;
    return units > scaffold_units_total() ? scaffold_units_total() : units;
}

static inline int scaffold_units_needed(const station_t *st) {
    return scaffold_units_total() - scaffold_units_delivered(st);
}

static inline float scaffold_progress_for_units(int units) {
    if (units >= scaffold_units_total()) return 1.0f;
    return units <= 0 ? 0.0f : (float)units / SCAFFOLD_MATERIAL_NEEDED;
}

/* How an outpost scaffold was completed; recorded in its commissioning
 * chain event. */
typedef enum {
    OUTPOST_COMPLETION_PLAYER_DELIVERY = 1, /* a player's frames finished it */
    OUTPOST_COMPLETION_NPC_DELIVERY    = 2, /* an NPC hauler finished it */
    OUTPOST_COMPLETION_VIRTUAL_SUPPLY  = 3, /* frontier supply, no delivery */
} outpost_completion_t;

/* Record a newly planted outpost in its own chain log: the founder and
 * whether the founder is a verified player, fixed at planting. Call after
 * station_authority_init_outpost. */
void outpost_record_planted(world_t *w, station_t *st, int station_idx,
                            bool founder_is_player);

/* Complete an outpost scaffold. `completion` and `completed_by` (the
 * delivering player's verified pubkey, or NULL) go into the signed
 * CHAIN_EVT_OUTPOST_COMMISSIONED event in the outpost's own log. */
void activate_outpost(world_t *w, int station_idx,
                      outpost_completion_t completion,
                      const uint8_t completed_by[32]);

#define DOCK_APPROACH_RANGE 300.0f
#define DOCK_BERTH_OFFSET 55.0f
static inline float station_dock_range_sq(const station_t *st) {
    float range = DOCK_APPROACH_RANGE;
    if (station_has_yard_berths(st))
        range = fmaxf(range, station_collision_envelope_radius(st) + DOCK_BERTH_OFFSET);
    return range * range;
}

/* Hopper/furnace constants — shared between game_sim.c and sim_production.c */
#define HOPPER_PULL_RANGE 300.0f    /* furnace attracts fragments from this far */

/* Hard ceiling on a fragment's speed. Fracture inheritance, rock-on-rock
 * collisions and released band energy all compound without one, and a single
 * rock can end up crossing the whole belt. Set high enough that ordinary
 * towing and the intentional slingshot keep their feel below it. */
#define ASTEROID_MAX_SPEED 480.0f
#define HOPPER_INTAKE_STAGING_RANGE 132.0f /* pod must be at the tagged intake mouth */

/* Cargo-pod module tractor tuning. Economic custody does not create a
 * long-range physical beam: docks and hoppers both obey their real reach. */
#define CARGO_POD_DOCK_TRACTOR_RANGE (HOPPER_PULL_RANGE * 1.65f)
#define CARGO_POD_STATION_TRANSFER_RANGE (STATION_RING_RADIUS[3] * 2.25f)
#define CARGO_POD_SECURITY_HOLD_SECONDS 0.25f
static inline tractor_beam_t cargo_pod_module_tractor_beam(float range) {
    return tractor_tow_beam(range, 0.0f);
}

static inline float cargo_pod_module_tractor_range(module_type_t module_type) {
    if (module_type == MODULE_DOCK) return CARGO_POD_DOCK_TRACTOR_RANGE;
    module_kind_t kind = module_kind(module_type);
    if (kind == MODULE_KIND_PRODUCER || kind == MODULE_KIND_SHIPYARD)
        return CARGO_POD_STATION_TRANSFER_RANGE;
    return HOPPER_PULL_RANGE;
}

static inline float cargo_pod_module_tractor_range_for_pod(
    module_type_t module_type,
    const cargo_pod_t *pod) {
    (void)pod;
    return cargo_pod_module_tractor_range(module_type);
}

/* True only after a pod has physically reached its resolved module-local
 * hold anchor. Assignment alone is not delivery. */
bool cargo_pod_module_tractor_arrived(const world_t *w,
                                      const cargo_pod_t *pod,
                                      int station_idx,
                                      int module_idx);

/* Resolve the canonical visible tractor emitter on the module surface facing
 * the current target. Server interaction publication and client rendering
 * both call this so rotating rings cannot make the field line drift into
 * empty space or pass through the module body. */
bool station_module_tractor_emitter(const world_t *w,
                                    int station_idx,
                                    int module_idx,
                                    vec2 target_pos,
                                    vec2 *out_emitter);

/* Resolve interaction endpoints against the current ECS snapshot. Entity
 * bindings remain authoritative while serialized coordinates are fallbacks
 * for entity-less visuals. Module sources use the shared surface geometry. */
bool sim_interaction_resolve_live_endpoints(const world_t *w,
                                            const sim_interaction_t *interaction,
                                            vec2 *out_source,
                                            vec2 *out_target);

/* Resolve the current module-local pod-center hold anchor. This is the
 * physical capture/parking target, including stable per-pod slot offsets;
 * it is deliberately not the visible tractor emitter. */
bool cargo_pod_module_tractor_anchor(const world_t *w,
                                     const cargo_pod_t *pod,
                                     int station_idx,
                                     int module_idx,
                                     vec2 *out_anchor);

#endif /* GAME_SIM_H */
