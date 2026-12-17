/*
 * client.h -- Shared types and declarations for the Signal Space Miner
 * game client.  Included by main.c, station_ui.c, and hud.c.
 */
#ifndef CLIENT_H
#define CLIENT_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "math_util.h"
#include "types.h"
#include "commodity.h"
#include "ship.h"
#include "economy.h"
#include "asteroid.h"
#include "game_sim.h"
#include "local_server.h"
#include "net.h"
#include "net_latency.h"
#include "net_turn.h"
#include "episode.h"
#include "story_loop.h"
#include "hud_attention.h"
#include "music.h"
#include "identity.h"
#include "trade_paging.h"
#include "npc_radio.h"
#include "public_actor_presentation.h"
#include "reconciliation_diagnostics.h"

static inline void client_session_pseudo_pubkey(const uint8_t token[8], uint8_t out[32]) {
    memset(out, 0, 32);
    if (token) memcpy(out, token, 8);
}

static inline float client_death_spin_dir(uint32_t seed) {
    seed ^= seed >> 16;
    seed *= 0x7FEB352Du;
    seed ^= seed >> 15;
    seed *= 0x846CA68Bu;
    seed ^= seed >> 16;
    return (seed & 1u) ? 1.0f : -1.0f;
}

static inline uint32_t client_death_spin_float_bits(float value) {
    uint32_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

/* Sokol headers (declarations only -- SOKOL_IMPL is in main.c) */
#include "sokol_app.h"
#include "sokol_gfx.h"
#include "sokol_gl.h"
#include "sokol_debugtext.h"

/* In-world death aftermath timing. The stats/video milestone is separate;
 * these values control how long the crash remains visible in the world. */
#define DEATH_CINEMATIC_WARNING_SEC       3.2f
#define DEATH_CINEMATIC_WORLD_PHASE_SEC   5.5f
#define DEATH_CINEMATIC_FADE_TO_BLACK_SEC 6.5f

/* ------------------------------------------------------------------ */
/* Station docked view enum                                           */
/* ------------------------------------------------------------------ */
/* The docked UI is a small set of station panels driven by descriptors.
 * Every visible panel has its own label, visibility rule, renderer,
 * input handler, and legend text so the tab strip and controls cannot
 * drift apart. There is no STATUS / NETWORK / GRADES tab: persistent
 * ship, balance, and signal info live in the station header or SHIP panel. */

typedef enum {
    STATION_VIEW_DOCK = 0,       /* ship panel: repair / refit / current ship state */
    STATION_VIEW_TRADE,          /* market: buy / sell cargo */
    STATION_VIEW_WORK,           /* dispatch: contracts and routing */
    STATION_VIEW_HISTORY,        /* signed route/station history summaries */
    STATION_VIEW_YARD,           /* fabrication: kits + construction queue */
    STATION_VIEW_COUNT,
} station_view_t;

/* ------------------------------------------------------------------ */
/* Station UI state (computed per frame when docked)                   */
/* ------------------------------------------------------------------ */

typedef struct {
    const station_t* station;
    int hull_now;
    int hull_max;
    int repair_cost;
    /* Per-upgrade module accounting. Real cost is the modules
     * themselves; credit_cost is what the dock charges to fill the
     * gap from its inventory. units_in_cargo + units_at_station
     * must be >= units_needed for the upgrade to fire. */
    int mining_units_needed, mining_units_in_cargo, mining_units_at_station, mining_credit_cost;
    int hold_units_needed,   hold_units_in_cargo,   hold_units_at_station,   hold_credit_cost;
    int tractor_units_needed,tractor_units_in_cargo,tractor_units_at_station,tractor_credit_cost;
    bool can_repair;
    bool can_upgrade_mining;
    bool can_upgrade_hold;
    bool can_upgrade_tractor;
    /* Repair-kit availability for the [R] row. ship_kits + station_kits
     * are floor counts (whole HP that can be applied); kits_short_by is
     * how many HP the local supply can't cover for a full repair. */
    int ship_kits;
    int station_kits;
    int kits_short_by;
} station_ui_state_t;

typedef bool (*station_panel_visible_fn)(const station_t *station);
typedef void (*station_panel_draw_fn)(const station_ui_state_t *ui,
                                      float cx, float cy, float inner_w,
                                      bool compact);
typedef void (*station_panel_input_fn)(input_intent_t *intent);

typedef struct {
    station_view_t           view;
    const char              *label;
    const char              *legend;
    station_panel_visible_fn visible_fn;
    station_panel_draw_fn    draw_fn;
    station_panel_input_fn   input_fn;
} station_panel_descriptor_t;

const station_panel_descriptor_t *station_panel_descriptor(station_view_t view);
bool station_panel_visible(const station_panel_descriptor_t *panel,
                           const station_t *station);
int station_panel_visible_count(const station_t *station);
const station_panel_descriptor_t *station_panel_visible_at(
    const station_t *station, int visible_index);
station_view_t station_panel_first_visible(const station_t *station);
station_view_t station_panel_next_visible(station_view_t current,
                                          const station_t *station,
                                          int direction);
bool station_panel_legend_text(station_view_t view,
                               const station_t *station,
                               char *out,
                               size_t out_size);
bool station_laser_refit_summary(char *out, size_t out_size);
bool station_production_summary(char *out, size_t out_size);
bool station_credit_perception_summary(char *out, size_t out_size);
bool station_remembered_work_summary(char *out, size_t out_size);
void station_panel_sample_current(input_intent_t *intent);
enum { YARD_HULL_COUNT = 10, YARD_KIT_COUNT = 9 };
typedef struct {
    sapp_keycode key;
    hull_class_t hull;
} yard_hull_t;
extern const yard_hull_t yard_hulls[YARD_HULL_COUNT];
int station_yard_kits(const station_t *st, module_type_t kits[YARD_KIT_COUNT]);
const char *module_consequence_label(module_type_t type);

enum {
    HAIL_CONVERSATION_NPC_LIMIT = NPC_RADIO_HAIL_CONVERSATION_LIMIT,
    HAIL_CONVERSATION_LINE_LEN = NPC_RADIO_LINE_LEN,
    HAIL_CHOICE_PROMPT_LEN = NPC_RADIO_CHOICE_PROMPT_LEN,
};

typedef npc_radio_hail_entry_t hail_conversation_entry_t;

/* TRADE picker row — single source of truth shared by the picker
 * renderer (station_ui.c) and the input handler (input.c). Both walk
 * the SAME row list so a [1] keypress can never hit a different row
 * than the one drawn on screen. See build_trade_rows() below. */
typedef struct {
    uint8_t        kind;       /* 0 = BUY, 1 = SELL/DELIVER, 2 = PRESENT/UNPACK */
    commodity_t    commodity;
    mining_grade_t grade;
    int            stock;      /* units available on the active side */
    int            quantity;   /* units moved by one row pick */
    int            unit_price; /* per-unit, already grade/prefix adjusted */
    int            total_price;/* unit_price * quantity */
    bool           actionable; /* player can do this transaction right now */
    int            station_stock;   /* this commodity's inventory at station */
    int            station_capacity;/* MAX_PRODUCT_STOCK */
    int            held;            /* player's cargo of this (commodity,grade) */
    int            towed_held;      /* subset of held riding in towed cargo pods */
    int            towed_pod_quantity; /* units in the next whole pod sold by row */
    bool           is_towed_pod;    /* row represents one visible towed pod */
    uint16_t       towed_pod_index; /* world cargo_pods[] index for pod rows */
    bool           is_station_pod;  /* BUY row represents a dock-held pod */
    uint16_t       station_pod_index;
    uint16_t       shipment_id;     /* nonzero when the pod wraps credit cargo */
    uint8_t        pod_selection_token[32]; /* opaque PRESENT selection binding */
    uint8_t        block_reason;    /* see TRADE_BLOCK_* below; 0 if actionable */
    uint8_t        prefix_class;    /* ingot_prefix_t for the row's representative
                                      * unit; INGOT_PREFIX_ANONYMOUS = bulk row. Drives
                                      * the M-/RATi-prefix indicator in the dock UI
                                      * (#prefix-pricing). */
    /* Lineage display fields — surface the provenance metadata that
     * cargo_unit_t already carries so dock rows read as e.g. "from
     * Prospect ep 4422" rather than "ferrite, 12 units". Picked from
     * the FIFO-first matching cargo_unit so the tag reflects what the
     * next transaction would actually move.
     *
     * Both default to 0 / sentinel for rows with no provenance:
     * - rows with no manifest entries
     * - rows whose representative unit has mined_block == 0 (legacy
     *   migrate units, pre-provenance saves)
     * The renderer skips the lineage line when has_lineage is false. */
    bool           has_lineage;
    uint8_t        origin_station_idx;  /* world index of the producing/smelt station */
    uint64_t       mined_block;          /* signal_channel_post tick at mint */
    /* Compact #344 inspect payload for the representative cargo_unit_t
     * behind the visible row. Grade is already a first-class row column;
     * these fields let the row reveal serial, recipe, parent summary,
     * origin, and seal count without opening a separate debug screen. */
    bool           has_inspect;
    uint8_t        inspect_kind;          /* cargo_kind_t */
    uint16_t       inspect_recipe_id;     /* recipe_id_t */
    uint8_t        inspect_chain_len;     /* attached station receipt count, 0 if none */
    uint8_t        inspect_pub[32];
    uint8_t        inspect_parent[32];
} trade_row_t;

/* Why an otherwise-valid row is non-actionable. Drives the status text
 * shown in place of the +/- price when actionable=false. */
enum {
    TRADE_BLOCK_NONE          = 0,
    TRADE_BLOCK_STATION_FULL  = 1, /* sell: station's hopper at capacity */
    TRADE_BLOCK_STATION_EMPTY = 2, /* buy:  station has none on the shelf */
    TRADE_BLOCK_NO_BUYER      = 3, /* sell: this station doesn't consume it */
    TRADE_BLOCK_NO_SELLER     = 4, /* buy:  this station doesn't produce it */
    TRADE_BLOCK_TOW_FULL      = 5, /* buy:  no free tow slot for the pod */
    TRADE_BLOCK_NO_FUNDS      = 6, /* buy:  ledger short for unit price */
    TRADE_BLOCK_NO_CARGO      = 7, /* sell: player carries none of this */
    TRADE_BLOCK_NO_POD_FRAME  = 8, /* buy:  station lacks a frame pod shell */
    TRADE_BLOCK_NO_RECEIPT_SOURCE = 9, /* present: no authoritative source token */
};

/* Build the unified row list for `st` against the player's `ship`.
 * Output is zero-or-more rows in `out[0..count-1]`, capped at `max`
 * (caller passes a TRADE_MAX_ROWS-sized buffer). Returns the count.
 * BUY rows come first, then SELL rows — matches the picker layout.
 * Rows reflect the current station market: station-stocked products for
 * BUY, and matching cargo the player can sell to this station for SELL. */
int build_trade_rows(const station_t *st, const ship_t *ship,
                     trade_row_t out[], int max);
void reset_trade_session_rows(int station_index);
void trade_lineage_close(void);
bool trade_lineage_available(const station_t *st, const ship_t *ship);
bool trade_lineage_selected_text(char *out, size_t out_size);

/* Resolve `page` to a [first, last) row range, treating the BUY→SELL
 * boundary as a hard page break so SELL never shares a page with BUY.
 * Resolves out-of-range pages back to the first page. Returns total_pages via
 * *out_total. Both the picker renderer and input dispatch call this so the
 * visible layout and the [1]..[5] mapping stay locked together. */
void trade_page_range(const trade_row_t *rows, int row_count,
                      int page, int *out_first, int *out_last,
                      int *out_total);

/* ------------------------------------------------------------------ */
/* Client game state                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    bool key_down[KEY_COUNT];
    bool key_pressed[KEY_COUNT];
    bool mobile_auto_pressed;
    int mobile_station_top;
    float tractor_press_time;  /* client monotonic time when Space was pressed */
    bool tractor_press_active;
    bool tractor_press_had_tow; /* a short press releases only an existing tow */
    bool tractor_release_tap_pending;
    double self_destruct_hold_time; /* world time when X press began; 0 = not held */
    bool brake_stop_latched;   /* S/Down hold began while moving; do not reverse */
    bool reverse_thrust_active; /* S/Down hold began while stopped */
} input_state_t;

typedef struct {
    float accumulator;
} runtime_state_t;

#define NET_ACTION_QUEUE_CAP 8
#define NET_INPUT_TIMING_CAP 128

typedef struct {
    float turn, thrust;
    int mining_target_hint;
    bool mine, tractor_hold, boost, reverse_thrust;
} replay_movement_t;

typedef struct {
    uint32_t tick;
    uint16_t input_seq;
    uint16_t input_age;
    float dt;
    float boost_hold_timer;
    replay_movement_t intent;
    vec2 position_before;
    vec2 velocity_before;
} input_replay_frame_t;

typedef struct {
    bool active;
    uint8_t action;
    uint8_t buy_grade;
    int8_t place_station;
    int8_t place_ring;
    int8_t place_slot;
    uint16_t action_id;
    uint16_t first_input_seq;
    float age;
    float resend_timer;
    uint8_t send_count;
} net_action_queue_item_t;

typedef struct {
    uint16_t seq;
    float sent_at;
    uint32_t sent_ms;
    uint32_t target_tick;
    float ping_rtt_at_send;
} net_input_timing_t;

/* Network interpolation is a presentation cache, not an ECS component.
 * Keep only replicated render fields here so snapshots cannot alias or
 * mutate authoritative world.ships storage through npc_ship_t::ship. */
typedef struct {
    bool active;
    npc_role_t role;
    npc_state_t state;
    bool thrusting;
    hull_class_t hull_class;
    vec2 pos;
    vec2 vel;
    float angle;
    int target_asteroid;
    int16_t towed_fragment;
    int16_t towed_scaffold;
    float tint_r;
    float tint_g;
    float tint_b;
    int home_station;
    uint64_t worker_id; /* public fly-worker asset id; 0 = not a purchased worker */
} client_npc_render_state_t;

typedef struct {
    input_state_t input;
    star_t stars[MAX_STARS];
    bool thrusting;
    bool server_thrusting;  /* server-authoritative thrust (for autopilot flames) */
    /* Transient notice for the bottom-center subtitle. Station hails
     * can be long ("Station name: ...MOTD... (balance N cur)"), so the
     * buffer is generous. The HUD wraps it into multiple lines. */
    char notice[320];
    float notice_timer;
    float collection_feedback_ore;
    int collection_feedback_fragments;
    float collection_feedback_timer;
    float tractor_field_expand;     /* client-only visual expansion 0..1 */
    float tractor_field_last_time;  /* world time sampled by renderer */
    /* Floating "+$N" popups spawned on SIM_EVENT_SELL. World-space text
     * that rises and fades over ~1.5s. Yellow for contract-priced sales,
     * grade-tinted otherwise. */
    struct {
        vec2 pos;
        float age;          /* seconds since spawn */
        float life;         /* seconds to live (0 = unused) */
        uint8_t r, g, b;
        char text[16];
    } sell_fx[16];
    /* Floating "-N" damage popups spawned on SIM_EVENT_DAMAGE. World-space
     * red text that rises and fades over ~1.0s. Smaller pool than sell_fx
     * because hits are less frequent than sales but burst-y during
     * combat. */
    struct {
        vec2 pos;
        float age;
        float life;
        char text[16];   /* "-2147483648" worst case + null + slack */
    } damage_fx[8];
    /* Hit vignette: red border pulse on the local player's HUD when they
     * take damage. Set on SIM_EVENT_DAMAGE, decays each frame. */
    float damage_flash_timer;
    /* Directional hit indicator. dir_x/dir_y is a unit vector in WORLD
     * space pointing from the ship toward the source of the most
     * recent damage event. Renderer projects it onto the screen edge.
     * timer counts down from ~1.5 s. (0,0) = no source / unknown. */
    float damage_dir_x;
    float damage_dir_y;
    float damage_dir_timer;
    /* PvP kill-feed: short text shown at top-center for ~3 s when
     * SIM_EVENT_NPC_KILL fires (eventually also when a remote player
     * dies). Text + remaining lifetime; 0 = empty. */
    char  kill_feed_text[64];
    float kill_feed_timer;
    /* Killer-side confirm banner: shown to the local player for ~3 s
     * when a SIM_EVENT_DEATH or SIM_EVENT_NPC_KILL credits the kill
     * to their public actor ID. Distinct from kill_feed_text so the
     * victim copy doesn't overwrite the killer's confirm. */
    char  kill_confirm_text[64];
    float kill_confirm_timer;
    /* Per-session kill tally on the HUD. Incremented when the local
     * player gets a kill confirm (NPC or PvP). Reset only on a fresh
     * client launch — survives respawn within session. NOT persisted
     * and NOT mirrored to a server-side stat (per the per-station-
     * ledger sovereignty rule — combat counters are local UX). */
    int   kill_count_session;
    int   death_count_session;
    /* PvP scoreboard — aggregated client-side from observed
     * SIM_EVENT_DEATH and SIM_EVENT_NPC_KILL events this session.
     * Toggled with [Tab] while undocked. Keyed only by stable public actor
     * ID. Callsigns are mutable presentation labels and never merge rows. */
    client_scoreboard_t scoreboard;
    /* Healthy build/network telemetry is deliberately hidden during play.
     * F3 exposes it for diagnostics; actionable connection trouble remains
     * visible even while this is false. */
    bool hud_debug_visible;
    /* Per-station manifest summary — [commodity][grade] unit counts.
     * Unified read path for the TRADE UI. Network-authoritative sessions
     * populate it from server manifest-summary broadcasts; the offline
     * fallback can rebuild it from g.world.stations[s].manifest. Kept off
     * station_t because station_t is the authoritative save/wire format
     * and this is derived. */
    uint16_t station_manifest_summary[MAX_STATIONS][COMMODITY_COUNT][MINING_GRADE_COUNT];
    /* Full station stock read model from WORLD_STATIONS. This is intentionally
     * client-owned: station_t::_inventory_cache is authoritative raw-ore
     * storage and must never be repurposed as a finished-goods network mirror.
     * Offline mode refreshes the same view from station_inventory_amount(). */
    float station_stock_summary[MAX_STATIONS][COMMODITY_COUNT];
    bool  station_stock_summary_valid[MAX_STATIONS];
    /* Batched sell summary for the bottom-right hint bar — every payout
     * flashes its paying station/currency even when the station is
     * off-camera. Events within settle_timer (~0.6s) accumulate into one
     * batch; once idle, display_timer holds the result on-screen (~3s)
     * so the HUD can render it with per-grade colors. */
    struct {
        bool active;          /* accumulating new events */
        float settle_timer;   /* time left before the batch "flushes" to display */
        float display_timer;  /* time left showing the flushed summary in the HUD */
        int total_cr;
        int grade_counts[MINING_GRADE_COUNT];
        bool any_by_contract;
        int station;
        bool mixed_stations;
    } sell_batch;
    runtime_state_t runtime;
    audio_state_t audio;
    sg_pass_action pass_action;
    /* --- Simulation --- */
    world_t world;
    local_server_t local_server;
    int local_player_slot;
    /* Per-player gossip-contract visibility mask. Bit i set iff
     * world.contracts[i] is in this player's ship known_contracts pool.
     * Network authority keeps world.contracts[] compacted from
     * NET_MSG_CONTRACTS and receives the mask in that same compact ordinal
     * space. */
    uint32_t player_known_contract_mask;
    NetKnownLedgerEntry known_station_ledger[PLAYER_KNOWN_LEDGER_MAX_RECORDS];
    int known_station_ledger_count;
    NetDeliveryLedgerEntry delivery_ledger[DELIVERY_LEDGER_MAX_RECORDS];
    int delivery_ledger_count;
    /* --- Local identity (Layer A.1 of #479) --- */
    /* Persistent Ed25519 keypair owned by the player. Loaded from disk
     * (or generated on first run) before WebSocket connect; surfaced
     * faintly in the HUD so the player can see their own pubkey prefix.
     * The server challenge-verifies this pubkey before using it as durable
     * identity or deriving public event attribution. session_token remains
     * a private reconnect/transport locator and is never presentation
     * identity. */
    player_identity_t identity;
    bool identity_ready;       /* false when secure bootstrap failed closed */
    char identity_pub_b58[48];   /* base58 of pubkey, null-terminated */
    /* --- Network authority (remote WebSocket or local loopback) --- */
    bool net_authority_enabled;
    bool tow_snapshot_received;
    uint32_t tow_snapshot_revision;
    uint32_t tow_snapshot_server_tick;
    bool net_protocol_incompatible;
    bool net_protocol_mismatch_handled;
    uint16_t net_server_protocol_version;
    float net_send_timer;
    bool scanned_players[NET_MAX_PLAYERS];
    uint8_t pending_net_action;
    /* Rides alongside pending_net_action: which grade did the player
     * pick for a BUY_PRODUCT action? Default = MINING_GRADE_COUNT ("any"
     * → server does FIFO). Set by the grade-picker in TRADE. */
    uint8_t pending_net_buy_grade;
    uint8_t pending_net_pod_index;
    uint8_t pending_net_pod_token[32];
    /* Rides alongside pending_net_action when the action is
     * NET_ACTION_PLACE_OUTPOST: which (station, ring, slot) did the
     * client's reticle pick? -1 means "let the server auto-snap" (the
     * old auto-place path for SIGNAL_RELAY founding moments). Without
     * these, the network action would snap to default 0/0/0 and the
     * slot-taken check would silently fail. */
    int8_t  pending_net_place_station;
    int8_t  pending_net_place_ring;
    int8_t  pending_net_place_slot;
    float action_predict_timer;
    float net_input_timer;
    float net_input_ack_timer;
    float net_time;
    bool net_input_have_last;
    uint8_t net_last_sent_flags;
    uint16_t net_last_sent_mining_target;
    uint16_t net_pending_beam_seq;
    uint16_t net_input_seq;
    uint16_t net_last_server_ack;
    uint32_t net_last_server_tick;
    float net_last_server_tick_time;
    bool net_input_tick_protocol;
    bool net_local_state_ready;
    bool net_launch_pose_pending;
    float net_launch_heading;
    float net_last_ack_rtt;
    float net_last_ping_raw_rtt;
    float net_last_ping_rtt;
    float net_last_ping_server_turnaround_ms;
    float net_last_dedicated_ping_sample_time;
    float net_last_ack_transport_sample_time;
    net_latency_stats_t net_ack_latency;
    net_latency_stats_t net_ping_latency;
    net_latency_gap_stats_t net_ack_gap;
    float net_max_ping_rtt_5s;
    uint32_t net_ping_samples;
    float net_ping_timer;
    float net_metrics_timer;
    uint32_t net_metrics_seq;
    uint32_t net_missed_pongs;
    uint32_t net_missed_input_acks;
    uint32_t net_ack_recovery_packets;
    uint32_t net_ping_miss_windows_reported;
    uint32_t net_ack_miss_windows_reported;
    uint8_t net_ack_recovery_tier;
    float net_max_ack_rtt_5s;
    float net_ack_window_elapsed;
    uint32_t net_input_packets_sent;
    uint32_t net_action_packets_sent;
    uint32_t net_action_resend_packets;
    uint32_t net_action_dropped;
    uint16_t net_next_action_id;
    uint8_t net_action_queue_start;
    uint8_t net_action_queue_count;
    net_action_queue_item_t net_action_queue[NET_ACTION_QUEUE_CAP];
    bool net_handoff_ticket_valid;
    handoff_ticket_t net_handoff_ticket;
    uint8_t net_handoff_source_station;
    uint8_t net_handoff_dest_station;
    uint8_t net_handoff_last_status;
    uint8_t net_handoff_last_reason;
    net_input_timing_t net_input_timing[NET_INPUT_TIMING_CAP];
    net_turn_t net_turn;
    uint32_t net_prediction_tick;
    bool net_prediction_tick_valid;
    uint16_t net_replay_input_seq;
    uint16_t net_replay_input_age;
    uint16_t net_replay_start;
    uint16_t net_replay_count;
    uint16_t net_replay_applied;
    input_replay_frame_t net_replay[NET_REPLAY_FRAME_CAP];
    station_view_t station_view;
    uint8_t history_filter;
    /* TRADE tab pagination: [F] cycles through pages of 5 rows each.
     * Page 0 is rows 0..4, page 1 is 5..9, etc. Wraps when > 9 rows. */
    uint8_t trade_page;
    int trade_session_station;
    int trade_lineage_row;       /* absolute trade-row index; -1 = list view */
    bool trade_lineage_proof;    /* focused lineage view shows proof rows */
    uint8_t trade_lineage_proof_page;
    bool was_docked;
    bool was_autopilot;
    float dock_settle_timer;  /* delay before showing station panel after dock */
    /* --- Onboarding (first-run guide objectives) --- */
    struct {
        bool moved;          /* pressed a movement key */
        bool fractured;      /* broke an asteroid */
        bool tractored;      /* collected ore fragments */
        bool hailed;         /* pressed H to hail a station */
        bool earned;         /* station paid for smelted/delivered matter */
        bool docked_after_earning; /* returned to a station after first pay */
        bool viewed_trade;   /* opened the local market after first pay */
        bool threw;          /* optional: released a tow with the slingshot */
        bool boosted;        /* held SHIFT outside core signal */
        bool complete;       /* first physical economy loop is complete */
        bool welcomed;       /* completion message shown */
        bool loaded;         /* selected player's guide progress loaded */
        bool story_focus;    /* player chose Story instead of Work */
    } onboarding;
    /* First story arc. Progress is a compact set of proof-backed milestones:
     * station hails, the weak-signal crossing, relay work, a paid route, and
     * the return to Prospect. Progress follows the player and authority. */
    worker_story_state_t worker_story;
    /* Milestone videos wait for a quiet docked moment instead of covering
     * launch, mining, or the first station payout. */
    uint16_t deferred_episode_mask;
    float deferred_episode_timer;
    /* --- Module activation effect --- */
    float commission_timer;     /* countdown for activation flash */
    vec2 commission_pos;        /* world position of activated module */
    float commission_cr, commission_cg, commission_cb; /* module color */
    /* --- Death screen --- */
    float death_screen_timer;       /* legacy countdown — unused while cinematic.active */
    float death_screen_max;
    float death_ore_mined;
    float death_credits_earned;
    float death_credits_spent;
    int death_asteroids_fractured;
    uint8_t death_respawn_station;
    float   death_respawn_fee;
    /* Global leaderboard from server (top-N by credits earned at death).
     * Populated on join + after every network-authoritative death event.
     * Highscores are projected from chain-log CHAIN_EVT_DEATH events at
     * server boot; world_id/build_id/killed_by come along for the ride. */
    struct {
        char     callsign[8];
        float    credits_earned;
        uint32_t world_id;
        uint32_t world_seq;
        uint32_t build_id;
        uint64_t epoch_tick;
        uint8_t  killed_by[8];
    } highscores[10 /* HIGHSCORE_TOP_N */];
    int highscore_count;
    /* World-pass color intensity. Tracks signal strength smoothly so
     * leaving coverage drains color instead of snapping the whole scene. */
    float signal_visual_saturation;
    bool  signal_visual_saturation_initialized;
    /* Smoothed fog intensity (0..1). Tracks 1 - (hull/max_hull) but
     * eases in/out so the vignette rolls smoothly instead of snapping. */
    float fog_intensity;
    /* Death cinematic — anchors the camera to a shattered wreckage at
     * the place the player died, regardless of where the server has
     * respawned the actual ship. Phases:
     *   0 = drift (aftermath, no UI)
     *   1 = stats (death menu visible, prompt to launch)
     *   2 = closing (cinematic releases, normal flow resumes) */
    struct {
        bool active;
        int phase;
        vec2 pos;
        vec2 vel;
        float angle;
        float spin;
        float age;
        float menu_alpha;  /* eased toward 1 in phase 1 */
        double started_at; /* monotonic presentation clock, in seconds */
        double closed_at;
        float closing_alpha;
        float fragments[8][6]; /* per-shard: dx, dy, vx, vy, angle, spin */
    } death_cinematic;
    /* --- Episode & Music --- */
    episode_state_t episode;
    music_state_t music;
    /* --- Scaffold placement reticle (when towing a scaffold) --- */
    bool placement_reticle_active;
    int placement_target_station;  /* station index, -1 = none */
    int placement_target_ring;     /* 1..STATION_NUM_RINGS */
    int placement_target_slot;     /* 0..STATION_RING_SLOTS[ring]-1 */
    /* --- Plan mode (B near outpost or planned outpost, not towing) --- */
    bool plan_mode_active;
    int plan_type;                 /* module_type_t cycled with R */
    int plan_target_station;       /* server-side station index being planned (-1 = ghost, >=3 = real) */
    /* Grace window after pressing B in empty space: stay in plan mode
     * until the server-created planned outpost shows up in reticle
     * targets. Without this, the user has to press B twice — once to
     * create, once to actually enter plan mode after the ghost arrives. */
    double plan_mode_grace_until;
    /* Lock effect: flash/pulse at the position where a planned outpost
     * is locked by its first placement plan. */
    float outpost_lock_timer;
    vec2  outpost_lock_pos;
    /* CONTRACTS tab selective delivery: -1 = no selection (E delivers
     * everything matching), otherwise the contract index whose
     * commodity will be the only one delivered on next E press. */
    int selected_contract;
    /* --- Module interaction --- */
    int target_station;      /* station index of targeted module, -1 = none */
    int target_module;       /* module index within station, -1 = none */
    int inspect_station;     /* module info pane: station index, -1 = closed */
    int inspect_module;      /* module info pane: module index */
    NetInspectSnapshot inspect_snapshot;
    float inspect_snapshot_timer;
    uint8_t inspect_receipt_page; /* [TAB] pages local receipt-link rows while scanning */
    bool inspect_receipt_browser;  /* focused receipt/relay view while scanning */
    /* True while the player has an active scan target. The release
     * edge (was_active=true → now_active=false) bumps the timer
     * once into the linger window; subsequent idle frames see this
     * flag false and don't keep re-bumping the timer. The previous
     * timer-threshold trick (`timer ≤ 0.6 → bump`) re-fired when
     * the linger naturally crossed back below 0.6 on its way to 0,
     * causing the panel/ring to never expire. */
    bool inspect_was_active;
    /* Per-row scramble-resolve animation state for the inspect snapshot
     * pane. sig is a content fingerprint of the row (cargo_pub +
     * receipt_head + prefix + commodity + grade + qty); a change retriggers
     * the animation. anim_t0 is the world time when the row entered its
     * current state — char i settles at t0 + i * stagger.
     * phase rotates A→B→C for chains>1 (origin>latest, origin name,
     * latest name). phase_t0 marks the start of the current phase so the
     * scramble re-fires only on the bits that actually change. */
    struct {
        uint64_t sig;
        float anim_t0;
        uint8_t phase;        /* 0..2 — current ticker phase for chained rows */
        float phase_t0;
    } inspect_row_anim[INSPECT_SNAPSHOT_MAX_ROWS];
    /* Station chain-event heartbeat. Set to 1.0 when the deserialized
     * STATION_RECORD shows a non-trivial inventory or credit_pool delta;
     * decays per frame in the main step. Renderer draws an expanding
     * green halo with alpha = heartbeat[i]. Previous-frame mirror so we
     * can compute the delta wherever the records land. */
    float station_heartbeat[MAX_STATIONS];
    float station_prev_credit_pool[MAX_STATIONS];
    bool  station_prev_seen[MAX_STATIONS];
    /* --- Hail overlay --- */
    float hail_timer;            /* countdown for hail display */
    char hail_station[64];       /* station name */
    char hail_message[256];      /* station MOTD */
    float hail_credits;          /* balance at hailed station */
    float station_balance;       /* balance at current/nearby station */
    int hail_station_index;      /* which station was hailed (-1 = none) */
    bool local_credit_hint_shown; /* one-shot: station credits are local */
    /* Hail ping visual: expanding ring from the ship on H-press. Driven
     * locally from input.c so the click has immediate feedback even if
     * the server takes a frame to respond. */
    float hail_ping_timer;       /* seconds since last ping, 0 = inactive */
    vec2  hail_ping_origin;      /* world-space origin (ship pos at press) */
    float hail_ping_range;       /* local scan visual/tag radius at press time */
    char hail_player_line[HAIL_CONVERSATION_LINE_LEN];
    char hail_choice_prompt[HAIL_CHOICE_PROMPT_LEN];
    uint16_t hail_choice_prompt_len;
    uint8_t hail_choice_applied_count;
    uint32_t hail_choice_request_id;
    uint8_t hail_conversation_count;
    hail_conversation_entry_t hail_conversation[HAIL_CONVERSATION_NPC_LIMIT];
    /* --- Camera --- */
    vec2 camera_pos;         /* smoothed camera position */
    bool camera_initialized;
    /* Interaction camera: boost centers on the ship; cargo_focus_zoom
     * tightens the station encounter while a whole pod is being handed off.
     * Values below one reduce camera half-extents (zoom in). */
    float boost_zoom;
    float cargo_focus_zoom;
    float boost_center_blend;
    float camera_drift_timer; /* seconds the ship has been outside the deadzone — drives lazy recenter */
    int camera_station_side;  /* +1 = anchor station on right, -1 = left, 0 = unset */
    int camera_station_v_side; /* +1 = bottom, -1 = top, 0 = unset */
    int camera_station_index;  /* which station the cinematic is anchored to */
    /* Screen shake on damage. amplitude decays exponentially each frame. */
    float screen_shake;      /* current shake amplitude in world units */
    float screen_shake_seed; /* monotonic phase for noise lookup */
    /* --- Autopilot path preview (dotted line showing next waypoints) --- */
    vec2 autopilot_path[12];
    int  autopilot_path_count;
    int  autopilot_path_current;
    /* --- Contract tracking --- */
    int tracked_contract;    /* index into world.contracts, -1 = none */
    /* --- Navigation breadcrumb (last docked station or placed blueprint) --- */
    bool nav_pip_active;
    vec2 nav_pip_pos;
    bool nav_pip_is_blueprint;  /* false = station, true = placed blueprint */
    /* --- Network interpolation --- */
    vec2 local_player_render_offset; /* visual-only correction smoothing for local ship */
    struct {
        float packet_interval;
        float raw_packet_interval;
        float correction_dist;
        float applied_correction_dist;
        float velocity_error;
        float max_packet_interval_run;
        float max_packet_jitter_run;
        float max_raw_packet_interval_run;
        float max_raw_packet_jitter_run;
        float max_correction_5s;
        float max_applied_correction_5s;
        float window_elapsed;
        int32_t tick_skew;
        int32_t max_tick_skew_abs;
        int32_t input_apply_error_ticks;
        int32_t max_input_apply_error_abs;
        int32_t input_lead_margin_ticks;
        uint32_t input_lead_exact_acks;
        uint32_t samples;
        uint32_t deferred_samples;
        uint32_t replayed_samples;
        uint32_t replayed_frames;
        float authority_angle;
        uint16_t authority_angle_seq;
        uint16_t turn_release_seq;
        float max_correction_run;
        float max_prediction_error;
        float travel_at_max_correction;
        float max_applied_correction_run;
        float max_velocity_error_run;
        float max_render_offset_run;
        uint32_t render_frame;
        vec2 render_pos;
        vec2 render_forward;
        vec2 render_camera;
        float max_ack_rtt_run;
        uint32_t total_player_batches;
        uint32_t total_samples;
        uint32_t total_deferred_samples;
        uint32_t total_replayed_samples;
        uint32_t total_replayed_frames;
        uint32_t total_snap_samples;
        uint32_t total_lerp_samples;
        uint32_t total_input_acks;
    } net_motion;
    net_reconcile_diagnostics_t net_reconcile;
    struct {
        asteroid_t prev[MAX_ASTEROIDS];
        asteroid_t curr[MAX_ASTEROIDS];
        /* Sparse asteroid packet classes arrive independently. Keep a clock
         * per slot so a packet for one rock cannot rebase every other rock. */
        float elapsed[MAX_ASTEROIDS];
        /* Consecutive authoritative velocity samples provide a render-only
         * acceleration estimate for tow and station-pull motion. Keep this
         * separate from curr because local player prediction may temporarily
         * adopt a newer visual pose between packets. */
        vec2 snapshot_vel[MAX_ASTEROIDS];
        vec2 acceleration[MAX_ASTEROIDS];
        float snapshot_elapsed[MAX_ASTEROIDS];
        bool snapshot_valid[MAX_ASTEROIDS];
        bool acceleration_valid[MAX_ASTEROIDS];
    } asteroid_interp;
    struct {
        client_npc_render_state_t prev[MAX_NPC_SHIPS];
        client_npc_render_state_t curr[MAX_NPC_SHIPS];
        /* Sparse NPC identity, pose, and linear packets arrive on separate
         * schedules. One clock per slot prevents traffic for NPC B from
         * restarting NPC A's correction baseline. */
        float elapsed[MAX_NPC_SHIPS];
    } npc_interp;
    struct {
        scaffold_t prev[MAX_SCAFFOLDS];
        scaffold_t curr[MAX_SCAFFOLDS];
        /* Scaffold metadata and motion are sparse independent streams. */
        float elapsed[MAX_SCAFFOLDS];
    } scaffold_interp;
    struct {
        cargo_pod_t prev[MAX_CARGO_PODS];
        cargo_pod_t curr[MAX_CARGO_PODS];
        /* Cargo metadata, linear motion, and full pose packets are sparse
         * deltas and may arrive as separate packets in the same frame. Keep
         * one clock per pod so traffic for pod B cannot restart pod A's
         * correction or strand it on an old extrapolation baseline. */
        float elapsed[MAX_CARGO_PODS];
    } cargo_pod_interp;
    struct {
        NetPlayerState prev[NET_MAX_PLAYERS];
        NetPlayerState curr[NET_MAX_PLAYERS];
        float elapsed[NET_MAX_PLAYERS];
        float t;
        float interval;
    } player_interp;
} game_t;

#include "client_memory_budget.h"

_Static_assert(sizeof(world_t) <= SIGNAL_WORLD_SIZE_BUDGET_BYTES,
               "world_t exceeds the measured client memory budget");
_Static_assert(sizeof(game_t) <= SIGNAL_GAME_SIZE_BUDGET_BYTES,
               "game_t exceeds the measured client memory budget");

extern game_t g;
#define LOCAL_PLAYER (g.world.players[g.local_player_slot])

/* Recovery uses a zero-hull placeholder while the shipyard supplies a ship. */
static inline bool client_waiting_for_replacement_ship(void) {
    return LOCAL_PLAYER.docked && LOCAL_PLAYER.ship->hull <= 0.0f;
}

/* Derive the local pubkey-backed public actor for presentation matching. */
bool client_local_public_actor_id(public_actor_id_t *out);

/* ------------------------------------------------------------------ */
/* HUD layout constants                                               */
/* ------------------------------------------------------------------ */

#define HUD_MARGIN 28.0f
#define HUD_TOP_PANEL_WIDTH 332.0f
#define HUD_TOP_PANEL_HEIGHT 78.0f
#define HUD_TOP_PANEL_COMPACT_WIDTH 336.0f
#define HUD_TOP_PANEL_COMPACT_HEIGHT 82.0f
#define HUD_BOTTOM_PANEL_HEIGHT 32.0f
#define HUD_BOTTOM_PANEL_WIDTH 560.0f
#define HUD_BOTTOM_PANEL_COMPACT_WIDTH 344.0f
#define HUD_MESSAGE_PANEL_WIDTH 320.0f
#define HUD_MESSAGE_PANEL_HEIGHT 62.0f
#define HUD_MESSAGE_PANEL_COMPACT_WIDTH 236.0f
#define HUD_MESSAGE_PANEL_COMPACT_HEIGHT 56.0f
#define STATION_PANEL_WIDTH 560.0f
#define STATION_PANEL_HEIGHT 470.0f
#define STATION_PANEL_COMPACT_WIDTH 520.0f
#define STATION_PANEL_COMPACT_HEIGHT 360.0f
#define HUD_CELL_SIZE 8.0f
#define HUD_CELL HUD_CELL_SIZE

/* ------------------------------------------------------------------ */
/* UI utility functions (implemented in hud.c)                        */
/* ------------------------------------------------------------------ */

float ui_window_width(void);
float ui_window_height(void);
float ui_scale(void);
float ui_screen_width(void);
float ui_screen_height(void);
bool ui_is_compact(void);
float ui_text_zoom(void);
float ui_text_pos(float pixel_value);

/* Safari has been seen to return NaN briefly from sapp_widthf /
 * sapp_heightf / sapp_dpi_scale on the frame the audio context resumes
 * (the gesture that also fires LAUNCH). NaN propagates into canvas /
 * camera math and trips a sokol hard assert (!isnan in sdtx_canvas).
 * Clamp each sokol reading at the source. */
static inline float ui_safe_positive(float v, float fallback) {
    return (isfinite(v) && v > 0.0f) ? v : fallback;
}

/* UI drawing primitives */
void draw_ui_scanlines(float x, float y, float width, float height, float spacing, float alpha);
void draw_ui_corner_brackets(float x, float y, float width, float height, float r, float g0, float b, float alpha);
void draw_ui_rule(float x0, float x1, float y, float r, float g0, float b, float alpha);
void draw_ui_panel(float x, float y, float width, float height, float accent);
void draw_ui_scrim(float alpha);
void draw_ui_meter(float x, float y, float width, float height, float fill, float r, float g0, float b);

/* HUD layout helpers */
void get_flight_hud_rects(float* top_x, float* top_y, float* top_w, float* top_h,
    float* bottom_x, float* bottom_y, float* bottom_w, float* bottom_h);
bool hud_should_draw_message_panel(void);
hud_attention_surface_t hud_attention_current_surface(void);
bool hud_dismiss_primary_panel(void);
const char *hud_attention_current_surface_name(void);
void get_hud_message_panel_rect(float* x, float* y, float* width, float* height);
void get_station_panel_rect(float* x, float* y, float* width, float* height);

/* HUD drawing (call from render_ui) */
void draw_hud_panels(void);
void draw_hud(void);
void client_save_status_text(char *out, size_t size);
#ifdef __EMSCRIPTEN__
void smoke_apply_loop_state_for_frame(void);
#endif
bool hud_signal_loss_perception_summary(char *out, size_t out_size);
bool hud_npc_motive_perception_summary(char *out, size_t out_size);
void draw_hail_ping(void);
float hail_ping_camera_zoom(void);
float player_current_balance(void);

/* Pre-bake the radial fog vignette textures (one per damage tier).
 * Must be called once after sg_setup. */
void hull_fog_init(void);
void hull_fog_shutdown(void);

/* Damage vignette back wave — render before world geometry so ships and
 * stations sit on top of the fog. Ramps 0..1 over damage 0..0.5 (HP 100→50)
 * and holds at 1 thereafter. The closing-in front wave is drawn from the
 * HUD pass and kicks in once damage crosses 0.5. Caller sets up screen
 * ortho before calling. */
void draw_hull_fog_back(void);

/* ------------------------------------------------------------------ */
/* Station UI functions (implemented in station_ui.c)                 */
/* ------------------------------------------------------------------ */

void build_station_ui_state(station_ui_state_t* ui);
void draw_station_services(const station_ui_state_t* ui);

/* CONTRACTS panel slot ordering. Single source of truth shared
 * between draw_contracts_view (renders the rows) and the input layer
 * (handles [1]/[2]/[3] selection) so the keypress always maps to the
 * row the player sees. Up to 3 slots filled in this order:
 *   1. Active TRACTOR contracts at this station the player can
 *      currently fulfill (carries the commodity in cargo or towed
 *      raw-ore fragments). Marked fulfillable=true.
 *   2. Nearest active contracts (any station) by squared distance
 *      from `here`, used to fill remaining slots. fulfillable=false.
 *
 * Returns the number of slots filled (0..3). out_held holds the
 * integer-rounded carry quantity for the fulfillable slots and 0 for
 * the nearest-fill slots. Pass `here_idx = -1` if not docked. */
int build_work_slots(int here_idx, vec2 here_pos,
                     int out_contracts[3],
                     bool out_fulfillable[3],
                     int out_held[3]);
int station_contract_source_stock_count(const station_t *st,
                                        const contract_t *ct);
int station_shipyard_material_available_local(const station_t *st,
                                              commodity_t commodity);
bool station_shipyard_can_commission_hull_local(const station_t *st,
                                                hull_class_t hull_class);

/* Station label/color helpers */
const char* station_role_hub_label(const station_t* station);
const char* station_role_name(const station_t* station);
const char* station_role_short_name(const station_t* station);
void station_role_color(const station_t* station, float* r, float* g0, float* b);

/* Station lookup helpers (implemented in station_ui.c) */
const station_t* station_at(int station_index);
const station_t* current_station_ptr(void);
const station_t* nearby_station_ptr(void);
int nearest_station_index(vec2 pos);
const station_t* navigation_station_ptr(void);
bool client_furnace_status(int station, int module, char *out, size_t cap);
float client_station_stock_amount(const station_t *station,
                                  commodity_t commodity);

/* (Old MARKET / STATUS formatter helpers retired in the docked-UI
 * redesign — the verb-list view computes its rows inline from station
 * + ship state and doesn't need separate format helpers.) */

/* ------------------------------------------------------------------ */
/* Plan helpers — module types the local player has currently planned */
/* across all stations. Used by plan-mode (R cycling) and the shipyard */
/* order menu so kits only appear for things the player actually plans. */
/* PLAYER_PLAN_TYPE_LIMIT is defined in shared/types.h. */
/* ------------------------------------------------------------------ */

/* Returns count of distinct planned module types for the local player.
 * Writes them into out (deduped, capped at max). */
int player_planned_types(module_type_t *out, int max);

#endif /* CLIENT_H */
