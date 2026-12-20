/*
 * net_sync.c -- Multiplayer network state synchronization for the
 * Signal Space Miner client.
 */
#include "net_sync.h"
#include "input.h"   /* set_notice() */
#include "manifest.h"
#include "onboarding.h"
#include "episode.h"
#include "contract_objective.h"
#include "net_input_lead.h"
#include "net_clock.h"
#include "remote_playback.h"
#include "remote_receipt_cache.h"
#include "state_digest.h"
#include "sim_physics.h"
#include "asteroid_presentation.h"
#include "gameplay_observability.h"

#define STATION_RING_CORRECTION_SEC 0.35f
#define NET_MOTION_TELEMETRY_WINDOW_SEC 5.0f
#define LOCAL_PLAYER_RENDER_OFFSET_MAX 24.0f
#define LOCAL_PLAYER_RENDER_OFFSET_LATENCY_MAX 48.0f
#define LOCAL_PLAYER_RENDER_SNAP_DIST 96.0f
#define LOCAL_PLAYER_RENDER_SNAP_LATENCY_DIST 160.0f
#define LOCAL_PLAYER_STALE_ACK_DEFER_DIST 200.0f
#define NET_REPLAY_LATENCY_BLEND_MIN_RTT_SEC 0.075f
#define NET_REPLAY_LATENCY_BLEND_MAX_SEC 0.45f
#define ASTEROID_RENDER_CORRECTION_SEC 0.18f
/* Dedicated-server asteroid heartbeats range up to 40 seconds for quiet,
 * distant rocks. Prediction must span that interval instead of freezing
 * after a fraction of a second. */
#define ASTEROID_RENDER_PREDICT_MAX_SEC 60.0f
#define ASTEROID_RENDER_CORRECTION_CUTOFF_SEC \
    (ASTEROID_RENDER_CORRECTION_SEC * 4.0f)
#define NPC_RENDER_CORRECTION_SEC 0.50f
#define NPC_RENDER_EXTRAPOLATE_MAX_SEC 2.20f
#define NPC_RENDER_CORRECTION_CUTOFF_SEC \
    (NPC_RENDER_CORRECTION_SEC * 4.0f)
#define REMOTE_PLAYER_RENDER_EXTRAPOLATE_MAX_SEC 2.25f
#define SCAFFOLD_RENDER_CORRECTION_SEC 0.18f
#define SCAFFOLD_RENDER_EXTRAPOLATE_MAX_SEC 0.60f
#define CARGO_POD_RENDER_CORRECTION_SEC 0.18f
#define CARGO_POD_RENDER_EXTRAPOLATE_MAX_SEC 2.20f
#define CARGO_POD_FREE_PREDICT_MAX_SEC 6.50f
#define CARGO_POD_RENDER_CORRECTION_CUTOFF_SEC \
    (CARGO_POD_RENDER_CORRECTION_SEC * 4.0f)
#define NET_INPUT_JITTER_BUFFER_TICKS 1u
/* Replay is keyed to server-anchored sim ticks. Movement packets carry the
 * client-predicted target tick, and the server only applies them during the
 * matching world_sim_step(), so snapshots and prediction frames share one
 * integer clock instead of racing packet-arrival time. */
#define NET_REPLAY_ENABLED 1

static remote_clock_t playback_clock;
static remote_path_t pilot_paths[NET_MAX_PLAYERS];
static remote_path_t npc_paths[MAX_NPC_SHIPS];
enum { PILOT_TOW_SLOTS = 10, PILOT_TOW_CAP = MAX_PLAYERS * PILOT_TOW_SLOTS };
static remote_tow_path_t tow_paths[PILOT_TOW_CAP + MAX_NPC_SHIPS];
static uint16_t tow_path_id[MAX_ASTEROIDS];
static remote_path_t pod_paths[MAX_CARGO_PODS];
static float station_ring_correction[MAX_STATIONS][MAX_ARMS];
static bool station_ring_have_snapshot[MAX_STATIONS];
static remote_receipt_cache_t remote_pending_receipts;
static asteroid_presentation_diagnostics_t
    local_asteroid_presentation_diagnostics;
static bool local_asteroid_presentation_feed_active;

static void net_clear_tow_projections(void);
static void net_reproject_tow_snapshot(void);
static bool smoke_remote_release(int pod);
static bool net_local_player_towing_asteroid(int idx);

bool net_local_prediction_enabled(void) {
    if (!g.net_authority_enabled) return true;
    return g.net_input_tick_protocol && net_is_gameplay_ready();
}

static bool net_replay_enabled(void) {
    return NET_REPLAY_ENABLED && g.net_input_tick_protocol;
}

static float nearest_angle_delta(float from, float to) {
    float delta = to - from;
    while (delta >  PI_F) delta -= TWO_PI_F;
    while (delta < -PI_F) delta += TWO_PI_F;
    return delta;
}

void reset_station_ring_smoothing(void) {
    memset(station_ring_correction, 0, sizeof(station_ring_correction));
    memset(station_ring_have_snapshot, 0, sizeof(station_ring_have_snapshot));
}

void step_remote_station_rings(float dt) {
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &g.world.stations[s];
        if (!station_exists(st)) continue;
        for (int a = 0; a < MAX_ARMS; a++) {
            float correction = station_ring_correction[s][a];
            float correction_step = 0.0f;
            if (fabsf(correction) > 0.00001f) {
                float k = dt / STATION_RING_CORRECTION_SEC;
                if (k > 1.0f) k = 1.0f;
                correction_step = correction * k;
                station_ring_correction[s][a] -= correction_step;
            } else {
                station_ring_correction[s][a] = 0.0f;
            }
            st->arm_rotation[a] += st->arm_omega[a] * dt + correction_step;
        }
    }
}

static bool replay_tick_after(uint32_t a, uint32_t b) {
    return (int32_t)(a - b) > 0;
}

static bool net_input_seq_after(uint16_t a, uint16_t b) {
    return (int16_t)(a - b) > 0;
}

float net_prediction_control_rtt_sec(void) {
    return net_latency_control_rtt_sec(&g.net_ping_latency,
                                       &g.net_ack_latency,
                                       g.net_time,
                                       NET_LATENCY_STALE_SEC,
                                       g.net_last_ping_rtt,
                                       g.net_last_ack_rtt);
}

static uint32_t net_one_way_latency_ticks(void) {
    float rtt = net_prediction_control_rtt_sec();
    if (rtt <= 0.0f) return 0;
    uint32_t ticks = (uint32_t)lroundf((rtt * 0.5f) / SIM_DT);
    if (ticks > NET_INPUT_APPLY_FUTURE_MAX_TICKS)
        ticks = NET_INPUT_APPLY_FUTURE_MAX_TICKS;
    return ticks;
}

static uint32_t pace_tick;
static float local_pose_time;
static float pace_time, authority_rate = 1.0f;

void net_observe_server_tick(uint32_t server_tick) {
    if (!server_tick || (g.net_last_server_tick &&
        !replay_tick_after(server_tick, g.net_last_server_tick))) return;
    float span = g.net_time - pace_time;
    if (!pace_tick || span < 0.0f || span >= NET_LATENCY_STALE_SEC) {
        authority_rate = 1.0f;
        pace_time = g.net_time;
        pace_tick = server_tick;
    } else if (span >= 0.35f) {
        float measured = (server_tick - pace_tick) * SIM_DT / span;
        authority_rate = lerpf(authority_rate, clampf(measured, 0.35f, 1.25f), 0.65f);
        pace_time = g.net_time;
        pace_tick = server_tick;
    }
    g.net_last_server_tick = server_tick;
    g.net_last_server_tick_time = g.net_time;
}

static uint32_t direct_tick;
static float direct_tick_time;

void net_observe_direct_tick(uint32_t tick) {
    if (!tick || (direct_tick && !replay_tick_after(tick, direct_tick))) return;
    direct_tick = tick;
    direct_tick_time = g.net_time;
    net_observe_server_tick(tick);
}

static uint32_t server_tick_with_elapsed_time(uint32_t server_tick) {
    /* Loopback advances only when the same fixed step runs on both sides. */
    if (g.local_server.active && net_is_loopback()) return server_tick;
    uint32_t tick = server_tick;
    if (g.net_last_server_tick == server_tick &&
        g.net_time >= g.net_last_server_tick_time) {
        uint32_t elapsed_ticks =
            (uint32_t)floorf((g.net_time - g.net_last_server_tick_time) /
                             SIM_DT);
        tick += elapsed_ticks;
    }
    /* A newer pose on a slow ACK stream can predate the projected PONG clock. */
    float elapsed = g.net_time - direct_tick_time;
    if (direct_tick && elapsed >= 0.0f && elapsed <= NET_LATENCY_STALE_SEC) {
        uint32_t direct_now = direct_tick + (uint32_t)floorf(elapsed / SIM_DT);
        if (replay_tick_after(direct_now, tick)) tick = direct_now;
    }
    return tick;
}

void net_advance_docked_clock(void) {
    if (!g.net_local_state_ready || !g.net_prediction_tick_valid ||
        !g.net_last_server_tick || g.local_player_slot < 0 ||
        g.local_player_slot >= MAX_PLAYERS || !LOCAL_PLAYER.docked ||
        g.net_replay_count) return;
    /* Keep the berth on the incoming snapshot timeline without replaying flight. */
    g.net_prediction_tick = server_tick_with_elapsed_time(g.net_last_server_tick);
}

uint32_t net_estimated_server_tick_now(uint32_t server_tick) {
    if (server_tick == 0) return 0;
    uint32_t tick = server_tick_with_elapsed_time(server_tick) +
                    net_one_way_latency_ticks();
    if (g.net_last_ping_rtt > 0.0f || g.net_last_ack_rtt > 0.0f)
        tick += NET_INPUT_JITTER_BUFFER_TICKS;
    return tick;
}

/* Snapshot age follows transport time, independent of the input lead cap. */
static uint32_t snapshot_transit_ticks(void) {
    if (g.local_server.active && net_is_loopback()) return 0;
    const net_latency_stats_t *ping = &g.net_ping_latency;
    float window[5];
    int count = 0;
    for (int i = 0; i < ping->count && count < 5; ++i) {
        int slot = (ping->next + NET_LATENCY_SAMPLE_CAP - 1 - i) %
                   NET_LATENCY_SAMPLE_CAP;
        float age = g.net_time - ping->sample_at[slot];
        float rtt = ping->samples[slot];
        if (age < 0 || age > NET_LATENCY_STALE_SEC || rtt > NET_LATENCY_STALE_SEC)
            continue;
        int j = count++;
        while (j > 0 && window[j - 1] > rtt) {
            window[j] = window[j - 1];
            --j;
        }
        window[j] = rtt;
    }
    if (!count) return 0;
    return (uint32_t)lroundf(window[(count - 1) / 2] * 0.5f / SIM_DT);
}

static bool net_prediction_tick_skew_for_sample(uint32_t server_tick,
                                                int32_t *skew_out) {
    if (server_tick == 0 || !g.net_prediction_tick_valid) return false;
    if (g.net_last_server_tick &&
        replay_tick_after(g.net_last_server_tick, server_tick))
        server_tick = g.net_last_server_tick;
    uint32_t estimated_tick = server_tick_with_elapsed_time(server_tick);
    estimated_tick += snapshot_transit_ticks();
    int32_t skew = (int32_t)(g.net_prediction_tick - estimated_tick);
    if (skew_out) *skew_out = skew;
    return true;
}

static bool server_motion_stalled(bool loopback) {
    return !loopback && g.net_authority_enabled && !g.local_server.active &&
           g.net_local_state_ready && g.net_last_server_tick &&
           g.net_time - fmaxf(local_pose_time, g.net_last_server_tick_time) >=
               ASTEROID_RENDER_CORRECTION_SEC;
}

float net_prediction_frame_time(float frame_dt, bool loopback) {
    if (!g.net_authority_enabled || g.local_server.active || !g.net_local_state_ready ||
        !g.net_prediction_tick_valid || !g.net_last_server_tick ||
        g.local_player_slot < 0 || g.local_player_slot >= MAX_PLAYERS ||
        LOCAL_PLAYER.docked)
        return frame_dt;
    if (g.net_launch_pose_pending) {
        /* Let the outbound launch reach authority before predicting a full
         * round trip of uninterrupted thrust through the station traffic. */
        if (g.net_replay_count * SIM_DT < 0.05f || !g.thrusting ||
            LOCAL_PLAYER.input.turn)
            return frame_dt;
        return frame_dt * (1.0f - 0.5f * net_prediction_latency_blend());
    }
    if (server_motion_stalled(loopback)) return 0.0f;
    float age = g.net_time - g.net_last_server_tick_time;
    if (age < 0) return frame_dt;
    float lead = (int32_t)(g.net_prediction_tick - g.net_last_server_tick) -
                 age / SIM_DT;
    float direct_age = g.net_time - direct_tick_time;
    if (direct_tick && direct_age >= 0 && direct_age < NET_LATENCY_STALE_SEC) {
        float direct_lead = (int32_t)(g.net_prediction_tick - direct_tick) -
                            direct_age * authority_rate / SIM_DT;
        lead = fminf(lead, direct_lead);
    }
    lead -= snapshot_transit_ticks();
    return frame_dt * (1.0f - clampf((lead - 2.0f) / 14.0f, 0.0f, 0.65f));
}

static void net_record_prediction_tick_skew(uint32_t server_tick) {
    int32_t skew = 0;
    if (!net_prediction_tick_skew_for_sample(server_tick, &skew)) return;
    int32_t abs_skew = skew < 0 ? -skew : skew;
    g.net_motion.tick_skew = skew;
    if (abs_skew > g.net_motion.max_tick_skew_abs)
        g.net_motion.max_tick_skew_abs = abs_skew;
}

void net_anchor_prediction_tick(uint32_t server_tick, bool clear_replay) {
    if (server_tick == 0) return;
    if (clear_replay) net_replay_reset();
    net_observe_server_tick(server_tick);
    /* Replay frames must be contiguous from the authoritative snapshot tick.
     * Input scheduling uses net_estimated_server_tick_now() separately. */
    g.net_prediction_tick = server_tick;
    g.net_prediction_tick_valid = true;
}

static bool net_latest_input_unacked(const NetPlayerState *state) {
    if (!state || g.net_input_seq == 0) return false;
    uint16_t ack = state->input_seq_ack;
    if (ack == g.net_input_seq) return false;
    if (ack == 0) return true;
    return net_input_seq_after(g.net_input_seq, ack);
}

static replay_movement_t replay_movement_intent(const input_intent_t *intent) {
    replay_movement_t out = {0};
    if (!intent) return out;
    out.turn = intent->turn;
    out.thrust = intent->thrust;
    out.mine = intent->mine;
    out.mining_target_hint = intent->mining_target_hint;
    out.tractor_hold = intent->tractor_hold;
    out.boost = intent->boost;
    out.reverse_thrust = intent->reverse_thrust;
    return out;
}

static input_intent_t replay_player_input(const replay_movement_t *movement) {
    return (input_intent_t){
        .turn = movement->turn, .thrust = movement->thrust,
        .mine = movement->mine, .mining_target_hint = movement->mining_target_hint,
        .tractor_hold = movement->tractor_hold, .boost = movement->boost,
        .reverse_thrust = movement->reverse_thrust,
    };
}

static input_replay_frame_t *net_replay_frame_at(int offset) {
    int index = ((int)g.net_replay_start + offset) % NET_REPLAY_FRAME_CAP;
    return &g.net_replay[index];
}

static uint32_t predicted_launch_tick, confirmed_launch_tick;

/* An optimistic launch starts moving before the server leaves the berth.
 * Compare equal flight ages first, then recover half a tick per server tick. */
static uint32_t replay_drift_tick(uint32_t snapshot) {
    if (!confirmed_launch_tick) return snapshot;
    uint32_t delay = confirmed_launch_tick - predicted_launch_tick;
    uint32_t recovered = (snapshot - confirmed_launch_tick) / 2;
    return recovered >= delay ? snapshot : snapshot - (delay - recovered);
}

/* Steering is keyed by input sequence and survives a position clock rebase. */
static void net_reset_position_replay(void) {
    predicted_launch_tick = confirmed_launch_tick = 0;
    g.net_prediction_tick = 0;
    g.net_prediction_tick_valid = false;
    g.net_launch_pose_pending = false;
    g.net_replay_input_seq = 0;
    g.net_replay_input_age = 0;
    g.net_replay_start = 0;
    g.net_replay_count = 0;
    g.net_replay_applied = 0;
}

void net_replay_reset(void) {
    net_reset_position_replay();
    net_turn_reset(&g.net_turn);
}

static void net_replay_append(const input_replay_frame_t *frame) {
    if (g.net_replay_count >= NET_REPLAY_FRAME_CAP) {
        g.net_replay_start =
            (uint16_t)((g.net_replay_start + 1u) % NET_REPLAY_FRAME_CAP);
        g.net_replay_count--;
        if (g.net_replay_applied) g.net_replay_applied--;
    }
    int index = ((int)g.net_replay_start + (int)g.net_replay_count) %
                NET_REPLAY_FRAME_CAP;
    g.net_replay[index] = *frame;
    g.net_replay_count++;
}

void net_replay_record_prediction(const input_intent_t *intent, float dt) {
    if (!intent || dt <= 0.0f) return;
    if (!net_replay_enabled()) return;
    if (!g.net_authority_enabled || !net_is_gameplay_ready())
        return;
    if (g.local_player_slot < 0 || g.local_player_slot >= MAX_PLAYERS) return;
    if (!g.net_prediction_tick_valid) return;

    g.net_prediction_tick++;
    if (g.net_replay_input_seq != g.net_input_seq) {
        g.net_replay_input_seq = g.net_input_seq;
        g.net_replay_input_age = 0;
    } else if (g.net_replay_input_age < UINT16_MAX) {
        g.net_replay_input_age++;
    }
    input_replay_frame_t frame = {
        .tick = g.net_prediction_tick,
        .input_seq = g.net_input_seq,
        .input_age = g.net_replay_input_age,
        .boost_hold_timer = LOCAL_PLAYER.boost_hold_timer,
        .dt = dt,
        .intent = replay_movement_intent(intent),
        .position_before = LOCAL_PLAYER.ship->pos,
        .velocity_before = LOCAL_PLAYER.ship->vel,
    };
    net_replay_append(&frame);
}

static bool replay_frame_has_motion(const input_replay_frame_t *frame) {
    if (!frame) return false;
    const replay_movement_t *intent = &frame->intent;
    return fabsf(intent->turn) > 0.01f ||
           fabsf(intent->thrust) > 0.01f ||
           intent->boost ||
           intent->reverse_thrust;
}

static int net_replay_first_unapplied(const NetPlayerState *state) {
    uint32_t age = state->server_tick - state->input_tick_ack;
    uint32_t drift_tick = replay_drift_tick(state->server_tick);
    int coast = -1;
    for (int i = g.net_replay_applied; i < g.net_replay_count; i++) {
        const input_replay_frame_t *frame = net_replay_frame_at(i);
        /* Acknowledging an idle command cannot cover drift beyond the snapshot. */
        if (!replay_frame_has_motion(frame) && !frame->intent.tractor_hold &&
            !frame->intent.mine) {
            if (coast < 0 && replay_tick_after(frame->tick, drift_tick))
                coast = i;
            continue;
        }
        if (net_input_step_pending(frame->input_seq, frame->input_age,
                                   state->input_seq_ack, age))
            return coast >= 0 ? coast : i;
        coast = -1;
    }
    return coast;
}

static int net_replay_first_after(uint32_t server_tick) {
    for (int i = 0; i < (int)g.net_replay_count; i++) {
        if (replay_tick_after(net_replay_frame_at(i)->tick, server_tick))
            return i;
    }
    return -1;
}

static bool net_replay_missing_prefix(uint32_t server_tick, int first_after) {
    if (first_after < 0) return false;
    return net_replay_frame_at(first_after)->tick != server_tick + 1u;
}

static const input_replay_frame_t *net_replay_frame_for_tick(uint32_t tick)
{
    for (int i = 0; i < (int)g.net_replay_count; i++) {
        const input_replay_frame_t *frame = net_replay_frame_at(i);
        if (frame->tick == tick) return frame;
    }
    return NULL;
}

static uint16_t net_reconcile_predicted_input_seq(uint32_t server_tick)
{
    const input_replay_frame_t *frame =
        net_replay_frame_for_tick(server_tick);
    if (frame) return frame->input_seq;
    if (g.net_prediction_tick_valid &&
        g.net_prediction_tick == server_tick) {
        return g.net_last_server_ack;
    }
    return g.net_input_seq;
}

static net_reconcile_pose_bits_t net_reconcile_player_pose(
    const server_player_t *sp)
{
    if (!sp || !sp->ship)
        return net_reconcile_pose_bits(0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    return net_reconcile_pose_bits(
        sp->ship->pos.x, sp->ship->pos.y,
        sp->ship->vel.x, sp->ship->vel.y,
        sp->ship->angle);
}

static bool net_reconcile_motion_changed(float old_x,
                                         float old_y,
                                         float old_vx,
                                         float old_vy,
                                         float old_angle,
                                         float new_x,
                                         float new_y,
                                         float new_vx,
                                         float new_vy,
                                         float new_angle)
{
    net_reconcile_pose_bits_t old_pose = net_reconcile_pose_bits(
        old_x, old_y, old_vx, old_vy, old_angle);
    net_reconcile_pose_bits_t new_pose = net_reconcile_pose_bits(
        new_x, new_y, new_vx, new_vy, new_angle);
    return !net_reconcile_pose_equal(&old_pose, &new_pose);
}

static bool net_reconcile_loopback_intent_differs(
    const NetPlayerState *state,
    const server_player_t *predicted_player)
{
    const world_t *authority =
        local_server_world_const(&g.local_server);
    if (!state || !predicted_player || !authority ||
        !g.local_server.active || !net_is_loopback() ||
        authority->tick != state->server_tick ||
        state->player_id >= MAX_PLAYERS) {
        return false;
    }

    const input_intent_t *predicted = &predicted_player->input;
    const input_replay_frame_t *frame =
        net_replay_frame_for_tick(state->server_tick);
    input_intent_t replay_input;
    if (frame) {
        replay_input = replay_player_input(&frame->intent);
        predicted = &replay_input;
    }
    const input_intent_t *authoritative =
        &authority->players[state->player_id].input;
    return !net_reconcile_movement_intent_equal(predicted, authoritative);
}

static net_reconcile_tick_window_t net_reconcile_input_window(
    const NetPlayerState *state,
    const server_player_t *predicted_player,
    uint32_t prediction_tick,
    uint16_t predicted_input_seq,
    bool has_unacked_input)
{
    if (!state || state->server_tick == 0 || prediction_tick == 0)
        return (net_reconcile_tick_window_t){0};

    uint32_t causes = NET_RECONCILE_CAUSE_NONE;
    if (prediction_tick != state->server_tick)
        causes |= NET_RECONCILE_CAUSE_TICK_FRONTIER;
    if (predicted_input_seq != state->input_seq_ack)
        causes |= NET_RECONCILE_CAUSE_INPUT_SEQUENCE;
    if (has_unacked_input)
        causes |= NET_RECONCILE_CAUSE_UNACKED_INPUT;
    if (net_reconcile_loopback_intent_differs(state, predicted_player))
        causes |= NET_RECONCILE_CAUSE_INPUT_INTENT;

    int first_after = net_replay_first_after(state->server_tick);
    if (net_replay_missing_prefix(state->server_tick, first_after))
        causes |= NET_RECONCILE_CAUSE_REPLAY_GAP;
    if (causes == NET_RECONCILE_CAUSE_NONE)
        return (net_reconcile_tick_window_t){0};

    uint32_t first_tick = state->server_tick;
    uint32_t last_tick = prediction_tick;
    if (replay_tick_after(first_tick, last_tick)) {
        uint32_t swap = first_tick;
        first_tick = last_tick;
        last_tick = swap;
    }
    return net_reconcile_tick_window(first_tick, last_tick, causes);
}

static net_reconcile_tick_window_t net_reconcile_semantic_window(
    const NetPlayerState *state,
    const server_player_t *predicted_player)
{
    if (!state || state->server_tick == 0)
        return (net_reconcile_tick_window_t){0};

    uint32_t causes = NET_RECONCILE_CAUSE_NONE;
    bool state_docked = (state->flags & 4u) != 0u;
    if (g.net_reconcile.authoritative_state_known) {
        if (state_docked != g.net_reconcile.authoritative_docked) {
            causes |= state_docked
                ? NET_RECONCILE_CAUSE_DOCK
                : NET_RECONCILE_CAUSE_LAUNCH;
        }
        if (state->towed_count !=
            g.net_reconcile.authoritative_towed_count) {
            causes |= state->towed_count >
                    g.net_reconcile.authoritative_towed_count
                ? NET_RECONCILE_CAUSE_TOW_ATTACH
                : NET_RECONCILE_CAUSE_TOW_RELEASE;
        }
    }
    if (predicted_player &&
        state_docked != predicted_player->docked &&
        g.action_predict_timer > 0.0f) {
        causes |= NET_RECONCILE_CAUSE_PREDICTED_ACTION;
    }

    net_reconcile_tick_window_t pending =
        net_reconcile_take_semantic_window(
            &g.net_reconcile, state->server_tick);
    causes |= pending.cause_mask;
    return net_reconcile_tick_window(
        state->server_tick, state->server_tick, causes);
}

static void net_reconcile_update_authoritative_metadata(
    const NetPlayerState *state)
{
    if (!state) return;
    g.net_reconcile.authoritative_state_known = true;
    g.net_reconcile.authoritative_docked =
        (state->flags & 4u) != 0u;
    g.net_reconcile.authoritative_towed_count = state->towed_count;
}

static void net_observe_local_reconciliation(
    const NetPlayerState *state,
    const server_player_t *predicted_player,
    net_reconcile_pose_bits_t predicted_pose,
    uint32_t prediction_tick,
    uint16_t predicted_input_seq,
    bool bootstrap,
    bool has_unacked_input,
    bool transport_recovery)
{
    if (!state) return;

    net_reconcile_sample_t sample = {
        .bootstrap = bootstrap,
        .frontier_known =
            prediction_tick != 0 &&
            state->server_tick != 0 &&
            (state->has_input_tick_ack || net_is_loopback()),
        .entity_id = state->player_id,
        .server_tick = state->server_tick,
        .prediction_tick = prediction_tick,
        .predicted_input_seq = predicted_input_seq,
        .authoritative_input_seq = state->input_seq_ack,
        .input_frontier = net_reconcile_input_window(
            state, predicted_player, prediction_tick,
            predicted_input_seq, has_unacked_input),
        .semantic = net_reconcile_semantic_window(
            state, predicted_player),
        .transport_recovery = transport_recovery
            ? net_reconcile_tick_window(
                  state->server_tick, state->server_tick,
                  NET_RECONCILE_CAUSE_REBASE)
            : (net_reconcile_tick_window_t){0},
        .predicted = predicted_pose,
        .authoritative = net_reconcile_pose_bits(
            state->x, state->y, state->vx, state->vy, state->angle),
        .authoritative_root = NULL,
    };

    net_reconcile_class_t classification =
        net_reconcile_classify(&sample);
    uint8_t root[SIGNAL_AUTH_STATE_DIGEST_SIZE];
    const world_t *authority =
        local_server_world_const(&g.local_server);
    if (classification == NET_RECONCILE_NUMERIC_DRIFT &&
        !g.net_reconcile.first_numeric_drift_valid &&
        authority &&
        g.local_server.active &&
        net_is_loopback() &&
        authority->tick == state->server_tick) {
        signal_authoritative_state_digest(authority, root);
        sample.authoritative_root = root;
    }

    classification =
        net_reconcile_diagnostics_observe(&g.net_reconcile, &sample);
    net_reconcile_update_authoritative_metadata(state);
    if (classification == NET_RECONCILE_NUMERIC_DRIFT &&
        g.net_reconcile.class_count[NET_RECONCILE_NUMERIC_DRIFT] == 1u) {
        fprintf(stderr,
                "[net-drift] class=%s tick=%u prediction_tick=%u "
                "input_seq=%u ack=%u entity=player:%u domain=%s "
                "predicted_bits=0x%08x authoritative_bits=0x%08x\n",
                net_reconcile_class_name(classification),
                (unsigned)g.net_reconcile.first_server_tick,
                (unsigned)g.net_reconcile.first_prediction_tick,
                (unsigned)g.net_reconcile.first_predicted_input_seq,
                (unsigned)g.net_reconcile.first_authoritative_input_seq,
                (unsigned)g.net_reconcile.first_entity_id,
                net_reconcile_domain_name(g.net_reconcile.first_domain),
                (unsigned)g.net_reconcile.first_predicted_bits,
                (unsigned)g.net_reconcile.first_authoritative_bits);
    }
}

float net_prediction_latency_blend(void) {
    if (g.net_last_ack_rtt <= NET_REPLAY_LATENCY_BLEND_MIN_RTT_SEC)
        return 0.0f;
    return clampf((g.net_last_ack_rtt - NET_REPLAY_LATENCY_BLEND_MIN_RTT_SEC) /
                  (NET_REPLAY_LATENCY_BLEND_MAX_SEC -
                   NET_REPLAY_LATENCY_BLEND_MIN_RTT_SEC),
                  0.0f, 1.0f);
}

static bool net_replay_has_frames_after(uint32_t server_tick) {
    if (!g.net_prediction_tick_valid) return false;
    if (!replay_tick_after(g.net_prediction_tick, server_tick)) return false;
    return net_replay_first_after(server_tick) >= 0;
}

static bool net_replay_has_turn_after(uint32_t server_tick) {
    int first_after = net_replay_first_after(server_tick);
    if (first_after < 0) return false;
    for (int i = first_after; i < (int)g.net_replay_count; i++) {
        const input_replay_frame_t *frame = net_replay_frame_at(i);
        if (i >= g.net_replay_applied && fabsf(frame->intent.turn) > 0.01f)
            return true;
    }
    return false;
}

static bool net_replay_has_motion_after(uint32_t server_tick) {
    int first_after = net_replay_first_after(server_tick);
    if (first_after < 0) return false;
    for (int i = first_after; i < (int)g.net_replay_count; i++) {
        const input_replay_frame_t *frame = net_replay_frame_at(i);
        if (i >= g.net_replay_applied && replay_frame_has_motion(frame)) return true;
    }
    return false;
}

static bool net_local_turn_prediction_active(uint32_t server_tick) {
    return fabsf(LOCAL_PLAYER.input.turn) > 0.01f ||
           net_replay_has_turn_after(server_tick);
}

static bool net_local_motion_prediction_active(uint32_t server_tick) {
    return fabsf(LOCAL_PLAYER.input.turn) > 0.01f ||
           fabsf(LOCAL_PLAYER.input.thrust) > 0.01f ||
           LOCAL_PLAYER.input.boost ||
           LOCAL_PLAYER.input.reverse_thrust ||
           net_replay_has_motion_after(server_tick);
}

static bool should_defer_stale_unacked_motion(const NetPlayerState *state,
                                              bool has_unacked_input,
                                              float dist_sq) {
    if (!state || !net_local_prediction_enabled() || !has_unacked_input)
        return false;
    float defer_dist = LOCAL_PLAYER_STALE_ACK_DEFER_DIST;
    if (dist_sq > defer_dist * defer_dist) return false;
    if ((state->flags & 4) != 0) return true;
    if (!net_replay_enabled()) return true;
    return replay_tick_after(g.net_prediction_tick, state->server_tick) &&
           !net_replay_has_frames_after(state->server_tick);
}

static bool should_defer_active_prediction_motion(const NetPlayerState *state,
                                                  float dist_sq) {
    if (!state || !net_local_prediction_enabled() || !net_replay_enabled())
        return false;
    if ((state->flags & 4) != 0) return false;
    float defer_dist = LOCAL_PLAYER_STALE_ACK_DEFER_DIST;
    if (dist_sq > defer_dist * defer_dist) return false;
    if (!net_replay_has_frames_after(state->server_tick)) return false;
    return net_local_motion_prediction_active(state->server_tick);
}

static void apply_authoritative_local_motion(const NetPlayerState *state,
                                             server_player_t *sp) {
    sp->ship->pos.x = state->x;
    sp->ship->pos.y = state->y;
    sp->ship->vel.x = state->vx;
    sp->ship->vel.y = state->vy;
    sp->ship->angle = state->angle;
    if ((state->flags & 4) == 0)
        sp->docked = false;
}

static void sync_local_tow_state_from_authority(const NetPlayerState *state,
                                                server_player_t *sp) {
    if (!state || !sp) return;
    sp->ship->tractor_level = (int)state->tractor_level;
    if (g.tow_snapshot_received) return;

    int tow_cap = (int)(sizeof(sp->ship->towed_fragments) /
                        sizeof(sp->ship->towed_fragments[0]));
    int tow_count = state->towed_count;
    if (tow_count > tow_cap) tow_count = tow_cap;
    sp->ship->towed_count = (uint8_t)tow_count;
    for (int t = 0; t < tow_cap; t++) {
        uint16_t wire = (t < tow_count) ? state->towed_fragments[t] : 0xFFFFu;
        sp->ship->towed_fragments[t] =
            (wire != 0xFFFFu && wire < MAX_ASTEROIDS) ? (int16_t)wire : -1;
    }
}

static void apply_local_player_remote_flags(const NetPlayerState *state,
                                            server_player_t *sp) {
    /* Private pose acks can arrive before the corresponding beam endpoints. */
    if (g.net_pending_beam_seq && state->beam_input_seq &&
        !net_input_seq_after(g.net_pending_beam_seq, state->beam_input_seq))
        g.net_pending_beam_seq = 0;
    sp->beam_active      = (state->flags & 2) != 0;
    sp->beam_ineffective = (state->flags & 32) != 0;
    sp->beam_hit         = (state->flags & 64) != 0;
    sp->scan_active      = (state->flags & 8) != 0;
    sp->beam_start = v2(state->beam_start_x, state->beam_start_y);
    sp->beam_end   = v2(state->beam_end_x,   state->beam_end_y);
    sp->ship->tractor_active = (state->flags & 16) != 0;
    g.server_thrusting = (state->flags & 1) != 0;
}

/* Dock proximity is not carried by NetPlayerState. Re-derive it from the
 * authoritative position instead of clearing it whenever an undocked state
 * arrives. Clearing the flag left clients unable to emit an E-key dock action
 * until local movement prediction happened to run another sim step (and on
 * newly launched/legacy connections that step may not run at all). */
static void sync_local_undocked_dock_proximity(server_player_t *sp) {
    if (!sp) return;
    sp->in_dock_range = false;
    sp->nearby_station = -1;
    if (sp->docked) return;

    float best_d = INFINITY;
    for (int i = 0; i < MAX_STATIONS; i++) {
        const station_t *st = &g.world.stations[i];
        if (!station_exists(st) || !station_has_module(st, MODULE_DOCK))
            continue;
        float d_sq = v2_dist_sq(sp->ship->pos, st->pos);
        if (d_sq <= station_dock_range_sq(st) && d_sq < best_d) {
            best_d = d_sq;
            sp->nearby_station = i;
        }
    }
    sp->in_dock_range = sp->nearby_station >= 0;
}

static void sync_local_dock_state_from_authority(const NetPlayerState *state,
                                                 server_player_t *sp) {
    bool state_docked = (state->flags & 4) != 0;
    sp->docked = state_docked;
    sp->docking_approach = false;
    if (state_docked) {
        int station = nearest_station_index(sp->ship->pos);
        if (station >= 0 && station < MAX_STATIONS &&
            station_exists(&g.world.stations[station])) {
            sp->current_station = station;
            sp->nearby_station = station;
        }
        sp->in_dock_range = true;
    } else {
        sync_local_undocked_dock_proximity(sp);
    }
}

static void frame_camera_on_authoritative_baseline(const server_player_t *sp) {
    if (!sp) return;
    g.camera_pos = sp->ship->pos;
    g.camera_initialized = true;
    g.camera_station_index = -1;
    g.camera_station_side = 0;
    g.camera_station_v_side = 0;
    g.camera_drift_timer = 0.0f;
    g.net_motion.render_forward = v2(0, 0);
    g.local_player_render_offset = v2(0.0f, 0.0f);
}

static void accept_initial_local_player_state(const NetPlayerState *state,
                                              server_player_t *sp) {
    bool state_docked = (state->flags & 4) != 0;
    apply_authoritative_local_motion(state, sp);
    sync_local_dock_state_from_authority(state, sp);
    apply_local_player_remote_flags(state, sp);

    net_replay_reset();
    net_anchor_prediction_tick(state->server_tick, false);
    g.net_local_state_ready = true;
    g.was_docked = state_docked;
    g.action_predict_timer = 0.0f;
    frame_camera_on_authoritative_baseline(sp);
}

static void accept_docked_local_player_state(const NetPlayerState *state,
                                             server_player_t *sp) {
    vec2 before_pos = sp->ship->pos;
    apply_authoritative_local_motion(state, sp);
    sync_local_dock_state_from_authority(state, sp);
    apply_local_player_remote_flags(state, sp);
    net_replay_reset();
    net_anchor_prediction_tick(state->server_tick, false);
    g.was_docked = true;
    if (!g.camera_initialized ||
        v2_dist_sq(before_pos, sp->ship->pos) > 20.0f * 20.0f) {
        frame_camera_on_authoritative_baseline(sp);
    } else {
        g.local_player_render_offset = v2(0.0f, 0.0f);
    }
}

static void accept_authoritative_local_launch_state(const NetPlayerState *state,
                                                    server_player_t *sp) {
    apply_authoritative_local_motion(state, sp);
    sync_local_dock_state_from_authority(state, sp);
    apply_local_player_remote_flags(state, sp);
    net_replay_reset();
    net_anchor_prediction_tick(state->server_tick, false);
    g.action_predict_timer = 0.0f;
    net_frame_camera_on_undock(sp);
}

void net_frame_camera_on_undock(const server_player_t *sp) {
    g.camera_station_index = -1;
    g.camera_station_side = 0;
    g.camera_station_v_side = 0;
    g.camera_drift_timer = 0.0f;
    if (!g.camera_initialized ||
        v2_dist_sq(sp->ship->pos, g.camera_pos) >= 140.0f * 140.0f)
        frame_camera_on_authoritative_baseline(sp);
}

typedef struct {
    int index;
    vec2 pos;
    vec2 vel;
    float rotation;
    float spin;
    float age;
    uint8_t tow_hardpoint_tag;
} net_local_tow_replay_pose_t;

typedef struct {
    int asteroid_count;
    net_local_tow_replay_pose_t asteroids[10];
    int pod_count;
    net_local_tow_replay_pose_t pods[10];
    bool scaffold_active;
    net_local_tow_replay_pose_t scaffold;
} net_local_tow_replay_guard_t;

static net_local_tow_replay_pose_t net_local_tow_replay_pose(
    int index, vec2 pos, vec2 vel,
    float rotation, float spin, float age)
{
    return (net_local_tow_replay_pose_t){
        .index = index,
        .pos = pos,
        .vel = vel,
        .rotation = rotation,
        .spin = spin,
        .age = age,
    };
}

static void net_local_tow_replay_guard_capture(
    net_local_tow_replay_guard_t *guard,
    const server_player_t *sp)
{
    if (!guard) return;
    memset(guard, 0, sizeof(*guard));
    guard->scaffold.index = -1;
    if (!sp || !sp->ship) return;

    int asteroid_count = ship_towed_fragment_count(sp->ship);
    for (int t = 0; t < asteroid_count; t++) {
        int idx = sp->ship->towed_fragments[t];
        if (idx < 0 || idx >= MAX_ASTEROIDS ||
            !g.world.asteroids[idx].active) {
            continue;
        }
        int save = guard->asteroid_count++;
        const asteroid_t *asteroid = &g.world.asteroids[idx];
        guard->asteroids[save] = net_local_tow_replay_pose(
            idx, asteroid->pos, asteroid->vel,
            asteroid->rotation, asteroid->spin, asteroid->age);
    }

    int pod_count = ship_towed_pod_count(sp->ship);
    for (int t = 0; t < pod_count; t++) {
        int idx = sp->ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS ||
            !g.world.cargo_pods[idx].active) {
            continue;
        }
        int save = guard->pod_count++;
        const cargo_pod_t *pod = &g.world.cargo_pods[idx];
        guard->pods[save] = net_local_tow_replay_pose(
            idx, pod->pos, pod->vel,
            pod->rotation, pod->spin, pod->age);
        guard->pods[save].tow_hardpoint_tag = pod->tow_hardpoint_tag;
    }

    int scaffold_idx = sp->ship->towed_scaffold;
    if (scaffold_idx >= 0 && scaffold_idx < MAX_SCAFFOLDS &&
        g.world.scaffolds[scaffold_idx].active) {
        const scaffold_t *scaffold = &g.world.scaffolds[scaffold_idx];
        guard->scaffold_active = true;
        guard->scaffold = net_local_tow_replay_pose(
            scaffold_idx, scaffold->pos, scaffold->vel,
            scaffold->rotation, scaffold->spin, scaffold->age);
    }
}

static void net_local_tow_replay_guard_restore(
    const net_local_tow_replay_guard_t *guard)
{
    if (!guard) return;
    for (int i = 0; i < guard->asteroid_count; i++) {
        const net_local_tow_replay_pose_t *saved = &guard->asteroids[i];
        if (saved->index < 0 || saved->index >= MAX_ASTEROIDS) continue;
        asteroid_t *asteroid = &g.world.asteroids[saved->index];
        asteroid->pos = saved->pos;
        asteroid->vel = saved->vel;
        asteroid->rotation = saved->rotation;
        asteroid->spin = saved->spin;
        asteroid->age = saved->age;
    }
    for (int i = 0; i < guard->pod_count; i++) {
        const net_local_tow_replay_pose_t *saved = &guard->pods[i];
        if (saved->index < 0 || saved->index >= MAX_CARGO_PODS) continue;
        cargo_pod_t *pod = &g.world.cargo_pods[saved->index];
        pod->pos = saved->pos;
        pod->vel = saved->vel;
        pod->rotation = saved->rotation;
        pod->spin = saved->spin;
        pod->age = saved->age;
        pod->tow_hardpoint_tag = saved->tow_hardpoint_tag;
    }
    if (guard->scaffold_active &&
        guard->scaffold.index >= 0 &&
        guard->scaffold.index < MAX_SCAFFOLDS) {
        const net_local_tow_replay_pose_t *saved = &guard->scaffold;
        scaffold_t *scaffold = &g.world.scaffolds[saved->index];
        scaffold->pos = saved->pos;
        scaffold->vel = saved->vel;
        scaffold->rotation = saved->rotation;
        scaffold->spin = saved->spin;
        scaffold->age = saved->age;
    }
}

static bool net_replay_reconcile_player(const NetPlayerState *state,
                                         server_player_t *sp,
                                         int *out_replayed,
                                         bool use_input_clock) {
    *out_replayed = 0;
    if (!net_replay_enabled()) return false;
    uint32_t server_tick = state->server_tick;
    if (server_tick == 0 && !g.net_prediction_tick_valid) return false;

    if (!g.net_prediction_tick_valid) {
        net_anchor_prediction_tick(server_tick, true);
    }

    if ((state->flags & 4) != 0) {
        apply_authoritative_local_motion(state, sp);
        net_anchor_prediction_tick(server_tick, true);
        return true;
    }

    int first_after = net_replay_first_after(server_tick);
    if (first_after < 0 && replay_tick_after(g.net_prediction_tick, server_tick))
        return false;
    if (net_replay_missing_prefix(server_tick, first_after)) return false;
    uint32_t drift_tick = replay_drift_tick(server_tick);
    if (drift_tick != server_tick) first_after = net_replay_first_after(drift_tick);
    else confirmed_launch_tick = 0;
    int first_tick = first_after;
    if (use_input_clock && state->input_seq_ack && state->input_tick_ack &&
        !replay_tick_after(state->input_tick_ack, server_tick) &&
        !sp->autopilot_mode && !sp->docking_approach &&
        !sp->ship->towed_count && !sp->ship->towed_pod_count &&
        sp->ship->towed_scaffold < 0) {
        first_after = net_replay_first_unapplied(state);
    }

    sim_events_t saved_events = g.world.events;
    net_local_tow_replay_guard_t tow_guard;
    net_local_tow_replay_guard_capture(&tow_guard, sp);
    apply_authoritative_local_motion(state, sp);
    /* Keep the next predicted step contiguous even if confirmation overtook it. */
    uint32_t last_tick = drift_tick;
    int replay_count = (int)g.net_replay_count;
    vec2 coast = sp->ship->vel;
    uint32_t transit = confirmed_launch_tick ? snapshot_transit_ticks() : 0;
    if (!transit && confirmed_launch_tick)
        transit = (confirmed_launch_tick - predicted_launch_tick + 1u) / 2;
    uint32_t capture_tick = g.net_prediction_tick - transit;
    float live_boost_timer = sp->boost_hold_timer;
    for (int i = first_after; i >= 0 && i < replay_count; i++) {
        input_replay_frame_t *frame = net_replay_frame_at(i);
        if (i < g.net_replay_applied) continue;
        frame->position_before = sp->ship->pos;
        sp->input = replay_player_input(&frame->intent);
        sp->boost_hold_timer = frame->boost_hold_timer;
        if (!replay_tick_after(frame->tick, drift_tick)) {
            /* The snapshot includes base drift. Advance the additional input
             * displacement over one way of the pending round trip. */
            float drag = ship_hull_def(sp->ship)->drag;
            coast = v2_scale(coast, 1.0f / (1.0f + drag * frame->dt));
            vec2 drift = v2_scale(v2_add(coast, sp->ship->vel), frame->dt * 0.5f);
            sp->ship->pos = v2_sub(sp->ship->pos, drift);
        } else if (confirmed_launch_tick && !replay_tick_after(frame->tick, capture_tick)) {
            /* The launch lead predates this snapshot. Keep its recorded travel
             * so a new contact impulse acts only over the return journey. */
            vec2 change = v2_sub(sp->ship->vel, frame->velocity_before);
            sp->ship->pos = v2_sub(sp->ship->pos, v2_scale(change, frame->dt));
        }
        world_sim_step_player_only(&g.world, g.local_player_slot, frame->dt);
        if (replay_tick_after(frame->tick, last_tick)) last_tick = frame->tick;
        (*out_replayed)++;
    }
    /* Player snapshots and towable motion use independent streams. The
     * towable is already predicted to the local present when an older player
     * baseline arrives, so replay may use a temporary copy for its reaction
     * on the ship but must not advance that live towable a second time. */
    sp->boost_hold_timer = live_boost_timer;
    net_local_tow_replay_guard_restore(&tow_guard);
    net_adopt_local_tow_prediction(0.0f);
    g.world.events = saved_events;

    g.net_prediction_tick = *out_replayed ? last_tick : server_tick;
    g.net_prediction_tick_valid = true;
    int consumed = replay_count - *out_replayed;
    /* Keep contiguous tick coverage when the input ACK advances faster
     * than the snapshot. Retained history must never apply a turn twice. */
    g.net_replay_applied = 0;
    if (*out_replayed && first_tick >= 0 && first_tick < consumed) {
        g.net_replay_applied = (uint16_t)(consumed - first_tick);
        consumed = first_tick;
    }
    g.net_replay_start = (g.net_replay_start + consumed) % NET_REPLAY_FRAME_CAP;
    g.net_replay_count = (uint16_t)(replay_count - consumed);
    return true;
}

static bool net_replay_reconcile_local_player(const NetPlayerState *state,
                                              server_player_t *sp,
                                              int *out_replayed) {
    return net_replay_reconcile_player(state, sp, out_replayed, !net_is_loopback());
}

static bool smoke_acknowledged_turn_prefix(server_player_t *sp,
                                            NetPlayerState state) {
    sp->ship->towed_count = 0;
    sp->ship->towed_pod_count = 0;
    sp->ship->towed_scaffold = -1;
    sp->autopilot_mode = false;
    sp->docking_approach = false;
    g.net_prediction_tick = 103;
    g.net_replay_start = NET_REPLAY_FRAME_CAP - 1;
    g.net_replay_count = 3;
    for (int i = 0; i < 3; ++i) {
        *net_replay_frame_at(i) = (input_replay_frame_t){
            .tick = 101u + (uint32_t)i, .input_seq = (uint16_t)(5 + i),
            .intent = {.turn = i == 2 ? -1.0f : 1.0f}, .dt = SIM_DT,
        };
    }
    state.server_tick = state.input_tick_ack = 100;
    state.input_seq_ack = 6;
    int replayed;
    if (!net_replay_reconcile_player(&state, sp, &replayed, true) ||
        replayed != 1 || g.net_replay_count != 3) return false;
    float heading = sp->ship->angle;
    state.server_tick = 101;
    state.input_seq_ack = 0;
    if (!net_replay_reconcile_player(&state, sp, &replayed, true) ||
        replayed != 1 || g.net_replay_count != 2 ||
        sp->ship->angle != heading) return false;
    g.net_replay_start = (g.net_replay_start + 1) % NET_REPLAY_FRAME_CAP;
    --g.net_replay_count;
    --g.net_replay_applied;
    return !net_replay_reconcile_player(&state, sp, &replayed, true);
}

int net_smoke_local_tow_replay_stability_check(void) {
    const int player_idx = 0;
    const int pod_idx = MAX_CARGO_PODS - 1;
    server_player_t *sp = &g.world.players[player_idx];
    if (!sp->ship) return 0;

    bool saved_net_authority_enabled = g.net_authority_enabled;
    bool saved_net_input_tick_protocol = g.net_input_tick_protocol;
    int saved_local_player_slot = g.local_player_slot;
    uint32_t saved_prediction_tick = g.net_prediction_tick;
    bool saved_prediction_tick_valid = g.net_prediction_tick_valid;
    uint16_t saved_replay_start = g.net_replay_start;
    uint16_t saved_replay_count = g.net_replay_count;
    uint16_t saved_replay_applied = g.net_replay_applied;
    input_replay_frame_t saved_replay[NET_REPLAY_FRAME_CAP];
    memcpy(saved_replay, g.net_replay, sizeof(saved_replay));
    server_player_t saved_player = *sp;
    ship_t saved_ship = *sp->ship;
    cargo_pod_t saved_world_pod = g.world.cargo_pods[pod_idx];
    cargo_pod_t saved_prev_pod = g.cargo_pod_interp.prev[pod_idx];
    cargo_pod_t saved_curr_pod = g.cargo_pod_interp.curr[pod_idx];
    float saved_pod_elapsed = g.cargo_pod_interp.elapsed[pod_idx];
    sim_events_t saved_events = g.world.events;
    bool saved_player_only_mode = g.world.player_only_mode;

    g.net_authority_enabled = true;
    g.net_input_tick_protocol = true;
    g.local_player_slot = player_idx;
    sp->connected = true;
    sp->docked = false;
    sp->ship->pos = saved_ship.pos;
    sp->ship->vel = v2(0.0f, 0.0f);
    sp->ship->towed_count = 0;
    memset(sp->ship->towed_fragments, -1,
           sizeof(sp->ship->towed_fragments));
    sp->ship->towed_pod_count = 1;
    memset(sp->ship->towed_pods, -1, sizeof(sp->ship->towed_pods));
    sp->ship->towed_pods[0] = (int16_t)pod_idx;
    sp->ship->towed_scaffold = -1;

    cargo_pod_t replay_pod = {0};
    replay_pod.active = true;
    replay_pod.kind = CARGO_POD_CARGO;
    replay_pod.commodity = COMMODITY_FERRITE_INGOT;
    replay_pod.radius = 18.0f;
    replay_pod.quantity = 12;
    replay_pod.pos = v2_add(sp->ship->pos, v2(260.0f, 35.0f));
    replay_pod.vel = v2(30.0f, -4.0f);
    cargo_pod_set_player_tractor(&replay_pod, player_idx);
    g.world.cargo_pods[pod_idx] = replay_pod;
    g.cargo_pod_interp.prev[pod_idx] = replay_pod;
    g.cargo_pod_interp.curr[pod_idx] = replay_pod;
    g.cargo_pod_interp.elapsed[pod_idx] = 0.0f;

    g.net_prediction_tick = 102;
    g.net_prediction_tick_valid = true;
    g.net_replay_start = 0;
    g.net_replay_count = 2;
    g.net_replay_applied = 0;
    memset(g.net_replay, 0, sizeof(g.net_replay));
    for (int i = 0; i < 2; i++) {
        g.net_replay[i].tick = (uint32_t)(101 + i);
        g.net_replay[i].dt = SIM_DT;
        g.net_replay[i].intent.mining_target_hint = -1;
    }

    NetPlayerState authority = {0};
    authority.player_id = (uint8_t)player_idx;
    authority.active = true;
    authority.x = sp->ship->pos.x;
    authority.y = sp->ship->pos.y;
    authority.angle = sp->ship->angle;
    authority.server_tick = 100;

    int replayed = 0;
    bool reconciled = net_replay_reconcile_local_player(
        &authority, sp, &replayed);
    const cargo_pod_t *after = &g.world.cargo_pods[pod_idx];
    bool pod_preserved =
        memcmp(after, &replay_pod, sizeof(replay_pod)) == 0;
    authority.input_seq_ack = 4;
    authority.input_tick_ack = 100;
    authority.server_tick = 101;
    g.net_replay[0].input_seq = g.net_replay[1].input_seq = 5;
    bool coast_once = net_replay_first_unapplied(&authority) == 1;
    authority.input_seq_ack = 5;
    coast_once &= net_replay_first_unapplied(&authority) == 1;
    g.net_replay[1].intent.thrust = 1.0f;
    coast_once &= net_replay_first_unapplied(&authority) == -1;
    g.net_replay[1].intent.thrust = 0.0f;
    authority.input_seq_ack = 4;
    authority.server_tick = 102;
    coast_once &= net_replay_first_unapplied(&authority) == -1;
    g.net_replay[1].intent.thrust = 1.0f;
    coast_once &= net_replay_first_unapplied(&authority) == 1;
    bool turn_once = smoke_acknowledged_turn_prefix(sp, authority);
    int ok = turn_once && coast_once && reconciled && replayed == 2 &&
        pod_preserved &&
        isfinite(sp->ship->pos.x) && isfinite(sp->ship->pos.y) &&
        isfinite(sp->ship->vel.x) && isfinite(sp->ship->vel.y);

    ok &= smoke_remote_release(pod_idx);
    g.net_authority_enabled = saved_net_authority_enabled;
    g.net_input_tick_protocol = saved_net_input_tick_protocol;
    g.local_player_slot = saved_local_player_slot;
    g.net_prediction_tick = saved_prediction_tick;
    g.net_prediction_tick_valid = saved_prediction_tick_valid;
    g.net_replay_start = saved_replay_start;
    g.net_replay_count = saved_replay_count;
    g.net_replay_applied = saved_replay_applied;
    memcpy(g.net_replay, saved_replay, sizeof(saved_replay));
    *sp = saved_player;
    if (sp->ship) *sp->ship = saved_ship;
    g.world.cargo_pods[pod_idx] = saved_world_pod;
    g.cargo_pod_interp.prev[pod_idx] = saved_prev_pod;
    g.cargo_pod_interp.curr[pod_idx] = saved_curr_pod;
    g.cargo_pod_interp.elapsed[pod_idx] = saved_pod_elapsed;
    g.world.events = saved_events;
    g.world.player_only_mode = saved_player_only_mode;
    return ok ? 1 : 0;
}

static void client_reset_player_slot(int player_slot) {
    if (player_slot < 0 || player_slot >= MAX_PLAYERS) return;
    world_player_ship_slot_release(&g.world, player_slot);
    world_player_runtime_slot_reset(&g.world, player_slot);
    (void)world_player_ship_slot_activate(&g.world, player_slot);
}

static bool client_move_player_slot(int dst_slot, int src_slot) {
    if (dst_slot < 0 || dst_slot >= MAX_PLAYERS ||
        src_slot < 0 || src_slot >= MAX_PLAYERS || dst_slot == src_slot) {
        return false;
    }
    server_player_t controller = g.world.players[src_slot];
    if (!world_player_transfer_ship_state(&g.world, dst_slot, src_slot))
        return false;

    server_player_t *dst = &g.world.players[dst_slot];
    server_connection_t *connection = dst->connection;
    server_replication_t *replication = dst->replication;
    entity_ref_t ship_ref = dst->ship_ref;
    uint32_t ship_asset_id = dst->ship_asset_id;
    *dst = controller;
    dst->connection = connection;
    dst->replication = replication;
    dst->ship_ref = ship_ref;
    dst->ship_asset_id = ship_asset_id;
    world_rebind_ship_controllers(&g.world);

    world_player_runtime_slot_reset(&g.world, src_slot);
    (void)world_player_ship_slot_activate(&g.world, src_slot);
    return true;
}

void on_player_join(uint8_t player_id) {
    if (player_id >= MAX_PLAYERS) return;
    g.world.players[player_id].connected = true;
    g.world.players[player_id].id = player_id;
    /* Don't show join notice here — callsign hasn't arrived yet.
     * We detect new players in apply_remote_player_state instead. */
}

void on_player_leave(uint8_t player_id) {
    if (player_id >= MAX_PLAYERS) return;
    const NetPlayerState *ps = &net_get_players()[player_id];
    if ((int)player_id != g.local_player_slot) {
        if (ps->callsign[0])
            set_notice("%s left.", ps->callsign);
        else
            set_notice("Pilot left.");
        client_reset_player_slot(player_id);
    } else {
        g.world.players[player_id].connected = false;
    }
    memset(&g.player_interp.prev[player_id], 0,
           sizeof(g.player_interp.prev[player_id]));
    memset(&g.player_interp.curr[player_id], 0,
           sizeof(g.player_interp.curr[player_id]));
    g.player_interp.elapsed[player_id] = 0.0f;
    pilot_paths[player_id].count = 0;
    g.scanned_players[player_id] = false;
}

static void net_collect_towed_asteroids(bool towed[MAX_ASTEROIDS]) {
    memset(towed, 0, sizeof(bool) * MAX_ASTEROIDS);

    for (int p = 0; p < MAX_PLAYERS; p++) {
        const server_player_t *sp = &g.world.players[p];
        if (!sp->connected) continue;
        int tow_count = sp->ship->towed_count;
        int tow_cap = (int)(sizeof(sp->ship->towed_fragments) /
                            sizeof(sp->ship->towed_fragments[0]));
        if (tow_count > tow_cap) tow_count = tow_cap;
        for (int t = 0; t < tow_count; t++) {
            int idx = sp->ship->towed_fragments[t];
            if (idx >= 0 && idx < MAX_ASTEROIDS) towed[idx] = true;
        }
    }

    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        const npc_ship_t *npc = &g.world.npc_ships[n];
        if (!npc->active) continue;
        int idx = npc_towed_fragment_index(npc);
        if (idx >= 0 && idx < MAX_ASTEROIDS) towed[idx] = true;
    }

    /* Furnace/hopper tractors are published as interactions instead of a
     * single asteroid ownership binding because two station modules pull the
     * same fragment. Treat those targets as tow-driven for render prediction:
     * constant-velocity extrapolation over the 10 Hz motion stream is much
     * closer than applying ambient drag and snapping to every acceleration
     * update. */
    for (int i = 0; i < g.world.interactions.count; i++) {
        const sim_interaction_t *interaction =
            &g.world.interactions.items[i];
        if (interaction->type != SIM_INTERACTION_TRACTOR_BEAM ||
            interaction->visual !=
                SIM_INTERACTION_VISUAL_STATION_FRAGMENT_TRACTOR ||
            interaction->target.type != SIM_INTERACTION_ENTITY_ASTEROID) {
            continue;
        }
        int idx = interaction->target.index;
        if (idx >= 0 && idx < MAX_ASTEROIDS) towed[idx] = true;
    }
}

static void presentation_apply_critical_motion_correction(
    vec2 previous_pos, vec2 previous_vel,
    vec2 current_pos, vec2 current_vel,
    float elapsed, float correction_sec,
    vec2 *presented_pos, vec2 *presented_vel)
{
    if (!presented_pos || !presented_vel || correction_sec <= 0.0f)
        return;

    float omega = 4.0f / correction_sec;
    float decay = expf(-omega * elapsed);
    vec2 pos_error = v2_sub(previous_pos, current_pos);
    vec2 vel_error = v2_sub(previous_vel, current_vel);
    vec2 c = v2_add(vel_error, v2_scale(pos_error, omega));
    vec2 offset = v2_scale(
        v2_add(pos_error, v2_scale(c, elapsed)), decay);
    vec2 offset_vel = v2_scale(
        v2_sub(vel_error, v2_scale(c, omega * elapsed)), decay);
    *presented_pos = v2_add(*presented_pos, offset);
    *presented_vel = v2_add(*presented_vel, offset_vel);
}

static void mark_tow_path(const tow_link_t *link, const tow_link_t **next) {
    if (link->profile != TOW_PROFILE_SHIP_FRAGMENT ||
        link->source.index == WORLD_PLAYER_SHIP_BASE + g.local_player_slot) return;
    int i = link->source.index < WORLD_NPC_SHIP_BASE
        ? (link->source.index - WORLD_PLAYER_SHIP_BASE) * PILOT_TOW_SLOTS + link->slot
        : PILOT_TOW_CAP + link->source.index - WORLD_NPC_SHIP_BASE;
    next[i] = link;
    tow_path_id[link->target.index] = (uint16_t)(i + 1);
}

static void update_tow_path(int slot, uint32_t tick, bool same_identity) {
    if (!tow_path_id[slot]) return;
    int i = tow_path_id[slot] - 1;
    const asteroid_t *rock = &g.asteroid_interp.curr[slot];
    remote_path_t *path = &tow_paths[i].path;
    if (!rock->active || !same_identity) path->count = 0;
    if (!rock->active || !tick || g.local_player_slot < 0 ||
        g.local_player_slot >= MAX_PLAYERS || !LOCAL_PLAYER.ship ||
        v2_dist_sq(rock->pos, LOCAL_PLAYER.ship->pos) > 1200.0f * 1200.0f) {
        path->count = 0;
        return;
    }
    if (tow_paths[i].attached && (int32_t)(tick - tow_paths[i].attached) < 0) return;
    remote_pose_t pose = {tick, rock->pos, rock->vel, 0};
    remote_path_push(path, &playback_clock, pose, REMOTE_PLAYER_RENDER_EXTRAPOLATE_MAX_SEC, false);
}

static asteroid_t asteroid_render_state_at(int slot, float elapsed,
                                           bool towed) {
    const asteroid_t *prev = &g.asteroid_interp.prev[slot];
    const asteroid_t *curr = &g.asteroid_interp.curr[slot];
    asteroid_t out = *curr;
    if (!curr->active) return out;

    elapsed = clampf(elapsed, 0.0f, ASTEROID_RENDER_PREDICT_MAX_SEC);
    bool acceleration_valid = towed &&
        !net_local_player_towing_asteroid(slot) &&
        g.asteroid_interp.acceleration_valid[slot];
    asteroid_presentation_predict_motion_accelerated(
        curr, elapsed, towed,
        g.asteroid_interp.acceleration[slot], acceleration_valid,
        &out.pos, &out.vel);
    out.age += elapsed;
    out.rotation = wrap_angle(curr->rotation + curr->spin * elapsed);

    if (prev->active) {
        /* Critically damp the visual-to-authoritative offset. Unlike a
         * position-only lerp, this is continuous in both position and
         * velocity when a correction arrives. */
        float omega = 4.0f / ASTEROID_RENDER_CORRECTION_SEC;
        float decay = expf(-omega * elapsed);
        presentation_apply_critical_motion_correction(
            prev->pos, prev->vel, curr->pos, curr->vel,
            elapsed, ASTEROID_RENDER_CORRECTION_SEC,
            &out.pos, &out.vel);

        float rotation_error = nearest_angle_delta(curr->rotation,
                                                   prev->rotation);
        float spin_error = prev->spin - curr->spin;
        float rotation_c = spin_error + omega * rotation_error;
        float rotation_offset =
            (rotation_error + rotation_c * elapsed) * decay;
        out.rotation = wrap_angle(out.rotation + rotation_offset);
        out.spin += (spin_error - omega * rotation_c * elapsed) * decay;
    }
    if (tow_path_id[slot] && !net_local_player_towing_asteroid(slot)) {
        const remote_path_t *path = &tow_paths[tow_path_id[slot] - 1].path;
        if (path->count) {
            remote_pose_t pose = remote_path_sample(
                path, &playback_clock, REMOTE_PLAYER_RENDER_EXTRAPOLATE_MAX_SEC);
            out.pos = pose.pos;
            out.vel = pose.vel;
        }
    }
    return out;
}

static void asteroid_note_authoritative_motion(
    int slot, vec2 next_velocity, bool tow_driven, bool same_identity)
{
    if (slot < 0 || slot >= MAX_ASTEROIDS ||
        !isfinite(next_velocity.x) || !isfinite(next_velocity.y)) return;

    float gap = g.asteroid_interp.snapshot_elapsed[slot];
    bool usable_gap = isfinite(gap) && gap >= SIM_DT && gap <= 1.0f;
    if (same_identity && tow_driven &&
        g.asteroid_interp.snapshot_valid[slot] && usable_gap) {
        vec2 dv = v2_sub(next_velocity,
                         g.asteroid_interp.snapshot_vel[slot]);
        vec2 acceleration = v2_scale(dv, 1.0f / gap);
        float length = v2_len(acceleration);
        if (isfinite(length) &&
            length <= ASTEROID_PRESENTATION_MAX_ACCEL * 4.0f) {
            if (length > ASTEROID_PRESENTATION_MAX_ACCEL) {
                acceleration = v2_scale(
                    acceleration,
                    ASTEROID_PRESENTATION_MAX_ACCEL / length);
            }
            g.asteroid_interp.acceleration[slot] = acceleration;
            g.asteroid_interp.acceleration_valid[slot] = true;
        } else {
            g.asteroid_interp.acceleration_valid[slot] = false;
        }
    } else {
        g.asteroid_interp.acceleration_valid[slot] = false;
    }
    g.asteroid_interp.snapshot_vel[slot] = next_velocity;
    g.asteroid_interp.snapshot_elapsed[slot] = 0.0f;
    g.asteroid_interp.snapshot_valid[slot] = same_identity || tow_driven;
}

static void npc_playback_update(int slot, uint32_t tick) {
    const client_npc_render_state_t *npc = &g.npc_interp.curr[slot];
    const client_npc_render_state_t *prev = &g.npc_interp.prev[slot];
    remote_path_t *path = &npc_paths[slot];
    if (!prev->active || prev->worker_id != npc->worker_id) path->count = 0;
    if (!npc->active || !tick) {
        path->count = 0;
        return;
    }
    remote_pose_t pose = {tick, npc->pos, npc->vel, npc->angle};
    remote_path_push(path, &playback_clock, pose, NPC_RENDER_EXTRAPOLATE_MAX_SEC, false);
}

static client_npc_render_state_t npc_render_state_at(int slot, float elapsed) {
    const client_npc_render_state_t *prev = &g.npc_interp.prev[slot];
    const client_npc_render_state_t *curr = &g.npc_interp.curr[slot];
    client_npc_render_state_t out = *curr;
    if (!curr->active) return out;

    if (npc_paths[slot].count) {
        remote_pose_t pose = remote_path_sample(
            &npc_paths[slot], &playback_clock, NPC_RENDER_EXTRAPOLATE_MAX_SEC);
        out.pos = pose.pos;
        out.vel = pose.vel;
        out.angle = pose.angle;
        return out;
    }

    out.pos.x += curr->vel.x * elapsed;
    out.pos.y += curr->vel.y * elapsed;

    if (prev->active) {
        /* Preserve both position and velocity across a late sparse update,
         * then critically damp the visual offset. A position-only lerp
         * visibly kicks tractor emitters after a long extrapolation gap. */
        presentation_apply_critical_motion_correction(
            prev->pos, prev->vel, curr->pos, curr->vel,
            elapsed, NPC_RENDER_CORRECTION_SEC,
            &out.pos, &out.vel);
        float blend = clampf(elapsed / NPC_RENDER_CORRECTION_SEC, 0.0f, 1.0f);
        out.angle = lerp_angle(prev->angle, out.angle, blend);
    }
    return out;
}

static void npc_interp_begin_update(int slot) {
    if (slot < 0 || slot >= MAX_NPC_SHIPS) return;
    float elapsed = clampf(g.npc_interp.elapsed[slot], 0.0f,
                           NPC_RENDER_EXTRAPOLATE_MAX_SEC);
    g.npc_interp.prev[slot] = npc_render_state_at(slot, elapsed);
    g.npc_interp.elapsed[slot] = 0.0f;
}

bool net_remote_npc_presentation(
    int index, vec2 *out_pos, vec2 *out_vel) {
    if (index < 0 || index >= MAX_NPC_SHIPS ||
        !out_pos || !out_vel || !g.npc_interp.curr[index].active) {
        return false;
    }
    client_npc_render_state_t presented = npc_render_state_at(
        index, g.npc_interp.elapsed[index]);
    if (!presented.active) return false;
    *out_pos = presented.pos;
    *out_vel = presented.vel;
    return true;
}

static scaffold_t scaffold_render_state_at(int slot, float elapsed) {
    const scaffold_t *prev = &g.scaffold_interp.prev[slot];
    const scaffold_t *curr = &g.scaffold_interp.curr[slot];
    scaffold_t out = *curr;
    if (!curr->active) return out;

    out.pos.x += curr->vel.x * elapsed;
    out.pos.y += curr->vel.y * elapsed;

    if (prev->active &&
        prev->state == curr->state &&
        prev->module_type == curr->module_type) {
        presentation_apply_critical_motion_correction(
            prev->pos, prev->vel, curr->pos, curr->vel,
            elapsed, SCAFFOLD_RENDER_CORRECTION_SEC, &out.pos, &out.vel);
    }
    return out;
}

static void scaffold_interp_begin_update(int slot) {
    if (slot < 0 || slot >= MAX_SCAFFOLDS) return;
    float elapsed = clampf(g.scaffold_interp.elapsed[slot], 0.0f,
                           SCAFFOLD_RENDER_EXTRAPOLATE_MAX_SEC);
    g.scaffold_interp.prev[slot] =
        scaffold_render_state_at(slot, elapsed);
    g.scaffold_interp.elapsed[slot] = 0.0f;
}

bool net_remote_asteroid_presentation(
    int index, vec2 *out_pos, vec2 *out_vel) {
    if (index < 0 || index >= MAX_ASTEROIDS ||
        !out_pos || !out_vel ||
        !g.asteroid_interp.curr[index].active) {
        return false;
    }
    bool towed[MAX_ASTEROIDS];
    net_collect_towed_asteroids(towed);
    asteroid_t presented = asteroid_render_state_at(
        index, g.asteroid_interp.elapsed[index], towed[index]);
    if (!presented.active) return false;
    *out_pos = presented.pos;
    *out_vel = presented.vel;
    return true;
}

bool net_remote_scaffold_presentation(
    int index, vec2 *out_pos, vec2 *out_vel) {
    if (index < 0 || index >= MAX_SCAFFOLDS ||
        !out_pos || !out_vel ||
        !g.scaffold_interp.curr[index].active) {
        return false;
    }
    scaffold_t presented = scaffold_render_state_at(
        index, g.scaffold_interp.elapsed[index]);
    if (!presented.active) return false;
    *out_pos = presented.pos;
    *out_vel = presented.vel;
    return true;
}

static bool cargo_pod_free_motion(const cargo_pod_t *pod) {
    return !cargo_pod_has_player_tractor(pod) && !cargo_pod_has_module_tractor(pod);
}

static void cargo_pod_predict_motion(cargo_pod_t *out, float elapsed, bool free_motion) {
    if (free_motion) {
        /* Sum the same fixed-step displacement series as sim_body_integrate. */
        float step = 1.0f / (1.0f + CARGO_POD_AMBIENT_DRAG * SIM_DT);
        float retained = powf(step, elapsed / SIM_DT);
        float travel = SIM_DT * (1.0f - retained) / (1.0f - step);
        out->pos = v2_add(out->pos, v2_scale(out->vel, travel));
        out->vel = v2_scale(out->vel, retained);
    } else {
        out->pos = v2_add(out->pos, v2_scale(out->vel, elapsed));
    }
}

static bool remote_pod_tow(const cargo_pod_t *pod) {
    return pod->tractor.kind == TRACTOR_SOURCE_NPC ||
        (cargo_pod_has_player_tractor(pod) &&
         cargo_pod_player_tractor(pod) != g.local_player_slot);
}

/* Slots can be recycled between snapshots. Beyond the largest server
 * prediction tolerance, blending turns a replacement into a projectile. */
static bool towable_pose_continuous(vec2 presented, vec2 received) {
    return v2_dist_sq(presented, received) <= 128.0f * 128.0f;
}

static bool rock_near_pilot(vec2 received) {
    return g.local_player_slot >= 0 && g.local_player_slot < MAX_PLAYERS &&
        LOCAL_PLAYER.ship &&
        v2_dist_sq(LOCAL_PLAYER.ship->pos, received) <= 300.0f * 300.0f;
}

static bool rock_pose_continuous(vec2 presented, vec2 received, vec2 velocity) {
    /* A close, moving hazard must not glide through an outdated pose
     * while the server drains a backlog of simulation ticks. */
    if (rock_near_pilot(received) && v2_len_sq(velocity) > 30.0f * 30.0f)
        return v2_dist_sq(presented, received) <= 16.0f * 16.0f;
    return towable_pose_continuous(presented, received);
}

static bool rock_impulse(uint32_t tick, bool towed, vec2 prior_velocity,
                         vec2 received, vec2 velocity) {
    return tick && !towed && rock_near_pilot(received) &&
        v2_dist_sq(prior_velocity, velocity) >= ASTEROID_IMPULSE_SPEED_SQ;
}

static void pod_playback_update(int idx, uint32_t tick) {
    const cargo_pod_t *pod = &g.cargo_pod_interp.curr[idx];
    cargo_pod_t *prev = &g.cargo_pod_interp.prev[idx];
    remote_path_t *path = &pod_paths[idx];
    if (!prev->active || prev->kind != pod->kind ||
        prev->commodity != pod->commodity || prev->shipment_id != pod->shipment_id ||
        !towable_pose_continuous(prev->pos, pod->pos)) {
        prev->active = false;
        path->count = 0;
    }
    if (!tick || !remote_pod_tow(pod)) {
        path->count = 0;
        return;
    }
    remote_pose_t pose = {tick, pod->pos, pod->vel, pod->rotation};
    remote_path_push(path, &playback_clock, pose, CARGO_POD_RENDER_EXTRAPOLATE_MAX_SEC, false);
}

static cargo_pod_t cargo_pod_render_state_at(int slot, float elapsed) {
    const cargo_pod_t *prev = &g.cargo_pod_interp.prev[slot];
    const cargo_pod_t *curr = &g.cargo_pod_interp.curr[slot];
    cargo_pod_t out = *curr;
    if (!curr->active) return out;

    if (pod_paths[slot].count && remote_pod_tow(curr)) {
        remote_pose_t pose = remote_path_sample(
            &pod_paths[slot], &playback_clock, CARGO_POD_RENDER_EXTRAPOLATE_MAX_SEC);
        out.pos = pose.pos;
        out.vel = pose.vel;
        out.rotation = pose.angle;
        return out;
    }

    cargo_pod_predict_motion(&out, elapsed, cargo_pod_free_motion(curr));

    if (prev->active &&
        prev->kind == curr->kind &&
        prev->commodity == curr->commodity) {
        /* Keep the rendered derivative continuous as well as the position.
         * The old position-only blend exposed curr->vel immediately, so a
         * tow packet could reverse the pod's velocity for one frame while
         * its visible position was still moving the other way. */
        presentation_apply_critical_motion_correction(
            prev->pos, prev->vel, curr->pos, curr->vel,
            elapsed, CARGO_POD_RENDER_CORRECTION_SEC,
            &out.pos, &out.vel);
        float blend = clampf(elapsed / CARGO_POD_RENDER_CORRECTION_SEC, 0.0f, 1.0f);
        out.rotation = lerp_angle(prev->rotation, curr->rotation, blend);
    }
    return out;
}

bool net_remote_cargo_pod_presentation(
    int index, vec2 *out_pos, vec2 *out_vel) {
    if (index < 0 || index >= MAX_CARGO_PODS ||
        !out_pos || !out_vel ||
        !g.cargo_pod_interp.curr[index].active) {
        return false;
    }
    cargo_pod_t presented = cargo_pod_render_state_at(
        index, g.cargo_pod_interp.elapsed[index]);
    if (!presented.active) return false;
    *out_pos = presented.pos;
    *out_vel = presented.vel;
    return true;
}

static void cargo_pod_interp_begin_update(int idx) {
    if (idx < 0 || idx >= MAX_CARGO_PODS) return;
    float elapsed = g.cargo_pod_interp.elapsed[idx];
    g.cargo_pod_interp.prev[idx] =
        cargo_pod_render_state_at(idx, elapsed);
    g.cargo_pod_interp.elapsed[idx] = 0.0f;
}

/* Cargo identity deltas already carry the authoritative tractor player.
 * Project those bindings into the local ship's compatibility list so tow
 * prediction, render offsets, capacity/UI, and release affordances all read
 * the same relationship. A held pod is necessarily within the player's
 * relevance window, so the sparse identity cache is sufficient authority. */
static void sync_local_towed_pods_from_cargo_authority(void) {
    int player_idx = g.local_player_slot;
    if (player_idx < 0 || player_idx >= MAX_PLAYERS) return;
    server_player_t *sp = &g.world.players[player_idx];
    if (!sp->connected || !sp->ship) return;

    int cap = (int)(sizeof(sp->ship->towed_pods) /
                    sizeof(sp->ship->towed_pods[0]));
    int count = 0;
    for (int i = 0; i < MAX_CARGO_PODS && count < cap; i++) {
        const cargo_pod_t *pod = &g.cargo_pod_interp.curr[i];
        if (!pod->active || cargo_pod_player_tractor(pod) != player_idx)
            continue;
        sp->ship->towed_pods[count++] = (int16_t)i;
    }
    for (int i = count; i < cap; i++) sp->ship->towed_pods[i] = -1;
    sp->ship->towed_pod_count = (uint8_t)count;
}

static bool net_local_player_towing_asteroid(int idx) {
    if (!g.net_authority_enabled || !net_local_prediction_enabled())
        return false;
    if (idx < 0 || idx >= MAX_ASTEROIDS) return false;
    if (g.local_player_slot < 0 || g.local_player_slot >= MAX_PLAYERS)
        return false;

    const server_player_t *sp = &g.world.players[g.local_player_slot];
    if (!sp->connected || sp->docked) return false;

    int tow_count = sp->ship->towed_count;
    int tow_cap = (int)(sizeof(sp->ship->towed_fragments) /
                        sizeof(sp->ship->towed_fragments[0]));
    if (tow_count > tow_cap) tow_count = tow_cap;
    for (int t = 0; t < tow_count; t++) {
        if (sp->ship->towed_fragments[t] == idx) return true;
    }
    return false;
}

static void net_adopt_local_asteroid_prediction_base(int idx, float elapsed,
                                                     const asteroid_t *base) {
    if (idx < 0 || idx >= MAX_ASTEROIDS) return;
    const asteroid_t *predicted = &g.world.asteroids[idx];
    if (!predicted->active) return;
    if (base && !base->active) return;

    asteroid_t visual = base ? *base : *predicted;
    visual.active = predicted->active;
    visual.pos = predicted->pos;
    visual.vel = predicted->vel;
    visual.rotation = predicted->rotation;
    visual.spin = predicted->spin;
    visual.age = predicted->age;

    asteroid_t backdated = visual;
    backdated.pos = v2_sub(visual.pos, v2_scale(visual.vel, elapsed));
    backdated.rotation =
        wrap_angle(visual.rotation - visual.spin * elapsed);
    backdated.age = fmaxf(0.0f, visual.age - elapsed);

    /* The backdated baseline reconstructs the already-predicted visual pose
     * at this slot's clock. It is not a server correction, so give it a zero
     * reconciliation offset. */
    g.asteroid_interp.prev[idx] = backdated;
    g.asteroid_interp.prev[idx].active = false;
    g.asteroid_interp.curr[idx] = backdated;
}

static void net_adopt_local_asteroid_prediction(int idx, float elapsed) {
    net_adopt_local_asteroid_prediction_base(idx, elapsed, NULL);
}

static void net_preserve_local_towed_asteroid_prediction(int idx) {
    if (!net_local_player_towing_asteroid(idx)) return;
    net_adopt_local_asteroid_prediction_base(
        idx, 0.0f, &g.asteroid_interp.curr[idx]);
}

static void net_adopt_local_cargo_pod_prediction(int idx, float elapsed) {
    if (idx < 0 || idx >= MAX_CARGO_PODS) return;
    const cargo_pod_t *predicted = &g.world.cargo_pods[idx];
    if (!predicted->active) return;

    /* The interpolation record owns authoritative identity and tow metadata.
     * Prediction owns only pose. Copying the whole rendered pod here allowed
     * a stale client projection to erase a tractor binding that had just
     * arrived in an identity delta. */
    cargo_pod_t backdated = g.cargo_pod_interp.curr[idx];
    backdated.active = predicted->active;
    backdated.pos = predicted->pos;
    backdated.vel = predicted->vel;
    backdated.rotation = predicted->rotation;
    backdated.pos = v2_sub(predicted->pos,
                           v2_scale(predicted->vel, elapsed));

    g.cargo_pod_interp.prev[idx] = backdated;
    g.cargo_pod_interp.prev[idx].active = false;
    g.cargo_pod_interp.curr[idx] = backdated;
    /* Leave the slot clock at its pre-step value. sim_step advances every
     * interpolation clock once after prediction; storing the future elapsed
     * value here made held pods advance by dt twice and snap back on each
     * authoritative correction. This mirrors the asteroid adoption path. */
}

static void net_adopt_local_scaffold_prediction(int idx, float elapsed) {
    if (idx < 0 || idx >= MAX_SCAFFOLDS) return;
    const scaffold_t *predicted = &g.world.scaffolds[idx];
    if (!predicted->active) return;

    scaffold_t backdated = *predicted;
    backdated.pos = v2_sub(predicted->pos,
                           v2_scale(predicted->vel, elapsed));

    g.scaffold_interp.prev[idx].active = false;
    g.scaffold_interp.curr[idx] = backdated;
}

void net_adopt_local_tow_prediction(float dt) {
    if (!g.net_authority_enabled || !net_local_prediction_enabled()) return;
    if (g.local_player_slot < 0 || g.local_player_slot >= MAX_PLAYERS) return;

    const server_player_t *sp = &g.world.players[g.local_player_slot];
    if (!sp->connected || sp->docked) return;

    int tow_count = sp->ship->towed_count;
    int tow_cap = (int)(sizeof(sp->ship->towed_fragments) /
                        sizeof(sp->ship->towed_fragments[0]));
    if (tow_count > tow_cap) tow_count = tow_cap;
    for (int t = 0; t < tow_count; t++) {
        int idx = sp->ship->towed_fragments[t];
        if (idx < 0 || idx >= MAX_ASTEROIDS) continue;
        float elapsed = g.asteroid_interp.elapsed[idx];
        if (isfinite(dt) && dt > 0.0f) elapsed += dt;
        elapsed = clampf(elapsed, 0.0f, ASTEROID_RENDER_PREDICT_MAX_SEC);
        net_adopt_local_asteroid_prediction(idx, elapsed);
    }

    int pod_count = sp->ship->towed_pod_count;
    int pod_cap = (int)(sizeof(sp->ship->towed_pods) /
                        sizeof(sp->ship->towed_pods[0]));
    if (pod_count > pod_cap) pod_count = pod_cap;
    for (int t = 0; t < pod_count; t++) {
        int idx = sp->ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS) continue;
        float elapsed = g.cargo_pod_interp.elapsed[idx];
        if (isfinite(dt) && dt > 0.0f) elapsed += dt;
        elapsed = clampf(elapsed, 0.0f,
                         CARGO_POD_RENDER_EXTRAPOLATE_MAX_SEC);
        net_adopt_local_cargo_pod_prediction(idx, elapsed);
    }

    int scaffold_idx = sp->ship->towed_scaffold;
    if (scaffold_idx >= 0 && scaffold_idx < MAX_SCAFFOLDS) {
        float elapsed = g.scaffold_interp.elapsed[scaffold_idx];
        if (isfinite(dt) && dt > 0.0f) elapsed += dt;
        elapsed = clampf(elapsed, 0.0f,
                         SCAFFOLD_RENDER_EXTRAPOLATE_MAX_SEC);
        net_adopt_local_scaffold_prediction(scaffold_idx, elapsed);
    }
}

void net_advance_asteroid_interpolation(float dt) {
    /* Sparse rock updates are normal. Silence from the entire server is not. */
    if (server_motion_stalled(net_is_loopback())) return;
    if (!isfinite(dt) || dt <= 0.0f) return;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        asteroid_t *curr = &g.asteroid_interp.curr[i];
        asteroid_t *prev = &g.asteroid_interp.prev[i];
        if (!curr->active) {
            if (prev->active) prev->active = false;
            if (g.asteroid_interp.elapsed[i] != 0.0f)
                g.asteroid_interp.elapsed[i] = 0.0f;
            g.asteroid_interp.snapshot_elapsed[i] = 0.0f;
            g.asteroid_interp.snapshot_valid[i] = false;
            g.asteroid_interp.acceleration_valid[i] = false;
            continue;
        }
        if (tow_path_id[i])
            remote_path_advance(&tow_paths[tow_path_id[i] - 1].path, dt);
        g.asteroid_interp.snapshot_elapsed[i] = fminf(
            g.asteroid_interp.snapshot_elapsed[i] + dt,
            ASTEROID_RENDER_PREDICT_MAX_SEC);
        float elapsed = g.asteroid_interp.elapsed[i];
        if (elapsed < ASTEROID_RENDER_PREDICT_MAX_SEC) {
            elapsed = fminf(elapsed + dt,
                            ASTEROID_RENDER_PREDICT_MAX_SEC);
            g.asteroid_interp.elapsed[i] = elapsed;
        }
        /* At four correction windows the critically damped residual is below
         * two parts per million. Retire it so settled rocks skip expf(). */
        if (prev->active &&
            elapsed >= ASTEROID_RENDER_CORRECTION_CUTOFF_SEC)
            prev->active = false;
    }
}

void net_advance_npc_interpolation(float dt) {
    if (!isfinite(dt) || dt <= 0.0f) return;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        client_npc_render_state_t *curr = &g.npc_interp.curr[i];
        client_npc_render_state_t *prev = &g.npc_interp.prev[i];
        if (!curr->active) {
            g.npc_interp.elapsed[i] = 0.0f;
            prev->active = false;
            continue;
        }
        if (npc_paths[i].count) remote_path_advance(&npc_paths[i], dt);
        float elapsed = g.npc_interp.elapsed[i] + dt;
        g.npc_interp.elapsed[i] = clampf(
            elapsed, 0.0f, NPC_RENDER_EXTRAPOLATE_MAX_SEC);
        if (prev->active &&
            g.npc_interp.elapsed[i] >=
                NPC_RENDER_CORRECTION_CUTOFF_SEC) {
            prev->active = false;
        }
    }
}

void net_advance_scaffold_interpolation(float dt) {
    if (!isfinite(dt) || dt <= 0.0f) return;
    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        scaffold_t *curr = &g.scaffold_interp.curr[i];
        scaffold_t *prev = &g.scaffold_interp.prev[i];
        if (!curr->active) {
            g.scaffold_interp.elapsed[i] = 0.0f;
            prev->active = false;
            continue;
        }
        float elapsed = g.scaffold_interp.elapsed[i] + dt;
        g.scaffold_interp.elapsed[i] = clampf(
            elapsed, 0.0f, SCAFFOLD_RENDER_EXTRAPOLATE_MAX_SEC);
    }
}

void net_advance_cargo_pod_interpolation(float dt) {
    if (!isfinite(dt) || dt <= 0.0f) return;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        cargo_pod_t *curr = &g.cargo_pod_interp.curr[i];
        cargo_pod_t *prev = &g.cargo_pod_interp.prev[i];
        if (!curr->active) {
            g.cargo_pod_interp.elapsed[i] = 0.0f;
            prev->active = false;
            continue;
        }
        if (pod_paths[i].count) remote_path_advance(&pod_paths[i], dt);
        float elapsed = g.cargo_pod_interp.elapsed[i] + dt;
        g.cargo_pod_interp.elapsed[i] = clampf(
            elapsed, 0.0f, cargo_pod_free_motion(curr) ?
                CARGO_POD_FREE_PREDICT_MAX_SEC : CARGO_POD_RENDER_EXTRAPOLATE_MAX_SEC);
        if (prev->active &&
            g.cargo_pod_interp.elapsed[i] >=
                CARGO_POD_RENDER_CORRECTION_CUTOFF_SEC) {
            prev->active = false;
        }
    }
}

static uint32_t last_local_pose_tick;
static uint32_t dock_transition_tick;
static bool awaiting_berth_pose;
static struct {
    uint16_t id;
    float expires;
    bool awaiting_flight_pose;
    NetPlayerState berth;
} pending_launch;

bool net_launch_unconfirmed(void) {
    return pending_launch.id != 0;
}

static bool start_launch_motion(server_player_t *sp) {
    int station = sp->current_station;
    if (!sp->docked || !g.net_local_state_ready || !net_replay_enabled() ||
        station < 0 || station >= MAX_STATIONS) return false;
    const station_t *st = &g.world.stations[station];
    if (!station_exists(st) || !(v2_dist_sq(sp->ship->pos, st->pos) > 1.0f))
        return false;
    if (dock_transition_tick &&
        (!g.net_prediction_tick_valid ||
         replay_tick_after(dock_transition_tick, g.net_prediction_tick)))
        net_anchor_prediction_tick(dock_transition_tick, true);
    player_apply_launch_impulse(sp, st, g.local_player_slot, true);
    g.net_launch_heading = sp->ship->angle;
    g.net_launch_pose_pending = true;
    return true;
}

void net_predict_launch(uint16_t action_id) {
    server_player_t *sp = &LOCAL_PLAYER;
    if (!action_id || pending_launch.id || !sp->docked || sp->autopilot_mode ||
        !sp->ship || !(sp->ship->hull > 0.0f) || !g.net_prediction_tick_valid)
        return;
    net_advance_docked_clock();
    pending_launch.berth = (NetPlayerState){
        .flags = 4, .server_tick = g.net_prediction_tick,
        .x = sp->ship->pos.x, .y = sp->ship->pos.y,
        .vx = sp->ship->vel.x, .vy = sp->ship->vel.y,
        .angle = sp->ship->angle
    };
    if (!start_launch_motion(sp)) return;
    predicted_launch_tick = g.net_prediction_tick;
    pending_launch.id = action_id;
    pending_launch.awaiting_flight_pose = true;
    float rtt = fmaxf(g.net_last_ping_rtt, g.net_last_ack_rtt);
    pending_launch.expires = g.net_time + clampf(3.0f * rtt, 2.5f, 10.0f);
    sp->docked = false;
    sp->docking_approach = false;
    sync_local_undocked_dock_proximity(sp);
    net_frame_camera_on_undock(sp);
}

void net_finish_launch(uint16_t action_id, uint8_t action, bool accepted) {
    if (action == NET_ACTION_DOCK && accepted && pending_launch.awaiting_flight_pose) {
        pending_launch.id = 0;
        pending_launch.awaiting_flight_pose = false;
        g.net_launch_pose_pending = false;
        return;
    }
    if (action != NET_ACTION_LAUNCH || !action_id || action_id != pending_launch.id)
        return;
    pending_launch.id = 0;
    if (accepted) return;
    pending_launch.awaiting_flight_pose = false;
    g.action_predict_timer = 0.0f;
    accept_docked_local_player_state(&pending_launch.berth, &LOCAL_PLAYER);
}

void net_expire_launch(void) {
    if (pending_launch.id && g.net_time >= pending_launch.expires)
        net_finish_launch(pending_launch.id, NET_ACTION_LAUNCH, false);
}

void net_note_dock_transition(uint32_t server_tick) {
    if (server_tick && (!dock_transition_tick ||
                        replay_tick_after(server_tick, dock_transition_tick))) {
        dock_transition_tick = server_tick;
        awaiting_berth_pose = false;
    }
}

void net_reset_local_input_stream(void) {
    pending_launch.id = 0;
    pending_launch.awaiting_flight_pose = false;
    last_local_pose_tick = 0;
    local_pose_time = 0.0f;
    direct_tick = pace_tick = 0;
    authority_rate = 1.0f;
    dock_transition_tick = 0;
    awaiting_berth_pose = false;
    g.pending_net_action = NET_ACTION_NONE;
    g.pending_net_buy_grade = MINING_GRADE_COUNT;
    g.pending_net_place_station = -1;
    g.pending_net_place_ring = -1;
    g.pending_net_place_slot = -1;
    g.action_predict_timer = 0.0f;

    g.net_input_timer = 0.0f;
    g.net_input_ack_timer = 0.0f;
    g.net_input_have_last = false;
    g.net_last_sent_flags = 0;
    g.net_last_sent_mining_target = 0xFFFFu;
    g.net_pending_beam_seq = 0;
    g.net_input_seq = 0;
    g.net_last_server_ack = 0;
    g.net_last_server_tick = 0;
    g.net_last_server_tick_time = 0.0f;
    g.net_input_tick_protocol = false;
    g.net_local_state_ready = false;
    g.net_last_ack_rtt = 0.0f;
    net_latency_stats_reset(&g.net_ack_latency);
    net_latency_gap_stats_reset(&g.net_ack_gap);
    g.net_missed_input_acks = 0;
    g.net_ack_recovery_packets = 0;
    g.net_ack_miss_windows_reported = 0;
    g.net_ack_recovery_tier = NET_LATENCY_ACK_RECOVERY_STEADY;
    g.net_max_ack_rtt_5s = 0.0f;
    g.net_ack_window_elapsed = 0.0f;
    g.net_input_packets_sent = 0;
    g.net_action_packets_sent = 0;
    g.net_action_resend_packets = 0;
    g.net_action_dropped = 0;
    g.net_next_action_id = 1;
    g.net_action_queue_start = 0;
    g.net_action_queue_count = 0;
    memset(g.net_action_queue, 0, sizeof(g.net_action_queue));
    memset(g.net_input_timing, 0, sizeof(g.net_input_timing));
    memset(&g.net_motion, 0, sizeof(g.net_motion));
    net_reconcile_diagnostics_reset(&g.net_reconcile);
    g.net_motion.input_lead_margin_ticks =
        NET_INPUT_LEAD_DEFAULT_MARGIN_TICKS;
    g.local_player_render_offset = v2(0.0f, 0.0f);
    net_replay_reset();
}

void reset_remote_dynamic_sync(void) {
    playback_clock = (remote_clock_t){0};
    memset(pilot_paths, 0, sizeof(pilot_paths));
    memset(tow_paths, 0, sizeof(tow_paths));
    memset(tow_path_id, 0, sizeof(tow_path_id));
    memset(npc_paths, 0, sizeof(npc_paths));
    memset(pod_paths, 0, sizeof(pod_paths));
    memset(&g.player_interp, 0, sizeof(g.player_interp));
    g.player_interp.interval = 0.1f;
    net_reset_local_input_stream();
    net_clear_tow_projections();
    g.tow_snapshot_received = false;
    g.tow_snapshot_revision = 0;
    g.tow_snapshot_server_tick = 0;
    memset(g.world.tow_links, 0, sizeof(g.world.tow_links));
    g.world.tow_revision = 0;
    g.world.tow_revision_tick = 0;
    ship_t *live_ship = NULL;
    if (g.local_player_slot >= 0 &&
        g.local_player_slot < MAX_PLAYERS) {
        live_ship = g.world.players[g.local_player_slot].ship;
    }
    remote_receipt_cache_reset_session(
        &remote_pending_receipts, live_ship);
    g.net_last_ping_raw_rtt = 0.0f;
    g.net_last_ping_rtt = 0.0f;
    g.net_last_ping_server_turnaround_ms = 0.0f;
    g.net_last_dedicated_ping_sample_time = 0.0f;
    g.net_last_ack_transport_sample_time = 0.0f;
    g.net_max_ping_rtt_5s = 0.0f;
    g.net_ping_samples = 0;
    net_latency_stats_reset(&g.net_ping_latency);
    g.net_missed_pongs = 0;
    g.net_ping_miss_windows_reported = 0;
    memset(g.scanned_players, 0, sizeof(g.scanned_players));

    memset(g.world.asteroids, 0, sizeof(g.world.asteroids));
    memset(&g.asteroid_interp, 0, sizeof(g.asteroid_interp));

    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        world_npc_ship_slot_release(&g.world, i);
        memset(&g.world.npc_ships[i], 0, sizeof(g.world.npc_ships[i]));
    }
    memset(&g.npc_interp, 0, sizeof(g.npc_interp));

    memset(g.world.scaffolds, 0, sizeof(g.world.scaffolds));
    memset(&g.scaffold_interp, 0, sizeof(g.scaffold_interp));

    memset(g.world.cargo_pods, 0, sizeof(g.world.cargo_pods));
    memset(&g.cargo_pod_interp, 0, sizeof(g.cargo_pod_interp));

    memset(&g.world.interactions, 0, sizeof(g.world.interactions));

    LOCAL_PLAYER.hover_asteroid = -1;
}

bool net_remote_player_scanned(int player_id) {
    if (player_id < 0 || player_id >= NET_MAX_PLAYERS) return false;
    return g.scanned_players[player_id];
}

void net_update_remote_player_scans(const NetPlayerState *players) {
    if (!g.net_authority_enabled || !players) return;
    if (g.local_player_slot < 0 || g.local_player_slot >= MAX_PLAYERS) return;

    const server_player_t *local = &LOCAL_PLAYER;
    int local_id = (int)net_local_id();
    float tractor_range = ship_tractor_range(local->ship);
    float tractor_range_sq = tractor_range * tractor_range;

    for (int i = 0; i < NET_MAX_PLAYERS; i++) {
        if (i == local_id || i == g.local_player_slot) continue;
        if (!players[i].active) {
            g.scanned_players[i] = false;
            continue;
        }

        bool active_scan =
            local->scan_active &&
            local->scan_target_type == INSPECT_TARGET_PLAYER &&
            local->scan_target_index == i;
        if (active_scan) {
            g.scanned_players[i] = true;
            continue;
        }

        vec2 remote_pos = v2(players[i].x, players[i].y);
        if (v2_dist_sq(local->ship->pos, remote_pos) <= tractor_range_sq)
            g.scanned_players[i] = true;
    }
}

void apply_remote_asteroids(const NetAsteroidState* asteroids, int count, uint32_t tick) {
    bool asteroid_towed[MAX_ASTEROIDS];
    net_collect_towed_asteroids(asteroid_towed);
    bool tow_relevance_changed = false;

    bool received[MAX_ASTEROIDS];
    memset(received, 0, sizeof(received));
    const NetProtocolInfo *info = net_protocol_info();
    bool replacement_snapshot = !info ||
        (info->capabilities & SIGNAL_PROTOCOL_CAP_ASTEROID_REMOVE) == 0;

    for (int i = 0; i < count; i++) {
        uint16_t idx = asteroids[i].index;
        if (idx >= MAX_ASTEROIDS) continue;
        received[idx] = true;

        float elapsed = g.asteroid_interp.elapsed[idx];
        asteroid_t visual = asteroid_render_state_at(
            (int)idx, elapsed, asteroid_towed[idx]);
        g.asteroid_interp.prev[idx] = visual;
        g.asteroid_interp.elapsed[idx] = 0.0f;

        asteroid_t* a = &g.asteroid_interp.curr[idx];
        bool was_active = a->active;
        bool motion_changed = was_active &&
            (asteroids[i].flags & 1u) != 0u &&
            net_reconcile_motion_changed(
                a->pos.x, a->pos.y, a->vel.x, a->vel.y, 0.0f,
                asteroids[i].x, asteroids[i].y,
                asteroids[i].vx, asteroids[i].vy, 0.0f);
        bool was_child = a->fracture_child;
        asteroid_tier_t was_tier = a->tier;
        commodity_t was_commodity = a->commodity;
        float carried_age = visual.age;
        a->active = (asteroids[i].flags & 1) != 0;
        a->fracture_child = (asteroids[i].flags & (1 << 1)) != 0;
        a->tier = (asteroid_tier_t)((asteroids[i].flags >> 2) & 0x7);
        a->commodity = (commodity_t)((asteroids[i].flags >> 5) & 0x7);
        a->pos.x = asteroids[i].x;
        a->pos.y = asteroids[i].y;
        a->vel.x = asteroids[i].vx;
        a->vel.y = asteroids[i].vy;
        a->hp    = asteroids[i].hp;
        a->ore   = asteroids[i].ore;
        a->radius = asteroids[i].radius;
        a->smelt_progress = asteroids[i].smelt_progress;
        a->grade = asteroids[i].grade;
        a->crystal_stage = asteroids[i].crystal_stage;
        a->phase = asteroids[i].phase;
        bool same_identity = was_active && a->active &&
            was_child == a->fracture_child &&
            was_tier == a->tier &&
            was_commodity == a->commodity &&
            rock_pose_continuous(visual.pos, a->pos, a->vel);
        if (rock_impulse(tick, asteroid_towed[idx], visual.vel, a->pos, a->vel))
            g.asteroid_interp.prev[idx].active = false;
        if (a->active) {
            gameplay_observability_record_entity_correction(
                GAMEPLAY_ENTITY_ASTEROID,
                v2_len(v2_sub(visual.pos, a->pos)),
                v2_len(v2_sub(visual.vel, a->vel)),
                g.asteroid_interp.snapshot_elapsed[idx]);
            asteroid_note_authoritative_motion(
                (int)idx, a->vel, asteroid_towed[idx], same_identity);
        } else {
            g.asteroid_interp.snapshot_valid[idx] = false;
            g.asteroid_interp.acceleration_valid[idx] = false;
            g.asteroid_interp.snapshot_elapsed[idx] = 0.0f;
        }
        if (!a->active) {
            if (was_active) tow_relevance_changed = true;
            a->age = 0.0f;
            a->max_hp = 0.0f;
            a->max_ore = 0.0f;
            g.asteroid_interp.prev[idx].active = false;
        } else if (same_identity) {
            a->age = carried_age;
        } else {
            if (!was_active) tow_relevance_changed = true;
            a->age = 0.0f;
            a->max_hp = 0.0f;
            a->max_ore = 0.0f;
            g.asteroid_interp.prev[idx].active = false;
        }
        if (a->max_hp < a->hp) a->max_hp = a->hp;
        if (a->max_ore < a->ore) a->max_ore = a->ore;
        if (motion_changed)
            g.net_reconcile.asteroid_motion_samples++;
        update_tow_path(idx, tick, same_identity);
        net_preserve_local_towed_asteroid_prediction((int)idx);
    }

    if (replacement_snapshot) {
        for (int i = 0; i < MAX_ASTEROIDS; i++) {
            if (!received[i] && g.asteroid_interp.curr[i].active) {
                /* Legacy snapshots are replacement lists, so a missing
                 * asteroid means inactive. Modern streams use explicit
                 * WORLD_ASTEROID_REMOVE records; sparse identity upserts must
                 * not collapse motion targets for unrelated rocks. */
                asteroid_t visual = asteroid_render_state_at(
                    i, g.asteroid_interp.elapsed[i], asteroid_towed[i]);
                g.asteroid_interp.prev[i] = visual;
                g.asteroid_interp.curr[i] = visual;
                g.asteroid_interp.curr[i].active = false;
                g.asteroid_interp.prev[i].active = false;
                g.asteroid_interp.elapsed[i] = 0.0f;
                g.asteroid_interp.snapshot_elapsed[i] = 0.0f;
                g.asteroid_interp.snapshot_valid[i] = false;
                g.asteroid_interp.acceleration_valid[i] = false;
                tow_relevance_changed = true;
            }
        }
    }
    if (g.tow_snapshot_received && tow_relevance_changed)
        net_reproject_tow_snapshot();

    /* World asteroids are updated by interpolate_world_for_render() at
     * render time, ensuring game logic and rendering see the same positions. */
}

void apply_remote_asteroid_motion(const NetAsteroidMotionState* asteroids,
                                  int count, uint32_t tick) {
    if (!asteroids || count <= 0) return;
    bool asteroid_towed[MAX_ASTEROIDS];
    net_collect_towed_asteroids(asteroid_towed);

    for (int i = 0; i < count; i++) {
        uint16_t idx = asteroids[i].index;
        if (idx >= MAX_ASTEROIDS) continue;

        asteroid_t* a = &g.asteroid_interp.curr[idx];
        if (!a->active) continue;
        float elapsed = g.asteroid_interp.elapsed[idx];
        asteroid_t visual = asteroid_render_state_at(
            (int)idx, elapsed, asteroid_towed[idx]);
        g.asteroid_interp.prev[idx] = visual;
        g.asteroid_interp.elapsed[idx] = 0.0f;

        vec2 received = v2(asteroids[i].x, asteroids[i].y);
        bool keep_velocity =
            !isfinite(asteroids[i].vx) || !isfinite(asteroids[i].vy);
        vec2 velocity = v2(asteroids[i].vx, asteroids[i].vy);
        if (keep_velocity) {
            /* Position deltas omit velocity. Never feed a visual correction
             * back into the next physics or acceleration baseline. */
            vec2 ignored;
            asteroid_presentation_predict_motion(
                a, elapsed, asteroid_towed[idx], &ignored, &velocity);
        }
        bool continuous = rock_pose_continuous(visual.pos, received, velocity);
        if (!continuous || (!keep_velocity &&
            rock_impulse(tick, asteroid_towed[idx], visual.vel, received, velocity)))
            g.asteroid_interp.prev[idx].active = false;
        float next_vx = velocity.x;
        float next_vy = velocity.y;
        if (net_reconcile_motion_changed(
                a->pos.x, a->pos.y, a->vel.x, a->vel.y, 0.0f,
                asteroids[i].x, asteroids[i].y,
                next_vx, next_vy, 0.0f)) {
            g.net_reconcile.asteroid_motion_samples++;
        }
        gameplay_observability_record_entity_correction(
            GAMEPLAY_ENTITY_ASTEROID,
            v2_len(v2_sub(visual.pos, received)),
            v2_len(v2_sub(visual.vel, v2(next_vx, next_vy))),
            g.asteroid_interp.snapshot_elapsed[idx]);
        if (keep_velocity && continuous)
            g.asteroid_interp.acceleration_valid[idx] = false;
        else
            asteroid_note_authoritative_motion(
                (int)idx, velocity, asteroid_towed[idx], continuous);
        a->pos = received;
        a->vel.x = next_vx;
        a->vel.y = next_vy;
        a->age = visual.age;
        update_tow_path(idx, tick, continuous);
        net_preserve_local_towed_asteroid_prediction((int)idx);
    }
}

void apply_remote_asteroid_state_q(const NetAsteroidStateQ* asteroids,
                                   int count) {
    if (!asteroids || count <= 0) return;
    for (int i = 0; i < count; i++) {
        uint16_t idx = asteroids[i].index;
        if (idx >= MAX_ASTEROIDS) continue;
        asteroid_t *a = &g.asteroid_interp.curr[idx];
        if (!a->active) continue;
        a->hp = asteroids[i].hp;
        a->ore = asteroids[i].ore;
        a->radius = asteroids[i].radius;
        a->smelt_progress = asteroids[i].smelt_progress;
        a->grade = asteroids[i].grade;
        a->crystal_stage = asteroids[i].crystal_stage;
        a->phase = asteroids[i].phase;
        if (a->max_hp < a->hp) a->max_hp = a->hp;
        if (a->max_ore < a->ore) a->max_ore = a->ore;

        asteroid_t *prev = &g.asteroid_interp.prev[idx];
        if (prev->active) {
            prev->hp = a->hp;
            prev->ore = a->ore;
            prev->radius = a->radius;
            prev->smelt_progress = a->smelt_progress;
            prev->grade = a->grade;
            prev->crystal_stage = a->crystal_stage;
            prev->phase = a->phase;
            if (prev->max_hp < prev->hp) prev->max_hp = prev->hp;
            if (prev->max_ore < prev->ore) prev->max_ore = prev->ore;
        }
    }
}

static int16_t remote_npc_asteroid_index(int value) {
    return (value >= 0 && value < MAX_ASTEROIDS) ? (int16_t)value : -1;
}

void apply_remote_npcs(const NetNpcState* npcs, int count) {
    bool received[MAX_NPC_SHIPS];
    memset(received, 0, sizeof(received));

    for (int i = 0; i < count; i++) {
        uint8_t idx = npcs[i].index;
        if (idx >= MAX_NPC_SHIPS) continue;
        received[idx] = true;

        npc_interp_begin_update(idx);
        client_npc_render_state_t* n = &g.npc_interp.curr[idx];
        bool motion_changed = n->active &&
            (npcs[i].flags & 1u) != 0u &&
            net_reconcile_motion_changed(
                n->pos.x, n->pos.y, n->vel.x, n->vel.y, n->angle,
                npcs[i].x, npcs[i].y, npcs[i].vx, npcs[i].vy,
                npcs[i].angle);
        n->active = (npcs[i].flags & 1) != 0;
        n->role = (npc_role_t)((npcs[i].flags >> 1) & 0x3);
        n->state = (npc_state_t)((npcs[i].flags >> 3) & 0x7);
        n->thrusting = (npcs[i].flags & (1 << 6)) != 0;
        n->hull_class = npc_default_hull_class_for_role(n->role);
        n->pos.x = npcs[i].x;
        n->pos.y = npcs[i].y;
        n->vel.x = npcs[i].vx;
        n->vel.y = npcs[i].vy;
        n->angle = npcs[i].angle;
        n->target_asteroid =
            remote_npc_asteroid_index(npcs[i].target_asteroid);
        if (!g.tow_snapshot_received) {
            n->towed_fragment =
                remote_npc_asteroid_index(npcs[i].towed_fragment);
            n->towed_scaffold = -1;
        }
        n->tint_r = (float)npcs[i].tint_r / 255.0f;
        n->tint_g = (float)npcs[i].tint_g / 255.0f;
        n->tint_b = (float)npcs[i].tint_b / 255.0f;
        n->home_station = (npcs[i].home_station == 0xFFu)
            ? -1 : (int)npcs[i].home_station;
        n->worker_id = npcs[i].worker_id;
        npc_playback_update(idx, npcs[i].server_tick);
        if (motion_changed)
            g.net_reconcile.npc_motion_samples++;
    }

    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        if (!received[i] && g.npc_interp.curr[i].active) {
            npc_interp_begin_update(i);
            g.npc_interp.curr[i].active = false;
            npc_paths[i].count = 0;
        }
    }

    /* World NPCs updated by interpolate_world_for_render(). */
}

uint64_t client_npc_worker_id(int slot) {
    if (slot < 0 || slot >= MAX_NPC_SHIPS) return 0;
    return g.npc_interp.curr[slot].worker_id;
}

void apply_remote_npc_motion(const NetNpcMotionState* npcs, int count) {
    for (int i = 0; i < count; i++) {
        uint8_t idx = npcs[i].index;
        if (idx >= MAX_NPC_SHIPS) continue;

        client_npc_render_state_t* n = &g.npc_interp.curr[idx];
        if (!n->active) continue;
        npc_interp_begin_update(idx);
        if (net_reconcile_motion_changed(
                n->pos.x, n->pos.y, n->vel.x, n->vel.y, n->angle,
                npcs[i].x, npcs[i].y, npcs[i].vx, npcs[i].vy,
                npcs[i].angle)) {
            g.net_reconcile.npc_motion_samples++;
        }
        n->thrusting = (npcs[i].flags & (1 << 6)) != 0;
        n->pos.x = npcs[i].x;
        n->pos.y = npcs[i].y;
        n->vel.x = npcs[i].vx;
        n->vel.y = npcs[i].vy;
        n->angle = npcs[i].angle;
        npc_playback_update(idx, npcs[i].server_tick);
    }

    /* Visibility and identity stay owned by full WORLD_NPCS records. */
}

void apply_remote_npc_pos(const NetNpcPosState* npcs, int count) {
    if (!npcs || count <= 0) return;

    for (int i = 0; i < count; i++) {
        uint8_t idx = npcs[i].index;
        if (idx >= MAX_NPC_SHIPS) continue;

        client_npc_render_state_t* n = &g.npc_interp.curr[idx];
        if (!n->active) continue;
        npc_interp_begin_update(idx);
        if (net_reconcile_motion_changed(
                n->pos.x, n->pos.y, n->vel.x, n->vel.y, n->angle,
                npcs[i].x, npcs[i].y, n->vel.x, n->vel.y, n->angle)) {
            g.net_reconcile.npc_motion_samples++;
        }
        n->pos.x = npcs[i].x;
        n->pos.y = npcs[i].y;
        npc_playback_update(idx, npcs[i].server_tick);
    }
}

void apply_remote_npc_pose(const NetNpcPoseState* npcs, int count) {
    if (!npcs || count <= 0) return;

    for (int i = 0; i < count; i++) {
        uint8_t idx = npcs[i].index;
        if (idx >= MAX_NPC_SHIPS) continue;

        client_npc_render_state_t* n = &g.npc_interp.curr[idx];
        if (!n->active) continue;
        npc_interp_begin_update(idx);
        if (net_reconcile_motion_changed(
                n->pos.x, n->pos.y, n->vel.x, n->vel.y, n->angle,
                npcs[i].x, npcs[i].y, n->vel.x, n->vel.y,
                npcs[i].angle)) {
            g.net_reconcile.npc_motion_samples++;
        }
        n->pos.x = npcs[i].x;
        n->pos.y = npcs[i].y;
        n->angle = npcs[i].angle;
        npc_playback_update(idx, npcs[i].server_tick);
    }
}

void apply_remote_npc_linear(const NetNpcLinearState* npcs, int count) {
    if (!npcs || count <= 0) return;

    for (int i = 0; i < count; i++) {
        uint8_t idx = npcs[i].index;
        if (idx >= MAX_NPC_SHIPS) continue;

        client_npc_render_state_t* n = &g.npc_interp.curr[idx];
        if (!n->active) continue;
        npc_interp_begin_update(idx);
        if (net_reconcile_motion_changed(
                n->pos.x, n->pos.y, n->vel.x, n->vel.y, n->angle,
                npcs[i].x, npcs[i].y, npcs[i].vx, npcs[i].vy,
                n->angle)) {
            g.net_reconcile.npc_motion_samples++;
        }
        n->pos.x = npcs[i].x;
        n->pos.y = npcs[i].y;
        n->vel.x = npcs[i].vx;
        n->vel.y = npcs[i].vy;
        npc_playback_update(idx, npcs[i].server_tick);
    }
}

void apply_remote_npc_status(const NetNpcStatusState* npcs, int count) {
    for (int i = 0; i < count; i++) {
        uint8_t idx = npcs[i].index;
        if (idx >= MAX_NPC_SHIPS) continue;

        client_npc_render_state_t* n = &g.npc_interp.curr[idx];
        if (!n->active) continue;
        n->role = (npc_role_t)((npcs[i].flags >> 1) & 0x3);
        n->state = (npc_state_t)((npcs[i].flags >> 3) & 0x7);
        n->hull_class = npc_default_hull_class_for_role(n->role);
        n->target_asteroid =
            remote_npc_asteroid_index(npcs[i].target_asteroid);
        if (!g.tow_snapshot_received) {
            n->towed_fragment =
                remote_npc_asteroid_index(npcs[i].towed_fragment);
            n->towed_scaffold = -1;
        }
    }
}

void apply_remote_stations(uint8_t index, const float* inventory, float credit_pool) {
    if (index >= MAX_STATIONS) return;
    station_t* st = &g.world.stations[index];
    /* Diff against last seen inventory + credit_pool to fire a chain-
     * event heartbeat pulse on the world. Inventory tracks production
     * and consumption; credit_pool tracks commerce (ledger movement
     * from sales, supplier credits, contract payouts). Together they
     * cover the chain events visible to a player at-a-glance.
     * Thresholds are loose so float drift in the smelter (~0.016/tick)
     * doesn't fire every frame: 0.5 units of any commodity, or 5
     * credits of pool delta. Mirror the offline existence gate
     * so an uninhabited slot with stale prev_seen=true doesn't fire. */
    if (g.station_prev_seen[index] && station_exists(st)) {
        bool fired = false;
        for (int i = 0; i < COMMODITY_COUNT; i++) {
            if (fabsf(inventory[i] -
                      g.station_stock_summary[index][i]) >= 0.5f) {
                fired = true;
                break;
            }
        }
        if (!fired
            && fabsf(credit_pool - g.station_prev_credit_pool[index]) >= 5.0f) {
            fired = true;
        }
        if (fired) g.station_heartbeat[index] = 1.0f;
    }
    for (int i = 0; i < COMMODITY_COUNT; i++) {
        g.station_stock_summary[index][i] = inventory[i];
    }
    /* Raw ore is genuinely stored in station_t on both sides. Finished
     * stock remains exclusively in the client read model above. */
    for (int i = 0; i < COMMODITY_RAW_ORE_COUNT; i++)
        st->_inventory_cache[i] = inventory[i];
    for (int i = COMMODITY_RAW_ORE_COUNT; i < COMMODITY_COUNT; i++)
        st->_inventory_cache[i] = 0.0f;
    g.station_stock_summary_valid[index] = true;
    g.station_prev_credit_pool[index] = credit_pool;
    g.station_prev_seen[index] = station_exists(st);
}

static bool remote_manifest_detail_valid(const cargo_unit_t *unit) {
    static const uint8_t zero_pub[32] = {0};
    cargo_kind_t expected_kind;
    if (!unit) return false;
    if (unit->kind >= CARGO_KIND_COUNT) return false;
    if (unit->commodity >= COMMODITY_COUNT) return false;
    if (unit->grade >= MINING_GRADE_COUNT) return false;
    if (unit->prefix_class >= INGOT_PREFIX_COUNT) return false;
    if (unit->recipe_id >= RECIPE_COUNT || unit->quantity == 0) return false;
    if (!cargo_kind_for_commodity(
            (commodity_t)unit->commodity, &expected_kind) ||
        expected_kind != (cargo_kind_t)unit->kind) {
        return false;
    }
    if ((cargo_kind_t)unit->kind != CARGO_KIND_INGOT &&
        (ingot_prefix_t)unit->prefix_class != INGOT_PREFIX_ANONYMOUS) {
        return false;
    }
    return memcmp(unit->pub, zero_pub, sizeof(zero_pub)) != 0;
}

/* Server → client station manifest. The summary and exact provenance rows
 * replace one another atomically because they were decoded from one packet. */
void apply_remote_station_manifest(uint8_t station_id,
                                   const NetManifestSummaryEntry *summary,
                                   int summary_count,
                                   const cargo_unit_t *details,
                                   int detail_count) {
    if (station_id >= MAX_STATIONS) return;
    if (summary_count < 0) summary_count = 0;
    if (detail_count < 0) detail_count = 0;
    if (detail_count > MANIFEST_DETAIL_MAX)
        detail_count = MANIFEST_DETAIL_MAX;
    memset(&g.station_manifest_summary[station_id][0][0], 0,
           sizeof(g.station_manifest_summary[station_id]));
    for (int i = 0; i < summary_count; i++) {
        uint8_t c = summary[i].commodity;
        uint8_t gr = summary[i].grade;
        if (c >= COMMODITY_COUNT) continue;
        if (gr >= MINING_GRADE_COUNT) continue;
        g.station_manifest_summary[station_id][c][gr] = summary[i].count;
    }

    station_t *st = &g.world.stations[station_id];
    if (!st->manifest.units && !station_manifest_bootstrap(st)) return;
    manifest_clear(&st->manifest);
    ship_receipts_t *station_receipts = station_get_receipts(st);
    if (station_receipts) ship_receipts_clear(station_receipts);
    for (int i = 0; details && i < detail_count; i++) {
        if (!remote_manifest_detail_valid(&details[i])) continue;
        if (!station_manifest_push_with_chain(st, &details[i], NULL)) break;
    }
}

static void remote_store_receipt_chain(const cargo_receipt_chain_t *chain) {
    ship_t *ship = NULL;
    if (g.local_player_slot >= 0 &&
        g.local_player_slot < MAX_PLAYERS) {
        ship = g.world.players[g.local_player_slot].ship;
    }
    (void)remote_receipt_cache_store_unmatched(
        &remote_pending_receipts, ship, chain);
}

static bool receipt_bundle_is_one_chain(const cargo_receipt_t *receipts,
                                        int count) {
    if (!receipts || count <= 0 || count > CARGO_RECEIPT_CHAIN_MAX_LEN)
        return false;
    const uint8_t *cargo_pub = receipts[0].cargo_pub;
    for (int i = 1; i < count; i++) {
        if (memcmp(receipts[i].cargo_pub, cargo_pub, 32) != 0)
            return false;
    }
    return cargo_receipt_chain_verify(receipts, (size_t)count, cargo_pub)
        == CARGO_RECEIPT_OK;
}

void apply_remote_cargo_receipt_bundle(const cargo_receipt_t *receipts,
                                       int count) {
    if (!receipts || count <= 0) return;
    if (count > CARGO_RECEIPT_CHAIN_MAX_LEN)
        count = CARGO_RECEIPT_CHAIN_MAX_LEN;

    if (receipt_bundle_is_one_chain(receipts, count)) {
        cargo_receipt_chain_t chain = {0};
        memcpy(chain.links, receipts, (size_t)count * sizeof(receipts[0]));
        chain.len = (uint8_t)count;
        remote_store_receipt_chain(&chain);
        return;
    }

    for (int i = 0; i < count; i++) {
        if (cargo_receipt_chain_verify(&receipts[i], 1, receipts[i].cargo_pub)
            != CARGO_RECEIPT_OK) {
            continue;
        }
        cargo_receipt_chain_t chain = {0};
        chain.links[0] = receipts[i];
        chain.len = 1;
        remote_store_receipt_chain(&chain);
    }
}

void apply_remote_inspect_snapshot(const NetInspectSnapshot *snapshot) {
    if (!snapshot) return;

    /* Linger: keep the snapshot on screen for ~3.5s after release.
     * The was_active flag marks the active→idle edge. Once we've
     * bumped the timer into the linger window, was_active is false
     * and this branch is a no-op until the next active scan — the
     * timer counts down naturally. Earlier `timer ≤ 0.60` trick
     * silently re-fired ~2.9s into the linger when the timer
     * crossed back below 0.60 on its way to zero, restarting the
     * countdown indefinitely. */
    if (snapshot->target_type == INSPECT_TARGET_NONE) {
        if (g.inspect_was_active) {
            g.inspect_snapshot_timer = 3.5f;
            g.inspect_was_active = false;
        }
    } else {
        if (g.inspect_snapshot.target_type != snapshot->target_type ||
            g.inspect_snapshot.target_index != snapshot->target_index ||
            g.inspect_snapshot.module_index != snapshot->module_index) {
            g.inspect_receipt_page = 0;
            g.inspect_receipt_browser = false;
        }
        g.inspect_snapshot = *snapshot;
        g.inspect_snapshot_timer = 0.60f;
        g.inspect_was_active = true;
    }

    if (g.local_player_slot < 0 || g.local_player_slot >= MAX_PLAYERS) return;
    server_player_t *sp = &g.world.players[g.local_player_slot];
    if (snapshot->target_type == INSPECT_TARGET_NONE) {
        sp->scan_active = false;
        sp->scan_target_type = 0;
        sp->scan_target_index = -1;
        sp->scan_module_index = -1;
        return;
    }

    sp->scan_active = true;
    sp->scan_target_type = (int)snapshot->target_type;
    sp->scan_target_index = (snapshot->target_index == 0xFFu)
        ? -1 : (int)snapshot->target_index;
    sp->scan_module_index = (snapshot->module_index == 0xFFu)
        ? -1 : (int)snapshot->module_index;
}

void apply_remote_highscores(const NetHighscoreEntry *entries, int count) {
    if (count < 0) count = 0;
    int cap = (int)(sizeof(g.highscores) / sizeof(g.highscores[0]));
    if (count > cap) count = cap;
    memset(g.highscores, 0, sizeof(g.highscores));
    for (int i = 0; i < count; i++) {
        memcpy(g.highscores[i].callsign, entries[i].callsign, 8);
        g.highscores[i].credits_earned = entries[i].credits_earned;
        g.highscores[i].world_id   = entries[i].world_id;
        g.highscores[i].world_seq  = entries[i].world_seq;
        g.highscores[i].build_id   = entries[i].build_id;
        g.highscores[i].epoch_tick = entries[i].epoch_tick;
        memcpy(g.highscores[i].killed_by, entries[i].killed_by, 8);
    }
    g.highscore_count = count;
}

/* Replace the local player's read-model manifest from one atomic packet.
 * Exact units are installed first; compact summary remainder becomes
 * deterministic presentation-only placeholders. */
void apply_remote_player_manifest(const NetManifestSummaryEntry *summary,
                                  int summary_count,
                                  const cargo_unit_t *details,
                                  int detail_count) {
    if (g.local_player_slot < 0 || g.local_player_slot >= MAX_PLAYERS) return;
    ship_t *ship = g.world.players[g.local_player_slot].ship;
    /* Always apply -- WORLD_STATE overwrites cargo[] every tick, so
     * gating manifest on action_predict_timer leaves cargo and
     * manifest in inconsistent states (cargo refreshed, manifest
     * frozen at pre-action). The trade UI then shows phantom rows
     * (manifest > cargo). The brief predict/snapshot flicker is the
     * lesser evil compared to ghost SELL rows the player can't act on. */
    if (!ship) return;
    cargo_store_t staged = {0};
    uint16_t initial_capacity =
        ship->manifest.cap > SHIP_MANIFEST_DEFAULT_CAP
            ? ship->manifest.cap
            : SHIP_MANIFEST_DEFAULT_CAP;
    if (!cargo_store_bootstrap(
            &staged, initial_capacity)) {
        cargo_store_cleanup(&staged);
        return;
    }
    uint16_t detailed[COMMODITY_COUNT][MINING_GRADE_COUNT];
    memset(detailed, 0, sizeof(detailed));
    if (detail_count < 0) detail_count = 0;
    if (detail_count > MANIFEST_DETAIL_MAX)
        detail_count = MANIFEST_DETAIL_MAX;
    for (int i = 0; details && i < detail_count; i++) {
        const cargo_unit_t *unit = &details[i];
        if (!remote_manifest_detail_valid(unit)) continue;
        const cargo_receipt_chain_t *chain =
            remote_receipt_chain_for_snapshot(
                &remote_pending_receipts, ship, unit->pub);
        if (!cargo_store_push_with_chain(
                &staged, unit, chain)) {
            cargo_store_cleanup(&staged);
            return;
        }
        detailed[unit->commodity][unit->grade]++;
    }

    if (summary_count > 0) {
        uint8_t origin[8] = { 'S','R','V','M','I','R','R','0' };
        uint16_t out_idx = 0;
        for (int i = 0; i < summary_count; i++) {
            uint8_t c = summary[i].commodity;
            uint8_t gr = summary[i].grade;
            uint16_t n = summary[i].count;
            if (c >= COMMODITY_COUNT) continue;
            if (gr >= MINING_GRADE_COUNT) continue;
            cargo_kind_t kind;
            if (!cargo_kind_for_commodity(
                    (commodity_t)c, &kind)) {
                continue;
            }
            uint16_t remaining = detailed[c][gr] < n
                ? (uint16_t)(n - detailed[c][gr])
                : 0;
            for (uint16_t k = 0; k < remaining; k++) {
                cargo_unit_t unit = {0};
                if (!hash_legacy_migrate_unit(
                        origin, (commodity_t)c,
                        out_idx++, &unit)) {
                    continue;
                }
                unit.grade = gr;
                if (!cargo_store_push_with_chain(
                        &staged, &unit, NULL)) {
                    cargo_store_cleanup(&staged);
                    return;
                }
            }
        }
    }

    for (uint16_t i = 0; i < staged.manifest.count; i++) {
        (void)remote_receipt_cache_remove(
            &remote_pending_receipts,
            staged.manifest.units[i].pub);
    }
    cargo_store_t previous = ship->cargo_store;
    ship->cargo_store = staged;
    cargo_store_cleanup(&previous);
}

void apply_remote_contracts(const contract_t* contracts, int count) {
    /* Full replacement: clear all, then copy received */
    for (int i = 0; i < MAX_CONTRACTS; i++)
        g.world.contracts[i].active = false;
    for (int i = 0; i < count && i < MAX_CONTRACTS; i++)
        g.world.contracts[i] = contracts[i];
}

void apply_remote_player_known_contracts(uint32_t mask) {
    g.player_known_contract_mask = mask;
}

void apply_remote_player_market_memories(
    const NetMarketMemoryEntry *entries, int count) {
    /* Both transports own a separate presentation world. Rebuild the same
     * recipient-scoped market view from the wire packet in loopback and
     * remote play; the in-process authority has not shared this ship object
     * since local authority became a separate allocation. */
    if (count < 0) count = 0;
    if (count > PLAYER_MARKET_MEMORY_MAX_RECORDS)
        count = PLAYER_MARKET_MEMORY_MAX_RECORDS;
    knowledge_view_t *view = &LOCAL_PLAYER.ship->knowledge;
    memset(view, 0, sizeof(*view));
    view->capacity = SHIP_KNOWN_ITEM_CAP;
    for (int i = 0; i < count; i++) {
        const market_memory_t *memory = &entries[i].memory;
        if (!memory->active ||
            memory->memory_kind == (uint8_t)MARKET_MEMORY_NONE) {
            continue;
        }
        knowledge_item_t *item = &view->items[view->count++];
        item->kind = (uint8_t)KNOW_MARKET;
        item->payload_kind = (uint8_t)KNOW_PAYLOAD_MARKET_MEMORY;
        item->confidence = memory->confidence;
        item->salience = memory->salience;
        item->hops = entries[i].hops;
        item->observed_tick = memory->observed_tick;
        item->learned_tick = memory->observed_tick;
        memcpy(item->payload, memory, sizeof(*memory));
    }
}

void apply_remote_player_known_ledger(const NetKnownLedgerEntry *entries,
                                      int count) {
    if (count < 0) count = 0;
    if (count > PLAYER_KNOWN_LEDGER_MAX_RECORDS)
        count = PLAYER_KNOWN_LEDGER_MAX_RECORDS;
    g.known_station_ledger_count = count;
    for (int i = 0; i < count; i++)
        g.known_station_ledger[i] = entries[i];
}

void apply_remote_delivery_ledger(const NetDeliveryLedgerEntry *entries,
                                  int count) {
    if (count < 0) count = 0;
    if (count > DELIVERY_LEDGER_MAX_RECORDS)
        count = DELIVERY_LEDGER_MAX_RECORDS;
    g.delivery_ledger_count = count;
    for (int i = 0; i < count; i++)
        g.delivery_ledger[i] = entries[i];
}

void apply_remote_station_identity(const NetStationIdentity* si) {
    if (si->index >= MAX_STATIONS) return;
    station_t* st = &g.world.stations[si->index];
    float local_rotation[MAX_ARMS];
    for (int a = 0; a < MAX_ARMS; a++)
        local_rotation[a] = st->arm_rotation[a];
    bool smooth_rotation = station_ring_have_snapshot[si->index];

    bool was_active = station_is_active(st);
    bool coverage_changed = st->signal_range != si->signal_range ||
        st->pos.x != si->pos_x || st->pos.y != si->pos_y;
    st->scaffold = (si->flags & 1) != 0;
    st->planned  = (si->flags & 2) != 0;
    st->scaffold_progress = si->scaffold_progress;
    st->services = si->services;
    st->pos = v2(si->pos_x, si->pos_y);
    st->radius = si->radius;
    st->dock_radius = si->dock_radius;
    st->signal_range = si->signal_range;
    snprintf(st->name, sizeof(st->name), "%s", si->name);
    for (int c = 0; c < COMMODITY_COUNT; c++)
        st->base_price[c] = si->base_price[c];
    station_reconcile_module_diag_for_identity(st, si->modules, si->module_count);
    st->module_count = si->module_count;
    for (int m = 0; m < si->module_count && m < MAX_MODULES_PER_STATION; m++)
        station_module_copy_identity(&st->modules[m], &si->modules[m]);
    for (int m = si->module_count; m < MAX_MODULES_PER_STATION; m++)
        memset(&st->modules[m], 0, sizeof(st->modules[m]));
    st->arm_count = si->arm_count;
    for (int a = 0; a < MAX_ARMS; a++) {
        st->arm_speed[a] = si->arm_speed[a];
        st->ring_offset[a] = si->ring_offset[a];
        if (smooth_rotation) {
            station_ring_correction[si->index][a] =
                nearest_angle_delta(local_rotation[a], si->arm_rotation[a]);
            st->arm_rotation[a] = local_rotation[a];
        } else {
            st->arm_rotation[a] = si->arm_rotation[a];
            station_ring_correction[si->index][a] = 0.0f;
        }
        st->arm_omega[a] = si->arm_omega[a];
    }
    station_ring_have_snapshot[si->index] = true;
    /* Placement plans (faction-shared blueprint slots) */
    st->placement_plan_count = si->plan_count;
    for (int p = 0; p < si->plan_count && p < 8; p++) {
        st->placement_plans[p].type  = si->plans[p].type;
        st->placement_plans[p].ring  = si->plans[p].ring;
        st->placement_plans[p].slot  = si->plans[p].slot;
        st->placement_plans[p].owner = si->plans[p].owner;
    }
    /* Pending shipyard orders — head-of-queue first */
    st->pending_scaffold_count = si->pending_scaffold_count;
    if (st->pending_scaffold_count > 4) st->pending_scaffold_count = 4;
    for (int p = 0; p < st->pending_scaffold_count; p++) {
        st->pending_scaffolds[p].type  = si->pending_scaffolds[p].type;
        st->pending_scaffolds[p].owner = si->pending_scaffolds[p].owner;
    }
    st->pending_ship_build_count = si->pending_ship_build_count;
    if (st->pending_ship_build_count > 4) st->pending_ship_build_count = 4;
    memset(st->pending_ship_builds, 0, sizeof(st->pending_ship_builds));
    for (int p = 0; p < st->pending_ship_build_count; p++) {
        st->pending_ship_builds[p].hull_class =
            si->pending_ship_builds[p].hull_class;
        st->pending_ship_builds[p].build_progress =
            si->pending_ship_builds[p].build_progress;
        /*
         * Station identity intentionally carries no ownership authority.
         * Client replicas retain an explicit unknown mode and a zero/NONE
         * principal rather than reconstructing identity from a wire slot.
         */
        st->pending_ship_builds[p].mode = PENDING_SHIP_BUILD_MODE_UNKNOWN;
    }
    memcpy(st->stored_hull_count, si->stored_hull_count,
           sizeof(st->stored_hull_count));
    snprintf(st->hail_message, sizeof(st->hail_message), "%s", si->hail_message);
    for (int i = 0; i < STATION_IDENTITY_CHATTER_LINES; i++) {
        snprintf(st->miner_chatter[i], sizeof(st->miner_chatter[i]), "%s",
                 si->miner_chatter[i]);
        snprintf(st->hauler_chatter[i], sizeof(st->hauler_chatter[i]), "%s",
                 si->hauler_chatter[i]);
    }
    snprintf(st->rati_hail_message, sizeof(st->rati_hail_message), "%s",
             si->rati_hail_message);
    snprintf(st->currency_name, sizeof(st->currency_name), "%s", si->currency_name);
    /* Mirror the station's Ed25519 pubkey for client-side verification of
     * future signed events (#479 B). The secret stays server-side. */
    memcpy(st->station_pubkey, si->station_pubkey, sizeof(st->station_pubkey));
    st->faction_id = si->faction_id;
    st->faction_allegiance = si->faction_allegiance;
    st->faction_ideology = si->faction_ideology;
    memcpy(st->faction_relations, si->faction_relations,
           sizeof(st->faction_relations));
    st->policy_card_count = si->policy_card_count;
    if (st->policy_card_count > STATION_IDENTITY_POLICY_CARD_COUNT)
        st->policy_card_count = STATION_IDENTITY_POLICY_CARD_COUNT;
    for (int i = 0; i < STATION_IDENTITY_POLICY_CARD_COUNT; i++) {
        st->policy_card_ids[i] =
            (i < st->policy_card_count) ? si->policy_card_ids[i] : 0;
        st->policy_card_domains[i] = 0;
        st->policy_card_costs[i] = 0;
        st->policy_card_scores[i] = 0.0f;
    }
    /* A commissioned relay changes both the map borders and local flight
     * prediction. Avoid rebuilding the field on inventory or arm updates. */
    if (was_active != station_is_active(st) || (coverage_changed && station_is_active(st)))
        rebuild_signal_chain(&g.world);
}

void apply_remote_station_diag(uint8_t station_id, const uint8_t *diag,
                               int module_count) {
    if (station_id >= MAX_STATIONS || !diag) return;
    station_t *st = &g.world.stations[station_id];
    if (module_count < 0) module_count = 0;
    if (module_count > MAX_MODULES_PER_STATION)
        module_count = MAX_MODULES_PER_STATION;
    for (int m = 0; m < MAX_MODULES_PER_STATION; m++)
        st->modules[m].flow_diag = (m < module_count) ? diag[m] : STATION_FLOW_DIAG_NONE;
}

void apply_remote_scaffolds(const NetScaffoldState* received, int count) {
    bool seen[MAX_SCAFFOLDS] = { false };
    bool tow_relevance_changed = false;
    const NetProtocolInfo *info = net_protocol_info();
    bool replacement_snapshot = !info ||
        (info->capabilities & SIGNAL_PROTOCOL_CAP_SCAFFOLD_REMOVE) == 0;
    for (int i = 0; i < count; i++) {
        uint8_t idx = received[i].index;
        if (idx >= MAX_SCAFFOLDS) continue;
        scaffold_interp_begin_update(idx);
        scaffold_t *sc = &g.scaffold_interp.curr[idx];
        bool was_active = sc->active;
        sc->active = true;
        if (!was_active) tow_relevance_changed = true;
        sc->state = (scaffold_state_t)received[i].state;
        sc->module_type = (module_type_t)received[i].module_type;
        sc->owner = received[i].owner;
        sc->pos = v2(received[i].pos_x, received[i].pos_y);
        sc->vel = v2(received[i].vel_x, received[i].vel_y);
        sc->radius = received[i].radius;
        sc->build_amount = received[i].build_amount;
        sc->built_at_station =
            received[i].built_at_station >= 0 &&
            received[i].built_at_station < MAX_STATIONS
                ? received[i].built_at_station
                : -1;
        seen[idx] = true;
    }
    if (replacement_snapshot) {
        for (int i = 0; i < MAX_SCAFFOLDS; i++) {
            if (!seen[i] && g.scaffold_interp.curr[i].active) {
                scaffold_interp_begin_update(i);
                g.scaffold_interp.curr[i].active = false;
                tow_relevance_changed = true;
            }
        }
    }
    if (g.tow_snapshot_received && tow_relevance_changed)
        net_reproject_tow_snapshot();
}

void apply_remote_scaffold_remove(const uint8_t* indices, int count) {
    if (!indices || count <= 0) return;

    for (int i = 0; i < count; i++) {
        uint8_t idx = indices[i];
        if (idx >= MAX_SCAFFOLDS) continue;
        scaffold_interp_begin_update(idx);
        g.scaffold_interp.curr[idx].active = false;
    }
    if (g.tow_snapshot_received)
        net_reproject_tow_snapshot();
}

void apply_remote_scaffold_motion(const NetScaffoldMotionState* received,
                                  int count) {
    if (!received || count <= 0) return;

    for (int i = 0; i < count; i++) {
        uint8_t idx = received[i].index;
        if (idx >= MAX_SCAFFOLDS) continue;
        scaffold_t *sc = &g.scaffold_interp.curr[idx];
        if (!sc->active) continue;
        scaffold_interp_begin_update(idx);
        sc->pos = v2(received[i].pos_x, received[i].pos_y);
        sc->vel = v2(received[i].vel_x, received[i].vel_y);
    }
}

void apply_remote_cargo_pods(const NetCargoPodState* received, int count) {
    bool seen[MAX_CARGO_PODS] = { false };
    bool tow_relevance_changed = false;
    const NetProtocolInfo *info = net_protocol_info();
    bool replacement_snapshot = !info ||
        (info->capabilities & SIGNAL_PROTOCOL_CAP_CARGO_POD_REMOVE) == 0;
    for (int i = 0; i < count; i++) {
        uint8_t idx = received[i].index;
        if (idx >= MAX_CARGO_PODS) continue;
        bool was_active = g.cargo_pod_interp.curr[idx].active;
        cargo_pod_interp_begin_update(idx);
        cargo_pod_t *pod = &g.cargo_pod_interp.curr[idx];
        pod->active = true;
        if (!was_active) tow_relevance_changed = true;
        pod->kind = (cargo_pod_kind_t)received[i].kind;
        pod->commodity = (commodity_t)received[i].commodity;
        if (!g.tow_snapshot_received) cargo_pod_clear_tractor(pod);
        pod->pos = v2(received[i].pos_x, received[i].pos_y);
        pod->vel = v2(received[i].vel_x, received[i].vel_y);
        pod->radius = received[i].radius;
        pod->rotation = received[i].rotation;
        pod->quantity = received[i].quantity;
        pod->manifest_count = received[i].manifest_count;
        memset(pod->manifest_units, 0, sizeof(pod->manifest_units));
        pod->shipment_id = received[i].shipment_id;
        pod->summary_flags = received[i].summary_flags;
        pod->summary_grade = received[i].summary_grade;
        pod->summary_buy_quote = received[i].summary_buy_quote;
        pod->summary_origin_station = received[i].summary_origin_station;
        pod->custody_station = received[i].custody_station;
        memcpy(pod->selection_token,
               received[i].selection_token,
               sizeof(pod->selection_token));
        if (!g.tow_snapshot_received) {
            if (received[i].tractor_player >= 0) {
                cargo_pod_set_player_tractor(pod, received[i].tractor_player);
            } else if (received[i].tractor_station > 0 &&
                       received[i].tractor_module > 0) {
                cargo_pod_set_module_tractor(
                    pod, (int)received[i].tractor_station - 1,
                    (int)received[i].tractor_module - 1);
            }
        }
        pod->tow_hardpoint_tag = received[i].tow_hardpoint_tag <=
                CARGO_POD_HARDPOINT_COUNT
            ? received[i].tow_hardpoint_tag : 0;
        pod_playback_update(idx, received[i].server_tick);
        seen[idx] = true;
    }
    if (replacement_snapshot) {
        for (int i = 0; i < MAX_CARGO_PODS; i++) {
            if (seen[i] || !g.cargo_pod_interp.curr[i].active) continue;
            cargo_pod_interp_begin_update(i);
            g.cargo_pod_interp.curr[i].active = false;
            pod_paths[i].count = 0;
            tow_relevance_changed = true;
        }
    }
    if (g.tow_snapshot_received && tow_relevance_changed)
        net_reproject_tow_snapshot();
    else
        sync_local_towed_pods_from_cargo_authority();
}

void apply_remote_cargo_pod_remove(const uint8_t* indices, int count) {
    if (!indices || count <= 0) return;

    for (int i = 0; i < count; i++) {
        uint8_t idx = indices[i];
        if (idx >= MAX_CARGO_PODS) continue;
        cargo_pod_interp_begin_update(idx);
        g.cargo_pod_interp.curr[idx].active = false;
        pod_paths[idx].count = 0;
    }
    if (g.tow_snapshot_received)
        net_reproject_tow_snapshot();
    else
        sync_local_towed_pods_from_cargo_authority();
}

void apply_remote_cargo_pod_motion(const NetCargoPodMotionState* received,
                                   int count) {
    if (!received || count <= 0) return;

    for (int i = 0; i < count; i++) {
        uint8_t idx = received[i].index;
        if (idx >= MAX_CARGO_PODS) continue;

        cargo_pod_t *pod = &g.cargo_pod_interp.curr[idx];
        if (!pod->active) continue;
        cargo_pod_interp_begin_update(idx);
        pod->pos = v2(received[i].pos_x, received[i].pos_y);
        pod->vel = v2(received[i].vel_x, received[i].vel_y);
        pod->rotation = received[i].rotation;
        pod_playback_update(idx, received[i].server_tick);
    }
}

void apply_remote_cargo_pod_linear(const NetCargoPodLinearState* received,
                                   int count) {
    if (!received || count <= 0) return;

    for (int i = 0; i < count; i++) {
        uint8_t idx = received[i].index;
        if (idx >= MAX_CARGO_PODS) continue;

        cargo_pod_t *pod = &g.cargo_pod_interp.curr[idx];
        if (!pod->active) continue;
        cargo_pod_interp_begin_update(idx);
        pod->pos = v2(received[i].pos_x, received[i].pos_y);
        pod->vel = v2(received[i].vel_x, received[i].vel_y);
        pod_playback_update(idx, received[i].server_tick);
    }
}

void apply_remote_interactions(const sim_interaction_t *items, int count) {
    memset(&g.world.interactions, 0, sizeof(g.world.interactions));
    if (!items || count <= 0) return;
    if (count > SIM_MAX_INTERACTIONS) count = SIM_MAX_INTERACTIONS;
    for (int i = 0; i < count; i++) {
        if (items[i].type == SIM_INTERACTION_NONE) continue;
        if (g.world.interactions.count >= SIM_MAX_INTERACTIONS) break;
        g.world.interactions.items[g.world.interactions.count++] = items[i];
    }
}

void apply_remote_interaction_drift(const NetInteractionDriftState *items,
                                    int count) {
    if (!items || count <= 0) return;
    if (count > SIM_MAX_INTERACTIONS) count = SIM_MAX_INTERACTIONS;
    for (int i = 0; i < count; i++) {
        uint8_t idx = items[i].index;
        if (idx >= g.world.interactions.count) continue;
        sim_interaction_t *it = &g.world.interactions.items[idx];
        if (it->type == SIM_INTERACTION_NONE) continue;
        it->source_pos = v2(items[i].source_x, items[i].source_y);
        it->target_pos = v2(items[i].target_x, items[i].target_y);
        it->range = items[i].range;
        it->intensity = items[i].intensity;
    }
}

static bool net_tow_revision_before(uint32_t a, uint32_t b) {
    return (int32_t)(a - b) < 0;
}

static bool net_tow_link_shape_valid(const tow_link_t *link,
                                     uint32_t snapshot_revision) {
    if (!link || !link->active || entity_ref_is_none(link->source) ||
        entity_ref_is_none(link->target) || link->target.part != -1 ||
        link->source.generation == 0 || link->target.generation == 0 ||
        link->revision == 0 ||
        net_tow_revision_before(snapshot_revision, link->revision) ||
        link->state <= TOW_LINK_INACTIVE ||
        link->state > TOW_LINK_RELEASING) {
        return false;
    }
    bool target_valid =
        (link->target.kind == ENTITY_KIND_ASTEROID &&
         link->target.index >= 0 && link->target.index < MAX_ASTEROIDS) ||
        (link->target.kind == ENTITY_KIND_CARGO_POD &&
         link->target.index >= 0 && link->target.index < MAX_CARGO_PODS) ||
        (link->target.kind == ENTITY_KIND_SCAFFOLD &&
         link->target.index >= 0 && link->target.index < MAX_SCAFFOLDS);
    if (!target_valid) return false;
    if (link->source.kind == ENTITY_KIND_SHIP) {
        if (link->source.index < WORLD_PLAYER_SHIP_BASE ||
            link->source.index >= WORLD_SHIP_CAP ||
            link->source.part != -1) {
            return false;
        }
        if (link->profile == TOW_PROFILE_SHIP_FRAGMENT) {
            return link->target.kind == ENTITY_KIND_ASTEROID &&
                   link->slot < 10 &&
                   (link->source.index < WORLD_NPC_SHIP_BASE ||
                    link->slot == 0);
        }
        if (link->profile == TOW_PROFILE_SHIP_POD) {
            return link->target.kind == ENTITY_KIND_CARGO_POD &&
                   link->source.index < WORLD_NPC_SHIP_BASE &&
                   link->slot < 10;
        }
        if (link->profile == TOW_PROFILE_SHIP_SCAFFOLD) {
            return link->target.kind == ENTITY_KIND_SCAFFOLD &&
                   link->slot == 0;
        }
        return false;
    }
    return link->source.kind == ENTITY_KIND_STATION_MODULE &&
           link->source.index >= 0 &&
           link->source.index < MAX_STATIONS &&
           link->source.part >= 0 &&
           link->source.part < MAX_MODULES_PER_STATION &&
           link->profile == TOW_PROFILE_MODULE_POD &&
           link->target.kind == ENTITY_KIND_CARGO_POD &&
           link->slot == 0;
}

static bool net_tow_links_conflict(const tow_link_t *a,
                                   const tow_link_t *b) {
    if (a->target.kind == b->target.kind &&
        a->target.index == b->target.index &&
        a->target.part == b->target.part) {
        return true;
    }
    /*
     * A station module has a set of physical pod hold points, but those
     * points are not individually addressable in the compatibility model.
     * The server therefore publishes every MODULE_POD relation at slot zero.
     * Target identity still makes each relation unique; treating slot zero as
     * exclusive here would reject a valid multi-pod dock snapshot wholesale.
     */
    if (a->profile == TOW_PROFILE_MODULE_POD &&
        b->profile == TOW_PROFILE_MODULE_POD) {
        return false;
    }
    return a->source.kind == b->source.kind &&
           a->source.index == b->source.index &&
           a->source.part == b->source.part &&
           a->profile == b->profile &&
           a->slot == b->slot;
}

static tractor_binding_t net_tow_binding_for_source(entity_ref_t source) {
    tractor_binding_t binding;
    tractor_binding_clear(&binding);
    if (source.kind == ENTITY_KIND_SHIP &&
        source.index >= WORLD_PLAYER_SHIP_BASE &&
        source.index < WORLD_NPC_SHIP_BASE) {
        binding.kind = TRACTOR_SOURCE_PLAYER;
        binding.source_index =
            (int16_t)(source.index - WORLD_PLAYER_SHIP_BASE);
    } else if (source.kind == ENTITY_KIND_SHIP &&
               source.index >= WORLD_NPC_SHIP_BASE &&
               source.index < WORLD_SHIP_CAP) {
        binding.kind = TRACTOR_SOURCE_NPC;
        binding.source_index =
            (int16_t)(source.index - WORLD_NPC_SHIP_BASE);
    } else if (source.kind == ENTITY_KIND_STATION_MODULE) {
        binding.kind = TRACTOR_SOURCE_STATION_MODULE;
        binding.source_index = source.index;
        binding.source_part = source.part;
    }
    binding.source_generation = source.generation;
    return binding;
}

static bool net_tow_ship_source_is_live(entity_ref_t source) {
    if (source.kind != ENTITY_KIND_SHIP ||
        source.index < WORLD_PLAYER_SHIP_BASE ||
        source.index >= WORLD_SHIP_CAP) {
        return false;
    }
    /*
     * The atomic relation carries the server's ship generation. Client ship
     * slots are created independently, so their local generation can differ
     * after a server restart or reconnect even though both sides name the
     * same live player/NPC. Requiring equality here accepted the relation but
     * then discarded its render projection, hiding every online tether.
     *
     * Snapshot revisions reject delayed relation sets. At projection time we
     * only need to prove that the named source slot still has a live actor;
     * the server generation remains attached to the target binding.
     */
    if (source.index < WORLD_NPC_SHIP_BASE) {
        int player = source.index - WORLD_PLAYER_SHIP_BASE;
        return player >= 0 && player < MAX_PLAYERS &&
               g.world.players[player].connected &&
               g.world.players[player].ship != NULL;
    }

    int npc = source.index - WORLD_NPC_SHIP_BASE;
    return npc >= 0 && npc < MAX_NPC_SHIPS &&
           g.npc_interp.curr[npc].active;
}

static bool net_tow_source_is_relevant(entity_ref_t source) {
    if (source.kind == ENTITY_KIND_SHIP)
        return net_tow_ship_source_is_live(source);
    if (source.kind != ENTITY_KIND_STATION_MODULE ||
        source.index < 0 || source.index >= MAX_STATIONS ||
        source.part < 0 || source.part >= MAX_MODULES_PER_STATION) {
        return false;
    }
    const station_t *station = &g.world.stations[source.index];
    return station_exists(station) &&
           source.part < station->module_count;
}

static bool net_tow_target_is_relevant(entity_ref_t target) {
    /*
     * Non-ship generation numbers are opaque on the client because the
     * asteroid/pod/scaffold roster streams intentionally do not expose their
     * pool generations. Keep the complete generation-bearing ref in
     * g.world.tow_links, but only project it onto a currently relevant body.
     * Equal-revision snapshot delivery re-runs this gate, which restores a
     * valid beam after relevance re-entry. A newer replacement/release
     * revision wins before projection, so an older relation cannot be
     * inherited by a recycled target slot once that authority is observed.
     */
    if (target.kind == ENTITY_KIND_ASTEROID &&
        target.index >= 0 && target.index < MAX_ASTEROIDS) {
        return g.asteroid_interp.curr[target.index].active;
    }
    if (target.kind == ENTITY_KIND_CARGO_POD &&
        target.index >= 0 && target.index < MAX_CARGO_PODS) {
        return g.cargo_pod_interp.curr[target.index].active;
    }
    if (target.kind == ENTITY_KIND_SCAFFOLD &&
        target.index >= 0 && target.index < MAX_SCAFFOLDS) {
        return g.scaffold_interp.curr[target.index].active;
    }
    return false;
}

static void net_clear_tow_projections(void) {
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        tractor_binding_clear(&g.world.asteroids[i].tractor);
        tractor_binding_clear(&g.asteroid_interp.prev[i].tractor);
        tractor_binding_clear(&g.asteroid_interp.curr[i].tractor);
    }
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        tractor_binding_clear(&g.world.cargo_pods[i].tractor);
        tractor_binding_clear(&g.cargo_pod_interp.prev[i].tractor);
        tractor_binding_clear(&g.cargo_pod_interp.curr[i].tractor);
    }
    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        tractor_binding_clear(&g.world.scaffolds[i].tractor);
        tractor_binding_clear(&g.scaffold_interp.prev[i].tractor);
        tractor_binding_clear(&g.scaffold_interp.curr[i].tractor);
    }
    for (int i = 0; i < WORLD_SHIP_CAP; i++) {
        if (!g.world.ships[i].active) continue;
        ship_t *ship = &g.world.ships[i].component;
        ship->towed_count = 0;
        ship->towed_pod_count = 0;
        ship->towed_scaffold = -1;
        memset(ship->towed_fragments, -1, sizeof(ship->towed_fragments));
        memset(ship->towed_pods, -1, sizeof(ship->towed_pods));
    }
    for (int i = 0; i < NET_MAX_PLAYERS; i++) {
        g.player_interp.prev[i].towed_count = 0;
        g.player_interp.curr[i].towed_count = 0;
        for (int slot = 0; slot < 10; slot++) {
            g.player_interp.prev[i].towed_fragments[slot] = 0xFFFFu;
            g.player_interp.curr[i].towed_fragments[slot] = 0xFFFFu;
        }
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        g.npc_interp.prev[i].towed_fragment = -1;
        g.npc_interp.curr[i].towed_fragment = -1;
        g.npc_interp.prev[i].towed_scaffold = -1;
        g.npc_interp.curr[i].towed_scaffold = -1;
    }
}

static void net_project_tow_target(entity_ref_t target,
                                   tractor_binding_t binding) {
    if (target.kind == ENTITY_KIND_ASTEROID &&
        target.index >= 0 && target.index < MAX_ASTEROIDS) {
        g.world.asteroids[target.index].tractor = binding;
        g.asteroid_interp.prev[target.index].tractor = binding;
        g.asteroid_interp.curr[target.index].tractor = binding;
    } else if (target.kind == ENTITY_KIND_CARGO_POD &&
               target.index >= 0 && target.index < MAX_CARGO_PODS) {
        g.world.cargo_pods[target.index].tractor = binding;
        g.cargo_pod_interp.prev[target.index].tractor = binding;
        g.cargo_pod_interp.curr[target.index].tractor = binding;
    } else if (target.kind == ENTITY_KIND_SCAFFOLD &&
               target.index >= 0 && target.index < MAX_SCAFFOLDS) {
        g.world.scaffolds[target.index].tractor = binding;
        g.scaffold_interp.prev[target.index].tractor = binding;
        g.scaffold_interp.curr[target.index].tractor = binding;
    }
}

static void net_project_tow_source(const tow_link_t *link) {
    if (!link || link->source.kind != ENTITY_KIND_SHIP) return;
    int ship_slot = link->source.index;
    ship_t *ship = g.world.ships[ship_slot].active
        ? &g.world.ships[ship_slot].component : NULL;
    if (link->profile == TOW_PROFILE_SHIP_FRAGMENT) {
        if (ship) {
            ship->towed_fragments[link->slot] = link->target.index;
            if (ship->towed_count <= link->slot)
                ship->towed_count = (uint8_t)(link->slot + 1);
        }
        if (ship_slot < WORLD_NPC_SHIP_BASE) {
            int player = ship_slot - WORLD_PLAYER_SHIP_BASE;
            g.player_interp.prev[player].towed_fragments[link->slot] =
                (uint16_t)link->target.index;
            g.player_interp.curr[player].towed_fragments[link->slot] =
                (uint16_t)link->target.index;
            if (g.player_interp.prev[player].towed_count <= link->slot) {
                g.player_interp.prev[player].towed_count =
                    (uint8_t)(link->slot + 1);
            }
            if (g.player_interp.curr[player].towed_count <= link->slot) {
                g.player_interp.curr[player].towed_count =
                    (uint8_t)(link->slot + 1);
            }
        } else {
            int npc = ship_slot - WORLD_NPC_SHIP_BASE;
            g.npc_interp.prev[npc].towed_fragment = link->target.index;
            g.npc_interp.curr[npc].towed_fragment = link->target.index;
        }
    } else if (link->profile == TOW_PROFILE_SHIP_POD && ship) {
        ship->towed_pods[link->slot] = link->target.index;
        if (ship->towed_pod_count <= link->slot)
            ship->towed_pod_count = (uint8_t)(link->slot + 1);
    } else if (link->profile == TOW_PROFILE_SHIP_SCAFFOLD) {
        if (ship) ship->towed_scaffold = link->target.index;
        if (ship_slot >= WORLD_NPC_SHIP_BASE) {
            int npc = ship_slot - WORLD_NPC_SHIP_BASE;
            g.npc_interp.prev[npc].towed_scaffold = link->target.index;
            g.npc_interp.curr[npc].towed_scaffold = link->target.index;
        }
    }
}

static void finish_asteroid_tow(int slot, const remote_path_t *path) {
    asteroid_t *curr = &g.asteroid_interp.curr[slot];
    if (!curr->active || asteroid_has_tractor(curr)) return;
    float elapsed = clampf(g.asteroid_interp.elapsed[slot], 0.0f,
                           ASTEROID_RENDER_PREDICT_MAX_SEC);
    asteroid_t visual = asteroid_render_state_at(slot, elapsed, true);
    remote_pose_t pose = remote_path_sample(
        path, &playback_clock, REMOTE_PLAYER_RENDER_EXTRAPOLATE_MAX_SEC);
    visual.pos = pose.pos;
    visual.vel = pose.vel;
    g.asteroid_interp.prev[slot] = visual;
    g.asteroid_interp.elapsed[slot] = 0.0f;
    vec2 pos, vel;
    float horizon = fminf(elapsed, REMOTE_PLAYER_RENDER_EXTRAPOLATE_MAX_SEC);
    asteroid_presentation_predict_motion(curr, horizon, true, &pos, &vel);
    curr->pos = pos;
    curr->vel = vel;
    curr->age += elapsed;
    curr->rotation = wrap_angle(curr->rotation + curr->spin * elapsed);
    g.asteroid_interp.acceleration_valid[slot] = false;
}

static void finish_pod_trajectory(int i, tractor_binding_t old) {
    cargo_pod_t *curr = &g.cargo_pod_interp.curr[i];
    tractor_binding_t binding = curr->tractor;
    if (old.kind == binding.kind && old.source_index == binding.source_index) return;
    float elapsed = g.cargo_pod_interp.elapsed[i];
    if (curr->active && (pod_paths[i].count ||
                         (elapsed > 0.0f && old.kind != binding.kind))) {
        curr->tractor = old;
        cargo_pod_interp_begin_update(i);
        cargo_pod_predict_motion(curr, elapsed, cargo_pod_free_motion(curr));
        curr->tractor = binding;
        g.cargo_pod_interp.prev[i].tractor = binding;
    }
    pod_paths[i].count = 0;
}

static bool smoke_remote_release(int pod) {
    const int rock = MAX_ASTEROIDS - 1;
    asteroid_t prev = g.asteroid_interp.prev[rock];
    asteroid_t curr = g.asteroid_interp.curr[rock];
    float elapsed = g.asteroid_interp.elapsed[rock];
    bool valid = g.asteroid_interp.acceleration_valid[rock];
    uint16_t id = tow_path_id[rock];
    remote_path_t saved = pod_paths[pod];
    remote_clock_t clock = playback_clock;
    playback_clock = (remote_clock_t){.tick = 100, .offset = -REMOTE_BUFFER_SEC};
    remote_pose_t shown = {100, v2(85, 5), v2(90, 4), 0};
    remote_path_t path = {.samples = {shown}, .count = 1};

    tow_path_id[rock] = 0;
    g.asteroid_interp.curr[rock] = (asteroid_t){
        .active = true, .pos = v2(100, 5), .vel = v2(100, 4)};
    g.asteroid_interp.prev[rock] = g.asteroid_interp.curr[rock];
    g.asteroid_interp.elapsed[rock] = 0.05f;
    finish_asteroid_tow(rock, &path);
    asteroid_t a = asteroid_render_state_at(rock, g.asteroid_interp.elapsed[rock], false);

    cargo_pod_t *p = &g.cargo_pod_interp.curr[pod];
    cargo_pod_set_player_tractor(p, 1);
    tractor_binding_t old = p->tractor;
    cargo_pod_clear_tractor(p);
    p->pos = v2(100, 5);
    p->vel = v2(100, 4);
    pod_paths[pod] = path;
    g.cargo_pod_interp.elapsed[pod] = 0.0f;
    finish_pod_trajectory(pod, old);
    cargo_pod_t b = cargo_pod_render_state_at(pod, g.cargo_pod_interp.elapsed[pod]);
    bool ok = !pod_paths[pod].count && !cargo_pod_has_player_tractor(p) &&
        fabsf(g.asteroid_interp.curr[rock].pos.x - 105.0f) < 0.001f &&
        fabsf(p->pos.x - 100.0f) < 0.001f &&
        v2_dist_sq(a.pos, shown.pos) < 0.0001f && v2_dist_sq(a.vel, shown.vel) < 0.0001f &&
        v2_dist_sq(b.pos, shown.pos) < 0.0001f && v2_dist_sq(b.vel, shown.vel) < 0.0001f;
    playback_clock = clock;
    pod_paths[pod] = saved;
    tow_path_id[rock] = id;
    g.asteroid_interp.prev[rock] = prev;
    g.asteroid_interp.curr[rock] = curr;
    g.asteroid_interp.elapsed[rock] = elapsed;
    g.asteroid_interp.acceleration_valid[rock] = valid;
    return ok;
}

static void net_reproject_tow_snapshot(void) {
    const tow_link_t *next[PILOT_TOW_CAP + MAX_NPC_SHIPS] = {0};
    tractor_binding_t old_binding[MAX_CARGO_PODS];
    for (int i = 0; i < MAX_CARGO_PODS; i++)
        old_binding[i] = g.cargo_pod_interp.curr[i].tractor;
    memset(tow_path_id, 0, sizeof(tow_path_id));
    net_clear_tow_projections();
    for (int i = 0; i < MAX_TOW_LINKS; i++) {
        const tow_link_t *link = &g.world.tow_links[i];
        if (!link->active ||
            !net_tow_source_is_relevant(link->source) ||
            !net_tow_target_is_relevant(link->target)) {
            continue;
        }
        mark_tow_path(link, next);
        net_project_tow_source(link);
        net_project_tow_target(
            link->target,
            net_tow_binding_for_source(link->source));
    }
    /* Finish buffered movement before clearing or reusing a tow slot. */
    for (int i = 0; i < PILOT_TOW_CAP + MAX_NPC_SHIPS; i++) {
        remote_tow_path_t *tow = &tow_paths[i];
        if (tow->path.count && tow_path_id[tow->target.index] != i + 1) {
            finish_asteroid_tow(tow->target.index, &tow->path);
            tow->path.count = 0;
        }
        if (next[i]) remote_tow_bind(tow, next[i]);
    }
    for (int i = 0; i < MAX_CARGO_PODS; i++)
        finish_pod_trajectory(i, old_binding[i]);
}

void apply_remote_tow_links(const tow_link_t *links, int count,
                            uint32_t revision, uint32_t server_tick) {
    if (count < 0 || count > MAX_TOW_LINKS ||
        (count > 0 && !links)) {
        return;
    }
    if (g.tow_snapshot_received &&
        revision != g.tow_snapshot_revision &&
        net_tow_revision_before(revision, g.tow_snapshot_revision)) {
        return;
    }

    bool duplicate_revision =
        g.tow_snapshot_received && revision == g.tow_snapshot_revision;
    tow_link_t accepted[MAX_TOW_LINKS];
    int accepted_count = 0;
    if (duplicate_revision) {
        /* Equal revisions are duplicate delivery, not a new command. Reuse
         * the accepted relation set so a same-version packet with different
         * bytes cannot mutate authority, while still re-projecting after a
         * target identity enters relevance. */
        for (int i = 0; i < MAX_TOW_LINKS; i++) {
            if (g.world.tow_links[i].active)
                accepted[accepted_count++] = g.world.tow_links[i];
        }
    } else {
        for (int i = 0; i < count; i++) {
            if (!net_tow_link_shape_valid(&links[i], revision))
                return;
            for (int j = 0; j < accepted_count; j++) {
                if (net_tow_links_conflict(&accepted[j], &links[i]))
                    return;
            }
            accepted[accepted_count++] = links[i];
        }
    }

    memset(g.world.tow_links, 0, sizeof(g.world.tow_links));
    for (int i = 0; i < accepted_count; i++)
        g.world.tow_links[i] = accepted[i];
    net_reproject_tow_snapshot();
    g.world.tow_revision = revision;
    g.tow_snapshot_received = true;
    g.tow_snapshot_revision = revision;
    if (!duplicate_revision) {
        g.world.tow_revision_tick = server_tick;
        g.tow_snapshot_server_tick = server_tick;
    }
}

/* Defined in main.c — process events for audio + UI */
extern void process_sim_events(const sim_events_t *events);

void apply_remote_events(const sim_event_t *events, int count) {
    /* Process immediately — Emscripten WebSocket callbacks fire async,
     * so we can't rely on g.world.events surviving until sim_step. */
    if (count > SIM_MAX_EVENTS) count = SIM_MAX_EVENTS;
    sim_events_t temp;
    memcpy(temp.events, events, (size_t)count * sizeof(sim_event_t));
    temp.count = count;
    process_sim_events(&temp);
}

void apply_remote_signal_channel(const NetSignalChannelMsg *msgs, int count) {
    /* Rebuild the client-side ring buffer from the snapshot. Server is
     * authoritative; on every post we get the current tail. */
    signal_channel_t *ch = &g.world.signal_channel;
    memset(ch, 0, sizeof(*ch));
    int n = count;
    if (n > SIGNAL_CHANNEL_CAPACITY) n = SIGNAL_CHANNEL_CAPACITY;
    for (int i = 0; i < n; i++) {
        signal_channel_msg_t *dst = &ch->msgs[i];
        memset(dst, 0, sizeof(*dst));
        dst->id = msgs[i].id;
        dst->timestamp_ms = msgs[i].timestamp_ms;
        dst->sender_station = msgs[i].sender_station;
        size_t tn = strlen(msgs[i].text);
        if (tn > SIGNAL_CHANNEL_TEXT_MAX - 1) tn = SIGNAL_CHANNEL_TEXT_MAX - 1;
        memcpy(dst->text, msgs[i].text, tn);
        dst->text_len = (uint8_t)tn;
        memcpy(dst->entry_hash, msgs[i].entry_hash, sizeof(dst->entry_hash));
        if (msgs[i].id > ch->next_id) ch->next_id = msgs[i].id;
        memcpy(ch->last_hash, dst->entry_hash, sizeof(ch->last_hash));
    }
    ch->count = n;
    ch->head = n % SIGNAL_CHANNEL_CAPACITY;
}

static bool net_hash32_is_zero(const uint8_t hash[32]) {
    for (int i = 0; i < 32; i++) {
        if (hash[i] != 0) return false;
    }
    return true;
}

static void net_station_hail_label(uint8_t station, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (station >= MAX_STATIONS) {
        snprintf(out, cap, "Unknown");
        return;
    }
    const station_t *st = &g.world.stations[station];
    if (net_hash32_is_zero(st->station_pubkey)) {
        snprintf(out, cap, "%s", st->name);
        return;
    }
    char id[8];
    mining_callsign_from_pubkey(st->station_pubkey, id);
    snprintf(out, cap, "%s [%s]", st->name, id);
}

static bool net_hail_reason_text(const NetHailReason *reason,
                                 char *out,
                                 size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!reason || reason->flags == 0u) return false;

    switch ((hail_decision_mode_t)reason->mode) {
    case HAIL_DECISION_MODE_DOCKED:
        snprintf(out, cap, "station knows you are docked");
        return true;
    case HAIL_DECISION_MODE_DOCK_RANGE:
        snprintf(out, cap, "dock signal has priority");
        return true;
    case HAIL_DECISION_MODE_SIGNAL_RANGE:
        if (reason->candidate_count > 1u) {
            snprintf(out, cap, "closest of %u station signals",
                     (unsigned)reason->candidate_count);
        } else {
            snprintf(out, cap, "only station signal in range");
        }
        return true;
    case HAIL_DECISION_MODE_NONE:
    default:
        if (reason->candidate_count == 0u) {
            snprintf(out, cap, "no station signal answered");
            return true;
        }
        break;
    }
    return false;
}

void apply_remote_hail_response(uint8_t station,
                                float credits,
                                int contract_index,
                                const NetHailReason *reason) {
    char why[96];
    bool has_reason = net_hail_reason_text(reason, why, sizeof(why));
    if (station >= MAX_STATIONS) {
        if (has_reason)
            set_notice("Local scan sweep. %s.", why);
        else
            set_notice("Local scan sweep.");
        return;
    }
    /* Use the same hail overlay as local play — station name + the
     * operator-authored station hail + credits. Tutorial/system guidance
     * is intentionally kept out of station hails. */
    net_station_hail_label(station, g.hail_station, sizeof(g.hail_station));
    const char *msg = g.world.stations[station].hail_message;
    snprintf(g.hail_message, sizeof(g.hail_message), "%s",
             msg[0] ? msg : "Signal acknowledged.");
    float shown_credits = credits >= 0.0f ? credits : 0.0f;
    g.hail_credits = shown_credits;
    g.hail_station_index = station;
    g.hail_timer = 6.0f;
    /* Route the hail through the bottom-right hint bar. Includes the
     * station balance so all the info the old center-screen overlay
     * carried lands there. `credits` is authoritative from the server. */
    {
        const char *unit = g.world.stations[station].currency_name;
        if (!unit[0]) unit = "credits";
        if (credits >= 0.0f) {
            if (has_reason) {
                set_notice("%s: %s  (%s; balance %d %s)",
                    g.hail_station, g.hail_message, why,
                    (int)lroundf(shown_credits), unit);
            } else {
                set_notice("%s: %s  (balance %d %s)",
                    g.hail_station, g.hail_message,
                    (int)lroundf(shown_credits), unit);
            }
        } else {
            if (has_reason)
                set_notice("%s: %s  (%s)", g.hail_station,
                           g.hail_message, why);
            else
                set_notice("%s: %s", g.hail_station, g.hail_message);
        }
    }
    /* Track station work when the hail response names a real board contract.
     * Hail itself is scan/contact; the server no longer mints ad hoc
     * nearest-rock fracture jobs just to have something to point at. */
    char step[192];
    if (contract_objective_track_contract(contract_index, step, sizeof(step)))
        set_notice("Tracking: %s", step);
    onboarding_mark_hailed(station);
}

void net_advance_player_interpolation(float dt) {
    if (!isfinite(dt) || dt <= 0.0f) return;
    remote_clock_advance(&playback_clock, dt);
    g.player_interp.t += dt / fmaxf(g.player_interp.interval, 0.01f);
    for (int i = 0; i < NET_MAX_PLAYERS; i++) {
        if (!g.player_interp.curr[i].active) continue;
        remote_path_advance(&pilot_paths[i], dt);
        g.player_interp.elapsed[i] = fminf(g.player_interp.elapsed[i] + dt,
                                           REMOTE_PLAYER_RENDER_EXTRAPOLATE_MAX_SEC);
    }
}

NetPlayerState net_get_interpolated_player(int slot) {
    if (slot < 0 || slot >= NET_MAX_PLAYERS) return (NetPlayerState){0};
    float elapsed = g.player_interp.elapsed[slot];
    NetPlayerState out = g.player_interp.curr[slot];
    if (!out.active || (out.flags & 4u)) return out;
    const remote_path_t *path = &pilot_paths[slot];
    if (path->count && out.server_tick) {
        remote_pose_t pose = remote_path_sample(
            path, &playback_clock, REMOTE_PLAYER_RENDER_EXTRAPOLATE_MAX_SEC);
        out.x = pose.pos.x;
        out.y = pose.pos.y;
        out.vx = pose.vel.x;
        out.vy = pose.vel.y;
        out.angle = pose.angle;
    } else {
        out.x += out.vx * elapsed;
        out.y += out.vy * elapsed;
    }
    return out;
}

void begin_player_state_batch(void) {
    float prev_interval = g.net_motion.packet_interval;
    float prev_raw_interval = g.net_motion.raw_packet_interval;
    float raw_elapsed = g.player_interp.t * g.player_interp.interval;
    g.net_motion.raw_packet_interval = raw_elapsed;
    if (raw_elapsed > g.net_motion.max_raw_packet_interval_run)
        g.net_motion.max_raw_packet_interval_run = raw_elapsed;
    if (prev_raw_interval > 0.0f) {
        float raw_jitter = fabsf(raw_elapsed - prev_raw_interval);
        if (raw_jitter > g.net_motion.max_raw_packet_jitter_run)
            g.net_motion.max_raw_packet_jitter_run = raw_jitter;
    }
    float elapsed = clampf(raw_elapsed, 0.03f, 0.15f);
    g.net_motion.packet_interval = elapsed;
    if (elapsed > g.net_motion.max_packet_interval_run)
        g.net_motion.max_packet_interval_run = elapsed;
    if (prev_interval > 0.0f) {
        float jitter = fabsf(elapsed - prev_interval);
        if (jitter > g.net_motion.max_packet_jitter_run)
            g.net_motion.max_packet_jitter_run = jitter;
    }
    g.net_motion.total_player_batches++;
    g.player_interp.interval = lerpf(g.player_interp.interval, elapsed, 0.3f);
    g.player_interp.t = 0.0f;
}

void net_record_input_ack(uint16_t input_seq_ack,
                          uint32_t server_tick,
                          uint32_t input_tick_ack) {
    if (input_seq_ack == 0) return;
    if (input_tick_ack != 0) g.net_input_tick_protocol = true;
    net_record_prediction_tick_skew(server_tick);
    net_observe_server_tick(server_tick);
    if (server_tick != 0 && !g.net_prediction_tick_valid) {
        net_anchor_prediction_tick(g.net_last_server_tick, true);
    }
    if (g.net_last_server_ack == 0 ||
        input_seq_ack == g.net_last_server_ack ||
        net_input_seq_after(input_seq_ack, g.net_last_server_ack)) {
        g.net_last_server_ack = input_seq_ack;
    }

    int index = (int)(input_seq_ack % NET_INPUT_TIMING_CAP);
    net_input_timing_t *timing = &g.net_input_timing[index];
    if (timing->seq != input_seq_ack || timing->sent_at <= 0.0f) return;

    float rtt = 0.0f;
    if (timing->sent_ms != 0) {
        uint32_t elapsed_ms = net_now_ms32() - timing->sent_ms;
        rtt = (float)elapsed_ms / 1000.0f;
    } else {
        rtt = g.net_time - timing->sent_at;
    }
    if (rtt < 0.0f || rtt > 30.0f) return;
    if (timing->target_tick != 0 && input_tick_ack != 0) {
        int32_t error = (int32_t)(input_tick_ack - timing->target_tick);
        int32_t abs_error = error < 0 ? -error : error;
        g.net_motion.input_apply_error_ticks = error;
        if (abs_error > g.net_motion.max_input_apply_error_abs)
            g.net_motion.max_input_apply_error_abs = abs_error;
        g.net_motion.input_lead_margin_ticks =
            net_input_lead_margin_after_ack(
                g.net_motion.input_lead_margin_ticks,
                &g.net_motion.input_lead_exact_acks,
                error);
    }
    g.net_last_ack_rtt = rtt;
    net_latency_stats_observe(&g.net_ack_latency, rtt, g.net_time);
    net_latency_gap_stats_observe(&g.net_ack_gap, rtt,
                                  timing->ping_rtt_at_send, g.net_time);
    g.net_ack_miss_windows_reported = 0;
    if (rtt > g.net_max_ack_rtt_5s) g.net_max_ack_rtt_5s = rtt;
    if (rtt > g.net_motion.max_ack_rtt_run)
        g.net_motion.max_ack_rtt_run = rtt;
    g.net_motion.total_input_acks++;
    timing->seq = 0;
    timing->sent_at = 0.0f;
    timing->sent_ms = 0;
    timing->target_tick = 0;
    timing->ping_rtt_at_send = 0.0f;
}

static void record_local_player_motion_telemetry(float correction_dist,
                                                 float velocity_error,
                                                 float applied_correction_dist,
                                                 bool deferred,
                                                 int replayed_frames) {
    g.net_motion.correction_dist = correction_dist;
    g.net_motion.applied_correction_dist = applied_correction_dist;
    g.net_motion.velocity_error = velocity_error;
    if (correction_dist > g.net_motion.max_correction_5s)
        g.net_motion.max_correction_5s = correction_dist;
    if (applied_correction_dist > g.net_motion.max_applied_correction_5s)
        g.net_motion.max_applied_correction_5s = applied_correction_dist;
    if (correction_dist > g.net_motion.max_correction_run)
        g.net_motion.max_correction_run = correction_dist;
    if (applied_correction_dist > g.net_motion.max_applied_correction_run)
        g.net_motion.max_applied_correction_run = applied_correction_dist;
    if (velocity_error > g.net_motion.max_velocity_error_run)
        g.net_motion.max_velocity_error_run = velocity_error;
    g.net_motion.window_elapsed += g.net_motion.packet_interval;
    g.net_motion.samples++;
    g.net_motion.total_samples++;
    if (deferred) g.net_motion.deferred_samples++;
    if (deferred) g.net_motion.total_deferred_samples++;
    if (replayed_frames > 0) {
        g.net_motion.replayed_samples++;
        g.net_motion.replayed_frames += (uint32_t)replayed_frames;
        g.net_motion.total_replayed_samples++;
        g.net_motion.total_replayed_frames += (uint32_t)replayed_frames;
    }
    if (g.net_motion.window_elapsed < NET_MOTION_TELEMETRY_WINDOW_SEC) return;

    printf("[net-motion] pkt=%.3fs raw=%.3fs corr=%.1f max5=%.1f applied=%.1f maxapp5=%.1f velerr=%.1f input_tick_err=%d lead_margin=%d deferred=%u/%u replayed=%u/%u frames=%u\n",
           g.net_motion.packet_interval,
           g.net_motion.raw_packet_interval,
           g.net_motion.correction_dist,
           g.net_motion.max_correction_5s,
           g.net_motion.applied_correction_dist,
           g.net_motion.max_applied_correction_5s,
           g.net_motion.velocity_error,
           (int)g.net_motion.input_apply_error_ticks,
           (int)g.net_motion.input_lead_margin_ticks,
           (unsigned)g.net_motion.deferred_samples,
           (unsigned)g.net_motion.samples,
           (unsigned)g.net_motion.replayed_samples,
           (unsigned)g.net_motion.samples,
           (unsigned)g.net_motion.replayed_frames);
    g.net_motion.max_correction_5s = 0.0f;
    g.net_motion.max_applied_correction_5s = 0.0f;
    g.net_motion.window_elapsed = 0.0f;
    g.net_motion.samples = 0;
    g.net_motion.deferred_samples = 0;
    g.net_motion.replayed_samples = 0;
    g.net_motion.replayed_frames = 0;
}

void net_step_local_render_offset(float dt, float ahead) {
    server_player_t *sp = &LOCAL_PLAYER;
    vec2 previous = g.net_motion.render_forward;
    g.net_motion.render_forward = v2(0, 0);
    if (!g.net_authority_enabled || g.death_cinematic.active || sp->docked) {
        g.local_player_render_offset = v2(0, 0);
        return;
    }

    if (!g.net_launch_pose_pending && server_motion_stalled(net_is_loopback())) {
        g.net_motion.render_forward = previous;
        return;
    }
    float latency = net_prediction_latency_blend();
    float duration = lerpf(0.06f, 0.10f, latency);
    vec2 offset = g.local_player_render_offset;
    vec2 next = v2_len_sq(offset) < 0.01f
        ? v2(0, 0) : v2_scale(offset, expf(-dt / duration));
    if (g.net_local_state_ready && !g.local_server.active && !sp->autopilot_mode &&
        !sp->docking_approach && sp->input.thrust > 0.0f && !sp->input.turn) {
        ship_t *ship = sp->ship;
        vec2 forward = v2_from_angle(ship->angle);
        g.net_motion.render_forward = forward;
        float speed = v2_dot(ship->vel, previous);
        if (speed > 0.0f && v2_dot(previous, forward) > 0.95f) {
            /* Spend leading error against real forward travel. Include sub-tick
             * drift and contact push-out, which can change between snapshots. */
            vec2 travel = v2_sub(ship->pos, g.net_motion.render_pos);
            float advance = v2_dot(travel, previous) + speed * ahead;
            float leading = v2_dot(offset, previous);
            float correction = v2_dot(next, previous);
            float target = leading > 0.1f ? leading * expf(-dt / 0.035f) : correction;
            float progress = fmaxf(0.0f, advance + leading);
            target = fmaxf(target, fminf(progress, speed * dt) * 0.05f - advance);
            vec2 eased = v2_add(next, v2_scale(previous, target - correction));
            float limit = lerpf(LOCAL_PLAYER_RENDER_OFFSET_MAX,
                                LOCAL_PLAYER_RENDER_OFFSET_LATENCY_MAX, latency);
            if (v2_len_sq(eased) <= limit * limit) next = eased;
        }
    }
    g.local_player_render_offset = next;
    g.net_motion.max_render_offset_run =
        fmaxf(g.net_motion.max_render_offset_run, v2_len(next));
}

static void add_local_player_render_correction(vec2 applied_delta,
                                               float correction_dist,
                                               bool docked) {
    float latency_blend = net_prediction_latency_blend();
    float snap_dist = lerpf(LOCAL_PLAYER_RENDER_SNAP_DIST,
                            LOCAL_PLAYER_RENDER_SNAP_LATENCY_DIST,
                            latency_blend);
    if (docked || correction_dist > snap_dist) {
        g.local_player_render_offset = v2(0.0f, 0.0f);
        return;
    }

    g.local_player_render_offset =
        v2_add(g.local_player_render_offset, applied_delta);
    float len = v2_len(g.local_player_render_offset);
    float max_offset = lerpf(LOCAL_PLAYER_RENDER_OFFSET_MAX,
                             LOCAL_PLAYER_RENDER_OFFSET_LATENCY_MAX,
                             latency_blend);
    if (len > max_offset) {
        g.local_player_render_offset =
            v2_scale(g.local_player_render_offset,
                     max_offset / len);
        len = max_offset;
    }
    if (len > g.net_motion.max_render_offset_run)
        g.net_motion.max_render_offset_run = len;
}

void apply_remote_player_state(const NetPlayerState* state) {
    if (state->player_id >= NET_MAX_PLAYERS) return;
    if (!isfinite(state->x) || !isfinite(state->y) ||
        !isfinite(state->vx) || !isfinite(state->vy) ||
        !isfinite(state->angle)) return;

    if (state->player_id == net_local_id()) {
        /* A newer ACK or pong can advance the clock without carrying a pose. */
        if (last_local_pose_tick && state->server_tick &&
            replay_tick_after(last_local_pose_tick, state->server_tick)) {
            if (state->input_seq_ack)
                net_record_input_ack(state->input_seq_ack, state->server_tick,
                                     state->input_tick_ack);
            return;
        }
        if (dock_transition_tick && state->server_tick) {
            if (replay_tick_after(dock_transition_tick, state->server_tick)) return;
            /* A dock result may start a glide. PLAYER_SHIP can report its
             * completion before the last in-flight pose reaches us. */
            if (awaiting_berth_pose && !(state->flags & 4)) return;
            awaiting_berth_pose = false;
            net_note_dock_transition(state->server_tick);
        }
        if (state->server_tick && state->server_tick != last_local_pose_tick) {
            last_local_pose_tick = state->server_tick;
            local_pose_time = g.net_time;
        }
        /* Reconcile local prediction with server-authoritative position. */
        server_player_t* sp = &g.world.players[state->player_id];
        net_reconcile_pose_bits_t predicted_pose =
            net_reconcile_player_pose(sp);
        uint32_t predicted_tick = g.net_prediction_tick_valid
            ? g.net_prediction_tick : 0;
        uint16_t predicted_input_seq =
            net_reconcile_predicted_input_seq(state->server_tick);
        vec2 before_pos = sp->ship->pos;
        float before_angle = sp->ship->angle;
        g.net_motion.authority_angle = state->angle;
        g.net_motion.authority_angle_seq = state->input_seq_ack;
        if (state->has_input_tick_ack) g.net_input_tick_protocol = true;
        bool force_rebase = false;
        int32_t skew = 0;
        if (net_prediction_tick_skew_for_sample(state->server_tick, &skew)) {
            net_record_prediction_tick_skew(state->server_tick);
            force_rebase = skew > (int32_t)NET_REPLAY_REBASE_SKEW_TICKS;
        }
        bool has_input_ack = state->input_seq_ack != 0;
        bool has_unacked_input = net_latest_input_unacked(state);
        if (has_input_ack) {
            /* A restored/reconnected ship can briefly carry an ack from a
             * previous browser input stream. Fast-forward so fresh held
             * controls advance past it instead of being treated as stale. */
            if (g.net_input_seq == 0 ||
                net_input_seq_after(state->input_seq_ack, g.net_input_seq)) {
                g.net_input_seq = state->input_seq_ack;
                g.net_input_have_last = false;
            }
            if (state->ack_client_sent_ms != 0 &&
                state->ack_server_recv_ms != 0 &&
                state->ack_server_send_ms != 0) {
                uint32_t now_ms = net_now_ms32();
                float rtt_ms =
                    (float)(uint32_t)(now_ms - state->ack_client_sent_ms);
                float server_turnaround_ms =
                    (float)(uint32_t)(state->ack_server_send_ms -
                                      state->ack_server_recv_ms);
                net_observe_transport_latency_sample(rtt_ms,
                                                     server_turnaround_ms,
                                                     state->server_tick,
                                                     true);
            }
            net_record_input_ack(state->input_seq_ack,
                                 state->server_tick,
                                 state->input_tick_ack);
        }
        net_observe_server_tick(state->server_tick);
        sync_local_tow_state_from_authority(state, sp);
        net_observe_local_reconciliation(
            state, sp, predicted_pose, predicted_tick,
            predicted_input_seq, !g.net_local_state_ready,
            has_unacked_input, force_rebase);

        if (!g.net_local_state_ready) {
            accept_initial_local_player_state(state, sp);
            return;
        }

        /* A damaged local pose must accept the next finite server baseline.
         * Distance comparisons and smoothing preserve NaNs, which can leave
         * the ship and camera lost even while fresh snapshots keep arriving. */
        if (!isfinite(sp->ship->pos.x) || !isfinite(sp->ship->pos.y) ||
            !isfinite(sp->ship->vel.x) || !isfinite(sp->ship->vel.y) ||
            !isfinite(sp->ship->angle) ||
            !isfinite(g.local_player_render_offset.x) ||
            !isfinite(g.local_player_render_offset.y) ||
            !isfinite(g.camera_pos.x) || !isfinite(g.camera_pos.y)) {
            accept_initial_local_player_state(state, sp);
            return;
        }

        bool state_docked = (state->flags & 4) != 0;
        if (pending_launch.id) {
            if (state_docked) {
                pending_launch.berth = *state;
                return;
            }
            pending_launch.id = 0;
        }
        if (!state_docked && pending_launch.awaiting_flight_pose &&
            replay_tick_after(state->server_tick, predicted_launch_tick) &&
            state->server_tick - predicted_launch_tick <= NET_REPLAY_FRAME_CAP &&
            g.net_prediction_tick - predicted_launch_tick == g.net_replay_count)
            confirmed_launch_tick = state->server_tick;
        pending_launch.awaiting_flight_pose = false;
        if (state_docked && (sp->docked || state->has_input_tick_ack ||
                             g.action_predict_timer <= 0.0f)) {
            accept_docked_local_player_state(state, sp);
            return;
        }
        if (!state_docked && g.net_launch_pose_pending) {
            g.net_launch_pose_pending = false;
            if (g.net_turn.edge_seq &&
                (!state->input_seq_ack ||
                 net_input_seq_after(g.net_turn.edge_seq, state->input_seq_ack))) {
                g.net_turn.correction = wrap_angle(state->angle - g.net_launch_heading);
            }
        }
        if (!state_docked && sp->docked) {
            accept_authoritative_local_launch_state(state, sp);
            return;
        }
        if (g.local_server.active && net_is_loopback() &&
            !net_replay_enabled()) {
            apply_authoritative_local_motion(state, sp);
            sync_local_dock_state_from_authority(state, sp);
            apply_local_player_remote_flags(state, sp);
            net_replay_reset();
            net_anchor_prediction_tick(state->server_tick, false);
            g.local_player_render_offset = v2(0.0f, 0.0f);
            g.action_predict_timer = 0.0f;
            if (!state_docked) {
                sp->docked = false;
                sp->docking_approach = false;
                sync_local_undocked_dock_proximity(sp);
            }
            return;
        }

        float target_x = state->x;
        float target_y = state->y;

        float dx = target_x - sp->ship->pos.x;
        float dy = target_y - sp->ship->pos.y;
        float dist_sq = dx * dx + dy * dy;
        float correction_dist = sqrtf(dist_sq);
        /* Compare positions at the same flight age, before the next input. */
        const input_replay_frame_t *next =
            net_replay_frame_for_tick(replay_drift_tick(state->server_tick) + 1u);
        vec2 predicted = next ? next->position_before : before_pos;
        float prediction_error = v2_len(v2_sub(predicted, v2(target_x, target_y)));
        if (prediction_error > g.net_motion.max_prediction_error)
            g.net_motion.max_prediction_error = prediction_error;
        if (correction_dist > g.net_motion.max_correction_run)
            g.net_motion.travel_at_max_correction = v2_len(v2_sub(before_pos, predicted));
        float dvx = state->vx - sp->ship->vel.x;
        float dvy = state->vy - sp->ship->vel.y;
        float velocity_error = sqrtf(dvx * dvx + dvy * dvy);

        int replayed_frames = 0;
        bool used_replay = false;
        bool used_snap = false;
        bool used_lerp = false;
        bool has_local_turn_prediction =
            net_local_turn_prediction_active(state->server_tick);
        bool defer_motion_correction = false;
        bool defer_predicted_undock =
            state_docked && !sp->docked && g.action_predict_timer > 0.0f;
        if (force_rebase) {
            apply_authoritative_local_motion(state, sp);
            net_reset_position_replay();
            net_anchor_prediction_tick(state->server_tick, false);
            used_snap = true;
        } else if (defer_predicted_undock) {
            defer_motion_correction = true;
        } else {
            defer_motion_correction =
                should_defer_stale_unacked_motion(state, has_unacked_input, dist_sq);
        }
        if (!force_rebase && !defer_motion_correction)
            used_replay =
                net_replay_reconcile_local_player(state, sp, &replayed_frames);
        if (!force_rebase && !defer_motion_correction && !used_replay) {
            defer_motion_correction =
                should_defer_stale_unacked_motion(state, has_unacked_input, dist_sq) ||
                should_defer_active_prediction_motion(state, dist_sq);
        }
        if (!force_rebase && !used_replay && !defer_motion_correction) {
            if (dist_sq > 200.0f * 200.0f) {
                used_snap = true;
                sp->ship->pos.x = target_x;
                sp->ship->pos.y = target_y;
                sp->ship->vel.x = state->vx;
                sp->ship->vel.y = state->vy;
            } else if (dist_sq > 20.0f * 20.0f) {
                used_lerp = true;
                sp->ship->pos.x = lerpf(sp->ship->pos.x, target_x, 0.5f);
                sp->ship->pos.y = lerpf(sp->ship->pos.y, target_y, 0.5f);
                sp->ship->vel.x = lerpf(sp->ship->vel.x, state->vx, 0.5f);
                sp->ship->vel.y = lerpf(sp->ship->vel.y, state->vy, 0.5f);
            } else {
                used_lerp = dist_sq > 0.01f;
                sp->ship->pos.x = lerpf(sp->ship->pos.x, target_x, 0.2f);
                sp->ship->pos.y = lerpf(sp->ship->pos.y, target_y, 0.2f);
                sp->ship->vel.x = lerpf(sp->ship->vel.x, state->vx, 0.2f);
                sp->ship->vel.y = lerpf(sp->ship->vel.y, state->vy, 0.2f);
            }
            net_reset_position_replay();
            net_anchor_prediction_tick(state->server_tick, false);
        }
        if (used_snap) g.net_motion.total_snap_samples++;
        if (used_lerp) g.net_motion.total_lerp_samples++;
        vec2 applied_delta = v2_sub(before_pos, sp->ship->pos);
        add_local_player_render_correction(
            applied_delta, v2_len(applied_delta), state_docked);
        record_local_player_motion_telemetry(
            correction_dist, velocity_error, v2_len(applied_delta),
            defer_motion_correction, replayed_frames);
        if (!state_docked) {
            sp->docked = false;
            sp->docking_approach = false;
            sync_local_undocked_dock_proximity(sp);
        }
        /* A/D changes often have tiny position error, so stale snapshots can
         * look "safe" to accept while still carrying an older angle. Ack
         * timing can also outrun replay pruning, so key this to active local
         * steering rather than only "latest input unacked"; otherwise the
         * ship visibly turns, then gets blended back by authority. */
        if (!used_replay && !defer_motion_correction &&
            !has_local_turn_prediction)
            sp->ship->angle = lerp_angle(sp->ship->angle, state->angle, 0.3f);
        if (state_docked || sp->autopilot_mode || !net_replay_enabled()) {
            net_turn_reset(&g.net_turn);
        } else {
            sp->ship->angle = net_turn_reconcile(
                &g.net_turn, state->input_seq_ack, state->input_tick_ack,
                state->server_tick, before_angle, state->angle, sp->ship->angle);
        }
        /* Beam/tractor/thrust visual flags are server-authoritative for the
         * local player too; autopilot and mining effects run server-side. */
        apply_local_player_remote_flags(state, sp);
    } else {
        int slot = state->player_id;
        bool was_active = g.player_interp.curr[slot].active;
        NetPlayerState next = *state;
        if ((next.flags & NET_PLAYER_STATE_STATUS_ONLY) != 0u) {
            next.flags &=
                (uint8_t)(UINT8_MAX ^ NET_PLAYER_STATE_STATUS_ONLY);
            if (g.player_interp.curr[state->player_id].active) {
                uint8_t status_flags =
                    next.flags & PLAYER_DOCK_STATUS_FLAGS_MASK;
                NetPlayerState *current = &g.player_interp.curr[slot];
                if (((current->flags ^ status_flags) & 0x04u) == 0u) {
                    current->flags = (uint8_t)((current->flags & ~PLAYER_DOCK_STATUS_FLAGS_MASK) |
                                               status_flags);
                    return;
                }
                next = net_get_interpolated_player(slot);
                next.flags = (uint8_t)(
                    (next.flags &
                     (uint8_t)(UINT8_MAX ^
                               PLAYER_DOCK_STATUS_FLAGS_MASK)) |
                    status_flags);
                if ((status_flags & 0x04u) != 0u) {
                    next.vx = 0.0f;
                    next.vy = 0.0f;
                }
            }
        }
        if (g.tow_snapshot_received) {
            const NetPlayerState *tow =
                &g.player_interp.curr[state->player_id];
            next.towed_count = tow->towed_count;
            memcpy(next.towed_fragments, tow->towed_fragments,
                   sizeof(next.towed_fragments));
        }
        NetPlayerState before = net_get_interpolated_player(slot);
        remote_path_t *path = &pilot_paths[slot];
        if (!was_active) path->count = 0;
        if (next.server_tick && before.server_tick &&
            (int32_t)(next.server_tick - before.server_tick) < 0) return;
        if (!next.active || !next.server_tick || (next.flags & 4u) ||
            (state->flags & NET_PLAYER_STATE_STATUS_ONLY)) {
            path->count = 0;
        } else {
            remote_pose_t pose = {next.server_tick, v2(next.x, next.y),
                                  v2(next.vx, next.vy), next.angle};
            if (!remote_path_push(path, &playback_clock, pose,
                                  REMOTE_PLAYER_RENDER_EXTRAPOLATE_MAX_SEC,
                                  !was_active || (before.flags & 4u))) return;
        }
        if (gameplay_observability_enabled() && was_active && next.active) {
            gameplay_observability_record_entity_correction(
                GAMEPLAY_ENTITY_REMOTE_PLAYER,
                v2_len(v2(before.x - next.x, before.y - next.y)),
                v2_len(v2(before.vx - next.vx, before.vy - next.vy)),
                g.player_interp.elapsed[slot]);
        }
        g.player_interp.prev[slot] = before;
        g.player_interp.curr[slot] = next;
        g.player_interp.elapsed[slot] = 0.0f;
        /* First time we see this player with a callsign — show join notice */
        if (!was_active && next.active && next.callsign[0])
            set_notice("%s joined.", next.callsign);
    }
}

void apply_remote_player_ship(const NetPlayerShipState* state) {
    /* Apply server-authoritative ship state for the local player. */
    if (state->player_id != net_local_id() || state->player_id >= MAX_PLAYERS) return;

    server_player_t* sp = &g.world.players[state->player_id];
    g.station_balance = state->station_balance;
    sp->ship->hull_class = state->hull_class;
    /* While the action predict timer is active, the client has made an
     * optimistic change (buy/sell/upgrade/launch) that the server hasn't
     * confirmed yet.  Skip overwriting mutable ship state to prevent
     * flicker from stale PLAYER_SHIP messages. Station balance is not
     * locally predicted under network authority, so keep it authoritative even
     * during the predict window; otherwise ws_send_if_changed can deliver
     * the only changed balance packet while the client is ignoring it. */
    if (g.action_predict_timer <= 0.0f) {
        /* Death detection moved to on_remote_death (NET_MSG_DEATH).
         * The packet now carries position + stats so the cinematic can
         * anchor at the wreckage. */
        sp->ship->hull = state->hull;
        sp->ship->mining_level = (int)state->mining_level;
        sp->ship->hold_level = (int)state->hold_level;
        sp->ship->tractor_level = (int)state->tractor_level;
        for (int c = 0; c < COMMODITY_COUNT; c++)
            sp->ship->cargo[c] = state->cargo[c];
        sp->nearby_fragments = (int)state->nearby_fragments;
        sp->tractor_fragments = (int)state->tractor_fragments;
        if (!g.tow_snapshot_received) {
            sp->ship->towed_count = state->towed_count;
            for (int t = 0; t < 10; t++) {
                sp->ship->towed_fragments[t] =
                    (state->towed_fragments[t] == 0xFFFFu)
                        ? -1 : (int16_t)state->towed_fragments[t];
            }
        }
        /* Autopilot is also predict-protected: the [O] press triggers an
         * optimistic local toggle, and stale PLAYER_SHIP messages can
         * arrive carrying the pre-toggle value before the server has
         * processed the action. Without this guard the HUD label flickered
         * on/off during the round-trip window. */
        sp->autopilot_mode = state->autopilot_mode;
        if (sp->autopilot_mode) net_turn_reset(&g.net_turn);
        sp->autopilot_target = (state->autopilot_target == 0xFF) ? -1 : (int)state->autopilot_target;
        /* Apply server's actual A* path for preview rendering. */
        g.autopilot_path_count = (int)state->path_count;
        g.autopilot_path_current = (int)state->path_current;
        for (int i = 0; i < state->path_count && i < 12; i++)
            g.autopilot_path[i] = v2(state->path_x[i], state->path_y[i]);
    }
    /* Dock-state reconciliation:
     * - Server says undocked -> always accept.
     * - Server says docked  -> only accept if we locally agree
     *   or the predict window has expired. */
    if (!state->docked) {
        awaiting_berth_pose = false;
        /* PLAYER_SHIP may confirm launch before the first flight pose. */
        pending_launch.id = 0;
        if (sp->docked) {
            start_launch_motion(sp);
            net_frame_camera_on_undock(sp);
        }
        sp->docked = false;
        sp->docking_approach = false;
        sync_local_undocked_dock_proximity(sp);
    } else if (!pending_launch.awaiting_flight_pose &&
               (sp->docked || g.action_predict_timer <= 0.0f)) {
        if (!sp->docked && dock_transition_tick) awaiting_berth_pose = true;
        sp->docked = true;
        sp->current_station = (int)state->current_station;
        sp->in_dock_range = true;
        sp->nearby_station = sp->current_station;
    }
}

void sync_local_player_slot_from_network(void) {
    uint8_t net_id = net_local_id();
    if (net_id == 0xFF || net_id >= MAX_PLAYERS) return;
    if (g.local_player_slot == (int)net_id) {
        LOCAL_PLAYER.connected = true;
        return;
    }

    net_reset_local_input_stream();
    int previous_slot = g.local_player_slot;
    server_player_t* assigned = &g.world.players[net_id];
    bool should_move = !assigned->connected && assigned->ship &&
                       assigned->ship->hull <= 0.0f;
    bool moved = should_move && client_move_player_slot(net_id, previous_slot);
    if (!moved) client_reset_player_slot(previous_slot);
    g.local_player_slot = (int)net_id;
    LOCAL_PLAYER.id = net_id;
    LOCAL_PLAYER.connected = true;
    if (LOCAL_PLAYER.connection) LOCAL_PLAYER.connection->conn = NULL;
}

void interpolate_world_for_render_frame(float frame_dt) {
    bool observe_corrections = gameplay_observability_enabled();
    bool asteroid_towed[MAX_ASTEROIDS];
    net_collect_towed_asteroids(asteroid_towed);

    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        const asteroid_t *curr = &g.asteroid_interp.curr[i];
        const asteroid_t *prev = &g.asteroid_interp.prev[i];
        /* Skip inactive slots — avoid ~100-byte struct copy for empty entries. */
        if (!curr->active && !prev->active) {
            g.world.asteroids[i].active = false;
            continue;
        }
        asteroid_t *dst = &g.world.asteroids[i];
        *dst = asteroid_render_state_at(
            i, g.asteroid_interp.elapsed[i], asteroid_towed[i]);
    }

    /* Loopback and remote play both render the decoded packet stream. Do not
     * replace loopback poses from the in-process authority: that shortcut
     * hid stale/missing multiplayer motion packets and tow corrections. */
    local_asteroid_presentation_feed_active = false;

    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        const client_npc_render_state_t *curr = &g.npc_interp.curr[i];
        const client_npc_render_state_t *prev = &g.npc_interp.prev[i];
        if (!curr->active && !prev->active) {
            if (g.world.npc_ships[i].active) {
                world_npc_ship_slot_release(&g.world, i);
                memset(&g.world.npc_ships[i], 0,
                       sizeof(g.world.npc_ships[i]));
            }
            continue;
        }
        client_npc_render_state_t render = npc_render_state_at(
            i, g.npc_interp.elapsed[i]);
        if (observe_corrections && curr->active && prev->active) {
            gameplay_observability_record_entity_correction(
                GAMEPLAY_ENTITY_NPC,
                v2_len(v2_sub(prev->pos, curr->pos)),
                v2_len(v2_sub(prev->vel, curr->vel)),
                fmaxf(g.npc_interp.elapsed[i], frame_dt));
        }
        if (!g.world.npc_ships[i].ship &&
            !world_npc_ship_slot_activate(&g.world, i)) {
            continue;
        }
        npc_ship_t *dst = &g.world.npc_ships[i];
        dst->active = render.active;
        dst->role = render.role;
        dst->state = render.state;
        dst->thrusting = render.thrusting;
        dst->target_asteroid = render.target_asteroid;
        dst->tint_r = render.tint_r;
        dst->tint_g = render.tint_g;
        dst->tint_b = render.tint_b;
        /* Public NPC snapshots have no bearer-derived identity. */
        memset(dst->session_token, 0, sizeof(dst->session_token));
        dst->home_station = render.home_station;
        dst->ship->hull_class = render.hull_class;
        dst->ship->pos = render.pos;
        dst->ship->vel = render.vel;
        dst->ship->angle = render.angle;
        npc_set_towed_fragment_index(dst, render.towed_fragment);
        dst->ship->towed_scaffold = render.towed_scaffold;
    }

    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        const scaffold_t *curr = &g.scaffold_interp.curr[i];
        const scaffold_t *prev = &g.scaffold_interp.prev[i];
        if (!curr->active && !prev->active) {
            g.world.scaffolds[i].active = false;
            continue;
        }
        scaffold_t *dst = &g.world.scaffolds[i];
        if (observe_corrections && curr->active && prev->active) {
            gameplay_observability_record_entity_correction(
                GAMEPLAY_ENTITY_SCAFFOLD,
                v2_len(v2_sub(prev->pos, curr->pos)),
                v2_len(v2_sub(prev->vel, curr->vel)),
                fmaxf(g.scaffold_interp.elapsed[i], frame_dt));
        }
        *dst = scaffold_render_state_at(
            i, g.scaffold_interp.elapsed[i]);
    }

    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *curr = &g.cargo_pod_interp.curr[i];
        const cargo_pod_t *prev = &g.cargo_pod_interp.prev[i];
        if (!curr->active && !prev->active) {
            g.world.cargo_pods[i].active = false;
            continue;
        }
        cargo_pod_t *dst = &g.world.cargo_pods[i];
        if (observe_corrections && curr->active && prev->active) {
            gameplay_observability_record_entity_correction(
                GAMEPLAY_ENTITY_CARGO_POD,
                v2_len(v2_sub(prev->pos, curr->pos)),
                v2_len(v2_sub(prev->vel, curr->vel)),
                fmaxf(g.cargo_pod_interp.elapsed[i], frame_dt));
        }
        *dst = cargo_pod_render_state_at(i, g.cargo_pod_interp.elapsed[i]);
    }
    if (!g.tow_snapshot_received)
        sync_local_towed_pods_from_cargo_authority();
}

void interpolate_world_for_render(void)
{
    interpolate_world_for_render_frame(SIM_DT);
}

void reset_local_asteroid_motion_telemetry(void)
{
    asteroid_presentation_diagnostics_reset(
        &local_asteroid_presentation_diagnostics);
}

int get_local_asteroid_motion_feed_active(void)
{
    return local_asteroid_presentation_feed_active ? 1 : 0;
}

int get_local_asteroid_motion_frame_samples(void)
{
    return (int)local_asteroid_presentation_diagnostics.frame_samples;
}

int get_local_asteroid_motion_presented_samples(void)
{
    return (int)local_asteroid_presentation_diagnostics.presented_samples;
}

int get_local_asteroid_motion_starvation_events(void)
{
    return (int)local_asteroid_presentation_diagnostics.starvation_events;
}

float get_local_asteroid_motion_max_correction(void)
{
    return local_asteroid_presentation_diagnostics.max_correction_world;
}

float get_local_asteroid_motion_max_velocity_discontinuity(void)
{
    return local_asteroid_presentation_diagnostics
        .max_velocity_discontinuity;
}

float get_local_asteroid_motion_max_screen_jerk(void)
{
    return local_asteroid_presentation_diagnostics.max_screen_jerk;
}

float get_local_asteroid_motion_max_avoided_correction(void)
{
    return local_asteroid_presentation_diagnostics
        .max_legacy_correction_avoided;
}

int get_local_asteroid_motion_class_samples(int motion_class)
{
    if (motion_class < 0 ||
        motion_class >= ASTEROID_MOTION_CLASS_COUNT) return 0;
    return (int)local_asteroid_presentation_diagnostics
        .class_samples[motion_class];
}

int local_asteroid_motion_within_thresholds(void)
{
    return asteroid_presentation_diagnostics_within_thresholds(
        &local_asteroid_presentation_diagnostics) ? 1 : 0;
}

const NetPlayerState* net_get_interpolated_players(void) {
    static NetPlayerState result[NET_MAX_PLAYERS];

    for (int i = 0; i < NET_MAX_PLAYERS; i++) {
        result[i] = net_get_interpolated_player(i);
    }
    return result;
}

void on_remote_death(uint8_t player_id, float pos_x, float pos_y,
                     float vel_x, float vel_y, float angle,
                     float ore_mined, float credits_earned, float credits_spent,
                     int asteroids_fractured,
                     uint8_t respawn_station, float respawn_fee) {
    if ((int)player_id != g.local_player_slot) return;
    pending_launch.id = 0;
    pending_launch.awaiting_flight_pose = false;
    net_replay_reset();
    g.net_reconcile.death_respawn_events++;
    const world_t *authority =
        local_server_world_const(&g.local_server);
    uint32_t event_tick =
        authority && g.local_server.active && net_is_loopback()
            ? authority->tick
            : g.net_last_server_tick + 1u;
    if (event_tick == 0) event_tick = 1u;
    uint32_t event_last =
        event_tick <= UINT32_MAX - 2u ? event_tick + 2u : event_tick;
    net_reconcile_note_semantic_window(
        &g.net_reconcile, event_tick, event_last,
        NET_RECONCILE_CAUSE_DEATH_RESPAWN);
    float impact_speed = sqrtf(vel_x * vel_x + vel_y * vel_y);
    float severity = clampf(impact_speed / 260.0f, 0.8f, 2.4f);
    uint32_t spin_seed = ((uint32_t)player_id << 24) ^
                         ((uint32_t)respawn_station << 16) ^
                         ((uint32_t)asteroids_fractured << 1) ^
                         client_death_spin_float_bits(impact_speed);
    float spin_dir = client_death_spin_dir(spin_seed);
    g.death_ore_mined = ore_mined;
    g.death_credits_earned = credits_earned;
    g.death_credits_spent = credits_spent;
    g.death_asteroids_fractured = asteroids_fractured;
    g.death_respawn_station = respawn_station;
    g.death_respawn_fee = respawn_fee;
    /* Fire the cinematic at the death position. */
    g.death_cinematic.active = true;
    g.death_cinematic.phase = 0;
    g.death_cinematic.pos = v2(pos_x, pos_y);
    g.death_cinematic.vel = v2(vel_x, vel_y);
    g.death_cinematic.angle = angle;
    g.death_cinematic.spin = spin_dir * clampf(3.0f + impact_speed / 45.0f, 5.0f, 16.0f);
    g.death_cinematic.age = 0.0f;
    g.death_cinematic.menu_alpha = 0.0f;
    g.thrusting = false;
    LOCAL_PLAYER.beam_active = false;
    LOCAL_PLAYER.beam_hit = false;
    LOCAL_PLAYER.ship->tractor_active = false;
    g.screen_shake = fmaxf(g.screen_shake, clampf(26.0f + impact_speed * 0.12f, 38.0f, 82.0f));
    for (int i = 0; i < 8; i++) {
        float ang = ((float)i / 8.0f) * 2.0f * PI_F + (float)(i * 13 % 7) * 0.15f;
        float speed = 82.0f + severity * 34.0f + (float)((i * 7 + 3) % 5) * 22.0f;
        g.death_cinematic.fragments[i][0] = 0.0f;
        g.death_cinematic.fragments[i][1] = 0.0f;
        g.death_cinematic.fragments[i][2] = cosf(ang) * speed + vel_x * 0.45f;
        g.death_cinematic.fragments[i][3] = sinf(ang) * speed + vel_y * 0.45f;
        g.death_cinematic.fragments[i][4] = ang;
        g.death_cinematic.fragments[i][5] = ((float)((i * 19 + 7) % 11) - 5.0f) *
                                            (1.0f + severity * 0.45f);
    }
    /* Suppress the legacy detector path */
    g.death_screen_timer = 0.0f;
    g.death_screen_max = 0.0f;
    episode_reset(&g.episode);
    episode_clear_watched(&g.episode);
    g.episode.stations_visited = 0;
    episode_trigger(&g.episode, 9);
    episode_save(&g.episode);
    music_enter_death(&g.music);
}

void on_remote_world_time(float server_time) {
    double delta = (double)server_time - g.world.time;
    if (fabs(delta) > 2.0) {
        g.world.time = server_time;
    } else {
        g.world.time += delta * 0.10f;
    }
}
